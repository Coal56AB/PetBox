#include "network_https.h"
#include "diagnostics/diagnostic_log.h"

#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_tls_errors.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "network.h"
#include "network_clock.h"

enum { IO_TIMEOUT_MS = 2000, CONNECT_TIMEOUT_MS = 4500, GET_TIMEOUT_MS = 10000, POST_TIMEOUT_MS = 20000,
    STREAM_TIMEOUT_MS = 180000, VOICE_WRITE_IDLE_MS = 5000, STREAM_POLL_MS = 10,
    READ_BYTES = 512, WRITE_BYTES = 1024, TYPE_BYTES = 128, VOICE_HEADER_BYTES = 1024,
    VOICE_PCM_BYTES_PER_MS = 32 }; // PCM16 моно, 16 кГц

static const char voice_type_header[] = "X-PetBox-Voice-Type"; // Имя заголовка HTTP в ASCII
static const char voice_mode_header[] = "X-PetBox-Voice-Mode"; // Необязательный режим голосового POST
static const char voice_answer_header[] = "X-PetBox-Answer"; // Имя заголовка с подписью WAV
static const char voice_conversation_header[] = "X-PetBox-Conversation"; // Имя заголовка диалога
static const char voice_local_header[] = "X-PetBox-Local-Info"; // Время RTC и текущие условия погоды
static const char voice_state_header[] = "X-PetBox-Voice-State"; // Снимок голосового контекста
static const char voice_stream_header[] = "X-PetBox-Voice-Stream"; // Поддержка потока PCM
static const char voice_reply_header[] = "X-PetBox-Reply"; // Согласование формата голосового ответа
static const char voice_tls_header[] = "X-PetBox-Voice-TLS-Renew"; // Срок фонового обновления билета, сек

typedef struct {
    NetworkHttpsVoiceHeaders_t *voice; // Владелец буфера ответа остается в стеке запроса
    bool type_seen;   // Заголовок типа уже встретился до тела
    bool answer_seen; // Заголовок подписи уже встретился до тела
    bool conversation_seen; // Заголовок диалога уже встретился до тела
    bool state_seen;  // Подтверждение снимка уже встретилось до тела
    bool stream_seen; // Поддержка потока уже встретилась до тела
    bool reply_seen;  // Подтверждение формата уже встретилось до тела
    bool media_seen;  // Тип содержимого уже встретился до тела
    bool encoding_seen; // Дополнительное кодирование содержимого
    bool closed;      // Началось чтение тела, хвостовые поля не учитываются
    char tls_renew[5]; // Необязательный срок, четыре цифры и завершающий нуль
    bool tls_seen;    // Срок обновления уже встретился до тела
    char connection[12]; // Объявленный сервером режим повторного соединения
    bool connection_seen; // Одно значение Connection до начала тела
} VoiceHeaderReader_t;

/* Неоднозначный или слишком длинный заголовок оставляет значение пустым. */
static void StoreVoiceHeader(char *response, size_t capacity, bool *seen, const char *input)
{
    response[0] = 0;
    if (!*seen) {
        const char *value = input + strspn(input, " \t");
        size_t length = strlen(value);
        while (length && (value[length - 1] == ' ' || value[length - 1] == '\t'))
            --length;
        if (length < capacity) {
            memcpy(response, value, length);
            response[length] = 0;
        }
    }
    *seen = true;
}

/* Голосовой обработчик учитывает заголовки только перед телом WAV или текста. */
static esp_err_t ReadVoiceHeader(esp_http_client_event_t *event)
{
    VoiceHeaderReader_t *reader = event->user_data;
    if (!reader)
        return ESP_OK;
    if (event->event_id == HTTP_EVENT_ON_DATA) {
        reader->closed = true;
        return ESP_OK;
    }
    if (event->event_id != HTTP_EVENT_ON_HEADER || reader->closed)
        return ESP_OK;
    if (!strcasecmp(event->header_key, voice_tls_header))
        StoreVoiceHeader(reader->tls_renew, sizeof(reader->tls_renew), &reader->tls_seen, event->header_value);
    if (!strcasecmp(event->header_key, "Connection"))
        StoreVoiceHeader(reader->connection, sizeof(reader->connection), &reader->connection_seen, event->header_value);
    if (!reader->voice)
        return ESP_OK;
    if (!strcasecmp(event->header_key, voice_type_header))
        StoreVoiceHeader(reader->voice->response_type, sizeof(reader->voice->response_type),
            &reader->type_seen, event->header_value);
    if (!strcasecmp(event->header_key, voice_answer_header))
        StoreVoiceHeader(reader->voice->response_answer, sizeof(reader->voice->response_answer),
            &reader->answer_seen, event->header_value);
    if (!strcasecmp(event->header_key, voice_conversation_header))
        StoreVoiceHeader(reader->voice->response_conversation, sizeof(reader->voice->response_conversation),
            &reader->conversation_seen, event->header_value);
    if (!strcasecmp(event->header_key, voice_state_header))
        StoreVoiceHeader(reader->voice->response_state, sizeof(reader->voice->response_state),
            &reader->state_seen, event->header_value);
    if (!strcasecmp(event->header_key, voice_stream_header))
        StoreVoiceHeader(reader->voice->response_stream, sizeof(reader->voice->response_stream),
            &reader->stream_seen, event->header_value);
    if (!strcasecmp(event->header_key, voice_reply_header))
        StoreVoiceHeader(reader->voice->response_reply, sizeof(reader->voice->response_reply),
            &reader->reply_seen, event->header_value);
    if (!strcasecmp(event->header_key, "Content-Type")) {
        reader->voice->response_pcm_type = !reader->media_seen && !reader->encoding_seen &&
            !strcasecmp(event->header_value, "application/x-petbox-pcm16");
        reader->media_seen = true;
    }
    if (!strcasecmp(event->header_key, "Content-Encoding")) {
        reader->encoding_seen = true;
        reader->voice->response_pcm_type = false;
    }
    return ESP_OK;
}

/* Адрес задает HTTPS и не включает учетные данные */
static bool ValidUrl(const char *url)
{
    static const char scheme[] = "https://";
    if (!url || strncmp(url, scheme, sizeof(scheme) - 1) || strpbrk(url, "\r\n"))
        return false;
    const char *authority = url + sizeof(scheme) - 1;
    size_t length = strcspn(authority, "/?#");
    return length && !memchr(authority, '@', length);
}

bool NetworkHttps_VoiceToken(const char *token)
{
    return token && strnlen(token, NETWORK_HTTPS_VOICE_CONVERSATION_BYTES) == NETWORK_HTTPS_VOICE_CONVERSATION_BYTES - 1 &&
        strspn(token, "0123456789abcdef") == NETWORK_HTTPS_VOICE_CONVERSATION_BYTES - 1;
}

/* Необязательное значение целиком входит в ограниченный ASCII-заголовок. */
static bool VoiceHeaderValid(const char *value, size_t capacity, const char *alphabet)
{
    if (!value)
        return true;
    size_t length = strnlen(value, capacity);
    return length && length < capacity && strspn(value, alphabet) == length;
}

/* SDK принимает суммарную длину как int, а тип тела попадает в один заголовок. */
static bool ValidPayload(const NetworkHttpsPayload_t *payload)
{
    if (!payload || !payload->content_type || !payload->content_type[0] ||
        (payload->prefix_size && !payload->prefix) || (payload->data_size && !payload->data) ||
        (payload->suffix_size && (!payload->suffix || !payload->voice)) ||
        payload->prefix_size > INT_MAX || payload->data_size > INT_MAX - payload->prefix_size ||
        payload->suffix_size > INT_MAX - payload->prefix_size - payload->data_size)
        return false;
    if (payload->stream && (payload->prefix_size || payload->data_size ||
            payload->suffix_size > NETWORK_HTTPS_STREAM_CHUNK_BYTES ||
            !payload->voice || payload->voice->music_only ||
            strcmp(payload->content_type, "application/vnd.petbox.pcm")))
        return false;
    if (payload->receive_pcm && (!payload->voice || payload->voice->music_only))
        return false;
    if (payload->reply_limit_seconds && !payload->receive_pcm)
        return false;
    size_t length = strnlen(payload->content_type, TYPE_BYTES);
    if (length == TYPE_BYTES)
        return false;
    for (size_t i = 0; i < length; ++i) {
        unsigned char ch = payload->content_type[i];
        if (ch < 32 || ch >= 127)
            return false;
    }
    if (payload->voice) {
        if (payload->voice->music_reply_wav && !payload->voice->music_only)
            return false;
        const char *request = payload->voice->request;
        if (!request || !request[0])
            return false;
        size_t voice_length = strnlen(request, NETWORK_HTTPS_VOICE_TYPE_BYTES);
        if (voice_length == NETWORK_HTTPS_VOICE_TYPE_BYTES || strspn(request, "abcdefghijklmnopqrstuvwxyz") != voice_length)
            return false;
        const char *conversation = payload->voice->conversation;
        if (payload->voice->music_only && (conversation || payload->voice->local_info ||
            payload->voice->place || payload->voice->date || payload->voice->weather_at ||
            payload->voice->schedules || payload->voice->temperament ||
            payload->voice->state || payload->voice->recovery))
            return false;
        if (payload->voice->temperament &&
                (payload->voice->temperament[0] < '0' || payload->voice->temperament[0] > '2' ||
                 payload->voice->temperament[1]))
            return false;
        if (payload->voice->state && strcmp(payload->voice->state, "full") && strcmp(payload->voice->state, "same"))
            return false;
        if (payload->voice->recovery && (payload->stream ?
                strcmp(payload->voice->recovery, "1") : !NetworkHttps_VoiceToken(payload->voice->recovery)))
            return false;
        if (conversation && strcmp(conversation, "new") && !NetworkHttps_VoiceToken(conversation))
            return false;
        if (!VoiceHeaderValid(payload->voice->local_info, NETWORK_HTTPS_VOICE_LOCAL_BYTES, "0123456789:;-") ||
            !VoiceHeaderValid(payload->voice->place, NETWORK_HTTPS_VOICE_PLACE_BYTES,
                "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-._~%") ||
            !VoiceHeaderValid(payload->voice->date, NETWORK_HTTPS_VOICE_DATE_BYTES, "0123456789-") ||
            !VoiceHeaderValid(payload->voice->weather_at, NETWORK_HTTPS_VOICE_WEATHER_AT_BYTES, "0123456789") ||
            !VoiceHeaderValid(payload->voice->schedules, NETWORK_HTTPS_VOICE_SCHEDULE_BYTES, "0123456789:,-") ||
            !VoiceHeaderValid(payload->voice->name, NETWORK_HTTPS_VOICE_NAME_BYTES,
                "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-._~%"))
            return false;
    }
    return true;
}

static int64_t Now(void)
{
    return esp_timer_get_time() / 1000;
}

static bool Online(void)
{
    NetworkStatus_t state;
    Network_Status(&state);
    return state.phase == NETWORK_ONLINE;
}

/* Сетевой владелец сверяет отмену между блокирующими вызовами SDK. */
static bool Canceled(const NetworkHttpsPayload_t *payload)
{
    return payload && payload->canceled && payload->canceled(payload->context);
}

/* Общий срок отсчитывается монотонно, отключение сети прерывает обмен между вызовами SDK */
static NetworkHttpsResult_t CheckWindow(int64_t deadline, const NetworkHttpsPayload_t *payload)
{
    if (Canceled(payload))
        return NETWORK_HTTPS_CANCELED;
    if (!Online())
        return NETWORK_HTTPS_OFFLINE;
    if (deadline <= Now())
        return NETWORK_HTTPS_TIMEOUT;
    return NETWORK_HTTPS_OK;
}

static NetworkHttpsResult_t PrepareIo(esp_http_client_handle_t client, int64_t deadline,
    const NetworkHttpsPayload_t *payload, int limit_ms)
{
    NetworkHttpsResult_t result = CheckWindow(deadline, payload);
    if (result != NETWORK_HTTPS_OK)
        return result;
    int64_t remaining = deadline - Now();
    if (remaining <= 0)
        return NETWORK_HTTPS_TIMEOUT;
    int timeout = remaining < limit_ms ? (int)remaining : limit_ms;
    if (esp_http_client_set_timeout_ms(client, timeout) != ESP_OK)
        return NETWORK_HTTPS_TRANSPORT_ERROR;
    return result;
}

/* Объявленная длина ограничивает чтение. Для потока без длины переполнение проверяет отдельный байт. */
static NetworkHttpsResult_t ReadBody(esp_http_client_handle_t client, char *body,
    size_t capacity, size_t expected, size_t *received, int64_t deadline, const NetworkHttpsPayload_t *payload,
    bool pcm)
{
    int64_t idle_deadline = Now() + 5000; // Между предложениями Piper, мс
    while (!expected || *received < expected) {
        NetworkHttpsResult_t result = PrepareIo(client, deadline, payload, IO_TIMEOUT_MS);
        if (result != NETWORK_HTTPS_OK)
            return result;
        size_t limit = expected ? expected : pcm ? (size_t)payload->reply_limit_seconds * 32000 : capacity - 1;
        size_t remaining = limit - *received;
        char extra;
        int length = remaining > READ_BYTES ? READ_BYTES : remaining ? (int)remaining : 1;
        char *destination = pcm ? body : remaining ? body + *received : &extra;
        int read = esp_http_client_read(client, destination, length);
        result = CheckWindow(deadline, payload);
        if (result != NETWORK_HTTPS_OK)
            return result;
        if (read == -ESP_ERR_HTTP_EAGAIN && pcm && !expected && Now() < idle_deadline)
            continue;
        if (read == -ESP_ERR_HTTP_EAGAIN)
            return NETWORK_HTTPS_TIMEOUT;
        if (read < 0)
            return NETWORK_HTTPS_TRANSPORT_ERROR;
        if (!read)
            break;
        idle_deadline = Now() + 5000;
        if ((size_t)read > remaining)
            return NETWORK_HTTPS_BODY_TOO_LARGE;
        if (pcm) {
            result = payload->receive_pcm(payload->context, body, read, expected);
            if (result != NETWORK_HTTPS_OK)
                return result;
        }
        *received += (size_t)read;
    }
    return (!expected || *received == expected) && esp_http_client_is_complete_data_received(client) ?
        NETWORK_HTTPS_OK : NETWORK_HTTPS_TRANSPORT_ERROR;
}

/* Положительная короткая запись продвигает только проверенную часть участка. */
static NetworkHttpsResult_t WritePart(esp_http_client_handle_t client, const void *bytes,
    size_t size, int64_t deadline, const NetworkHttpsPayload_t *payload)
{
    const char *data = bytes;
    const unsigned idle_ms = payload->voice || payload->stream ? VOICE_WRITE_IDLE_MS : IO_TIMEOUT_MS;
    while (size) {
        // Запись WAV и поток PCM пережидают короткую паузу TCP в пределах срока запроса.
        NetworkHttpsResult_t result = PrepareIo(client, deadline, payload, idle_ms);
        if (result != NETWORK_HTTPS_OK)
            return result;
        int length = !payload->stream && size > WRITE_BYTES ? WRITE_BYTES : (int)size;
        int sent = esp_http_client_write(client, data, length);
        result = CheckWindow(deadline, payload);
        if (result != NETWORK_HTTPS_OK)
            return result;
        // Ноль в SSL transport соответствует истекшему ожиданию готовности сокета.
        if (!sent || sent == -ESP_ERR_HTTP_EAGAIN) {
#ifdef PETBOX_AUDIO_DIAG
            if (payload->voice)
                ESP_LOGI("voice_https", "Write timed out remaining=%u chunk=%d", (unsigned)size, length);
#endif
            return NETWORK_HTTPS_TIMEOUT;
        }
        if (sent < 0 || sent > length)
            return NETWORK_HTTPS_TRANSPORT_ERROR;
        data += sent;
        size -= (size_t)sent;
    }
    return NETWORK_HTTPS_OK;
}

enum { STREAM_FRAME_BYTES = NETWORK_HTTPS_STREAM_CHUNK_BYTES + sizeof("2000\r\n\r\n") };

/* Заголовок, PCM и завершающий CRLF уходят одной записью TLS. */
static NetworkHttpsResult_t WriteChunk(esp_http_client_handle_t client, char *frame, const void *data, size_t size,
    int64_t deadline, const NetworkHttpsPayload_t *payload)
{
    size_t header = (size_t)snprintf(frame, sizeof("2000\r\n"), "%x\r\n", (unsigned)size);
    memcpy(frame + header, data, size);
    memcpy(frame + header + size, "\r\n", 2);
    return WritePart(client, frame, header + size + 2, deadline, payload);
}

/* SDK объявляет chunked при открытии, а участки PCM передаются с собственной разметкой HTTP. */
static NetworkHttpsResult_t WriteStream(esp_http_client_handle_t client, char *frame, int64_t deadline,
    const NetworkHttpsPayload_t *payload)
{
    if (payload->suffix_size) {
        NetworkHttpsResult_t result = WriteChunk(client, frame, payload->suffix, payload->suffix_size, deadline, payload);
        if (result != NETWORK_HTTPS_OK)
            return result;
    }
    int64_t idle = Now() + VOICE_WRITE_IDLE_MS;
    size_t pcm_written = 0; // Уже отправленные байты PCM
    for (;;) {
        int64_t window = idle < deadline ? idle : deadline;
        NetworkHttpsResult_t result = CheckWindow(window, payload);
        if (result != NETWORK_HTTPS_OK) {
            if (payload->voice && result == NETWORK_HTTPS_TIMEOUT)
                ESP_LOGW("voice_https", "Stream wait timeout after %u PCM bytes", (unsigned)pcm_written);
            return result;
        }

        const void *data = NULL;
        size_t size = 0;
        NetworkHttpsStream_t next = payload->stream(payload->context, &data, &size);
        if (next == NETWORK_HTTPS_STREAM_WAIT) {
            TickType_t pause = pdMS_TO_TICKS(STREAM_POLL_MS);
            vTaskDelay(pause ? pause : 1);
            continue;
        }
        if (next == NETWORK_HTTPS_STREAM_END) {
            result = WritePart(client, "0\r\n\r\n", sizeof("0\r\n\r\n") - 1, window, payload);
            if (payload->voice && result != NETWORK_HTTPS_OK && result != NETWORK_HTTPS_CANCELED)
                ESP_LOGW("voice_https", "Stream end failed result=%d after %u PCM bytes", result, (unsigned)pcm_written);
            return result;
        }
        if (next != NETWORK_HTTPS_STREAM_DATA)
            return Canceled(payload) ? NETWORK_HTTPS_CANCELED : NETWORK_HTTPS_TRANSPORT_ERROR;
        if (!data || !size || size > NETWORK_HTTPS_STREAM_CHUNK_BYTES || size % 2)
            return NETWORK_HTTPS_INVALID_ARGUMENT;

        result = WriteChunk(client, frame, data, size, window, payload);
        if (result != NETWORK_HTTPS_OK) {
            if (payload->voice && result != NETWORK_HTTPS_CANCELED)
                ESP_LOGW("voice_https", "Stream send failed result=%d after %u PCM bytes", result, (unsigned)pcm_written);
            return result;
        }
        pcm_written += size;
        idle = Now() + VOICE_WRITE_IDLE_MS;
    }
}

/* Обмен получает собственный срок ответа после завершающего участка потока. */
static NetworkHttpsResult_t Exchange(esp_http_client_handle_t client, const NetworkHttpsPayload_t *payload,
    char *body, size_t capacity, size_t *received, int *http_status, int64_t *deadline_at, bool *connect_timeout,
    bool *error_body_complete, bool *cancel_reusable)
{
    int64_t deadline = *deadline_at;
    NetworkHttpsResult_t result = CheckWindow(deadline, payload);
    if (result != NETWORK_HTTPS_OK)
        return result;
    if (payload) {
        esp_err_t header = esp_http_client_set_header(client, "Content-Type", payload->content_type);
        if (header == ESP_OK && payload->voice)
            header = esp_http_client_set_header(client, voice_type_header, payload->voice->request);
        if (header == ESP_OK && payload->voice && payload->voice->entry_reason)
            header = esp_http_client_set_header(client, "X-PetBox-Dialogue-Entry", payload->voice->entry_reason);
        if (header == ESP_OK && payload->voice && payload->voice->music_only) {
            header = esp_http_client_set_header(client, voice_mode_header, "music");
            if (header == ESP_OK)
                header = esp_http_client_set_header(client, "X-PetBox-Voice-Wake", "transcript");
            if (header == ESP_OK && payload->voice->music_reply_wav)
                header = esp_http_client_set_header(client, "X-PetBox-Action-Reply", "wav");
        }
        if (header == ESP_OK && payload->receive_pcm)
            header = esp_http_client_set_header(client, voice_reply_header, "pcm16");
        if (header == ESP_OK && payload->receive_pcm && payload->voice && !payload->voice->music_only)
            header = esp_http_client_set_header(client, "X-PetBox-Action-Reply", "pcm16");
        if (header == ESP_OK && payload->reply_limit_seconds) {
            char seconds[12]; // Предел длительности ответа, ASCII
            snprintf(seconds, sizeof(seconds), "%u", payload->reply_limit_seconds);
            header = esp_http_client_set_header(client, "X-PetBox-Reply-Limit", seconds);
            if (header == ESP_OK)
                header = esp_http_client_set_header(client, "X-PetBox-Reply-Stream", "pcm16");
        }
        if (header == ESP_OK && payload->voice && payload->voice->music_position)
            header = esp_http_client_set_header(client, "X-PetBox-Music-Position", payload->voice->music_position);
        if (header == ESP_OK && payload->voice && payload->voice->music_accounts)
            header = esp_http_client_set_header(client, "X-PetBox-Music-Accounts", payload->voice->music_accounts);
        if (header == ESP_OK && payload->voice && payload->voice->reply_played)
            header = esp_http_client_set_header(client, "X-PetBox-Reply-Played", payload->voice->reply_played);
        if (header == ESP_OK && payload->voice && payload->voice->conversation)
            header = esp_http_client_set_header(client, voice_conversation_header, payload->voice->conversation);
        if (header == ESP_OK && payload->voice && payload->voice->local_info)
            header = esp_http_client_set_header(client, voice_local_header, payload->voice->local_info);
        if (header == ESP_OK && payload->voice && payload->voice->place)
            header = esp_http_client_set_header(client, "X-PetBox-Place", payload->voice->place);
        if (header == ESP_OK && payload->voice && payload->voice->date)
            header = esp_http_client_set_header(client, "X-PetBox-Date", payload->voice->date);
        if (header == ESP_OK && payload->voice && payload->voice->weather_at)
            header = esp_http_client_set_header(client, "X-PetBox-Weather-At", payload->voice->weather_at);
        if (header == ESP_OK && payload->voice && payload->voice->schedules)
            header = esp_http_client_set_header(client, "X-PetBox-Schedules", payload->voice->schedules);
        if (header == ESP_OK && payload->voice && payload->voice->name)
            header = esp_http_client_set_header(client, "X-PetBox-Name", payload->voice->name);
        if (header == ESP_OK && payload->voice && payload->voice->gender)
            header = esp_http_client_set_header(client, "X-PetBox-Gender", payload->voice->gender);
        if (header == ESP_OK && payload->voice && payload->voice->temperament)
            header = esp_http_client_set_header(client, "X-PetBox-Temperament", payload->voice->temperament);
        if (header == ESP_OK && payload->voice && payload->voice->state)
            header = esp_http_client_set_header(client, voice_state_header, payload->voice->state);
        if (header == ESP_OK && payload->voice && payload->voice->recovery)
            header = esp_http_client_set_header(client, "X-PetBox-Voice-Recover", payload->voice->recovery);
        if (header == ESP_OK && payload->pair_revision)
            header = esp_http_client_set_header(client, "X-PetBox-Pair-Revision", payload->pair_revision);
        if (header == ESP_OK && payload->suffix_size) {
            char size[16]; // Десятичный размер приложения к WAV, байты
            snprintf(size, sizeof(size), "%u", (unsigned)payload->suffix_size);
            header = esp_http_client_set_header(client, "X-PetBox-Music-Context", size);
        }
        if (header != ESP_OK)
            return NETWORK_HTTPS_TRANSPORT_ERROR;
    }
    int request_size = 0;
    if (payload)
        request_size = payload->stream ? -1 : (int)(payload->prefix_size + payload->data_size + payload->suffix_size);
    // Установление TCP и TLS имеет отдельный предел от обмена с уже открытым сервером.
    result = PrepareIo(client, deadline, payload, payload && payload->connect_timeout_ms ?
        payload->connect_timeout_ms : CONNECT_TIMEOUT_MS);
    if (result != NETWORK_HTTPS_OK)
        return result;
#ifdef PETBOX_AUDIO_DIAG
    int64_t opened_at = esp_timer_get_time(); // Начало открытия HTTPS, мкс
#endif
    *cancel_reusable = false;
    esp_err_t opened = esp_http_client_open(client, request_size);
    // Успешное открытие сохранило билет. HTTP-парсер ещё не получил ответ.
    *cancel_reusable = opened == ESP_OK;
#ifdef PETBOX_AUDIO_DIAG
    int64_t connected_at = esp_timer_get_time(); // Конец открытия HTTPS, мкс
#endif
    result = CheckWindow(deadline, payload);
    if (result != NETWORK_HTTPS_OK)
        return result;
    if (opened != ESP_OK) {
        esp_err_t cause = esp_http_client_get_and_clear_last_tls_error(client, NULL, NULL);
        int socket_error = esp_http_client_get_errno(client);
        // Повтор до записи заголовков допустим и при временном исчерпании сетевых буферов.
        *connect_timeout = cause == ESP_ERR_ESP_TLS_CONNECTION_TIMEOUT || cause == ESP_ERR_ESP_TLS_FAILED_CONNECT_TO_HOST ||
            (cause == ESP_ERR_ESP_TLS_CANNOT_CREATE_SOCKET && socket_error == ENOBUFS);
#ifdef PETBOX_AUDIO_DIAG
        if (payload && payload->voice)
            ESP_LOGI("voice_https", "Open failed err=%s tls=%s errno=%d", esp_err_to_name(opened), esp_err_to_name(cause),
                socket_error);
#endif
        return opened == ESP_ERR_TIMEOUT || cause == ESP_ERR_ESP_TLS_CONNECTION_TIMEOUT ?
            NETWORK_HTTPS_TIMEOUT : NETWORK_HTTPS_TRANSPORT_ERROR;
    }
    if (payload && payload->stream) {
        char *frame = heap_caps_malloc(STREAM_FRAME_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!frame)
            return NETWORK_HTTPS_TRANSPORT_ERROR;
        result = WriteStream(client, frame, deadline, payload);
        heap_caps_free(frame);
#ifdef PETBOX_AUDIO_DIAG
        if (result != NETWORK_HTTPS_OK && payload->voice)
            ESP_LOGI("voice_https", "Stream write failed result=%d", result);
#endif
        if (result != NETWORK_HTTPS_OK)
            return result;
        deadline = *deadline_at = Now() + POST_TIMEOUT_MS;
    } else if (payload) {
        result = WritePart(client, payload->prefix, payload->prefix_size, deadline, payload);
        if (result == NETWORK_HTTPS_OK)
            result = WritePart(client, payload->data, payload->data_size, deadline, payload);
        if (result == NETWORK_HTTPS_OK && payload->suffix_size)
            result = WritePart(client, payload->suffix, payload->suffix_size, deadline, payload);
        if (result != NETWORK_HTTPS_OK)
            return result;
    }

#ifdef PETBOX_AUDIO_DIAG
    int64_t uploaded_at = esp_timer_get_time(); // Конец отправки запроса, мкс
#endif
    int64_t header_deadline = deadline;
    bool wait = !payload || payload->response_wait_ms;
    if (payload && payload->response_wait_ms) {
        int64_t response_deadline = Now() + payload->response_wait_ms;
        if (response_deadline < header_deadline)
            header_deadline = response_deadline;
    }
    int64_t length;
    do {
        result = PrepareIo(client, header_deadline, payload, IO_TIMEOUT_MS);
        if (result != NETWORK_HTTPS_OK)
            return result;
        // После начала разбора ответа клиент может содержать непрочитанные данные.
        *cancel_reusable = false;
        length = esp_http_client_fetch_headers(client);
    } while (wait && length == -ESP_ERR_HTTP_EAGAIN);
#ifdef PETBOX_AUDIO_DIAG
    if (payload && payload->voice && (payload->receive_pcm || payload->voice->music_only))
        ESP_LOGI("voice_https", "connect_ms=%lld write_ms=%lld headers_ms=%lld",
            (long long)((connected_at - opened_at) / 1000), (long long)((uploaded_at - connected_at) / 1000),
            (long long)((esp_timer_get_time() - uploaded_at) / 1000));
    if (payload && payload->session && !payload->voice)
        ESP_LOGI("voice_https", "Probe connect_ms=%lld headers_ms=%lld",
            (long long)((connected_at - opened_at) / 1000),
            (long long)((esp_timer_get_time() - uploaded_at) / 1000));
    if (length < 0 && payload && payload->voice)
        ESP_LOGI("voice_https", "Headers unavailable code=%lld", (long long)length);
#endif
    if (length >= 0)
        *http_status = esp_http_client_get_status_code(client);
    result = CheckWindow(deadline, payload);
    if (result != NETWORK_HTTPS_OK)
        return result;
    if (length == -ESP_ERR_HTTP_EAGAIN)
        return NETWORK_HTTPS_TIMEOUT;
    if (length < 0)
        return NETWORK_HTTPS_TRANSPORT_ERROR;
    if (*http_status < 200 || *http_status >= 300) {
        // Короткое тело ошибки полностью освобождает буфер HTTP перед повторным использованием клиента.
        if (payload && payload->session && length < READ_BYTES && !esp_http_client_is_chunked_response(client)) {
            char error_body[READ_BYTES];
            size_t error_received = 0;
            *error_body_complete = ReadBody(client, error_body, sizeof(error_body), (size_t)length,
                &error_received, deadline, payload, false) == NETWORK_HTTPS_OK;
        }
        return NETWORK_HTTPS_HTTP_ERROR;
    }
    if (payload && payload->receive_pcm && (payload->voice->response_pcm_type || payload->voice->response_reply[0])) {
        bool chunked = esp_http_client_is_chunked_response(client);
        if (!payload->voice->response_pcm_type || strcmp(payload->voice->response_reply, "pcm16") ||
            (chunked ? !payload->reply_limit_seconds : length <= 0 || length % 2))
            return NETWORK_HTTPS_INVALID_ARGUMENT;
        if (chunked)
            length = 0;
        if ((uint64_t)length > SIZE_MAX)
            return NETWORK_HTTPS_BODY_TOO_LARGE;
        result = payload->receive_pcm(payload->context, NULL, 0, (size_t)length);
        if (result != NETWORK_HTTPS_OK)
            return result;
        // Заполненное кольцо тормозит чтение, поэтому срок включает время воспроизведения.
        deadline = *deadline_at = Now() + POST_TIMEOUT_MS + (chunked ?
            (int64_t)payload->reply_limit_seconds * 1000 : length / VOICE_PCM_BYTES_PER_MS);
        char chunk[READ_BYTES]; // Порция ответа до передачи владельцу, байты
        size_t pcm_received = 0;
        return ReadBody(client, chunk, sizeof(chunk), (size_t)length, &pcm_received, deadline, payload, true);
    }
    if ((uint64_t)length >= capacity)
        return NETWORK_HTTPS_BODY_TOO_LARGE;
    return ReadBody(client, body, capacity, (size_t)length, received, deadline, payload, false);
}

#ifdef CONFIG_ESP_TLS_CLIENT_SESSION_TICKETS
enum { AUTH_SESSION_MAX_AGE_S = 240 }; // Консервативный срок билета без заголовка обновления

/* Сеанс переходит только между адресами с одинаковой HTTPS-частью authority. */
static bool SameHttpsOrigin(const char *left, const char *right)
{
    static const char scheme[] = "https://";
    if (!left || !right || strncasecmp(left, scheme, sizeof(scheme) - 1) ||
        strncasecmp(right, scheme, sizeof(scheme) - 1))
        return false;
    left += sizeof(scheme) - 1;
    right += sizeof(scheme) - 1;
    size_t left_length = strcspn(left, "/?#");
    size_t right_length = strcspn(right, "/?#");
    return left_length && left_length == right_length && !memchr(left, '@', left_length) &&
        !memchr(right, '@', right_length) && !strncasecmp(left, right, left_length);
}

/* Авторизованный владелец сверяет credentials с сохраненным HTTP-клиентом. */
static bool SessionAuthMatches(esp_http_client_handle_t client, const NetworkHttpsAuth_t *auth)
{
    char *username = NULL;
    char *password = NULL;
    return auth && auth->username && auth->password &&
        esp_http_client_get_username(client, &username) == ESP_OK && username &&
        esp_http_client_get_password(client, &password) == ESP_OK && password &&
        !strcmp(username, auth->username) && !strcmp(password, auth->password);
}

/* Новый запрос сохраняет адрес назначения, а остальные заголовки относятся только к одному обмену. */
static bool ResetSessionHeaders(esp_http_client_handle_t client, VoiceHeaderReader_t *reader)
{
    char *value = NULL; // Заголовок Host принадлежит клиенту до очистки
    if (esp_http_client_get_header(client, "Host", &value) != ESP_OK || !value)
        return false;
    char *host = strdup(value);
    if (!host)
        return false;
    bool ready = esp_http_client_delete_all_headers(client) == ESP_OK &&
        esp_http_client_set_header(client, "Host", host) == ESP_OK &&
        esp_http_client_set_user_data(client, reader) == ESP_OK;
    free(host);
    return ready;
}
#endif

void NetworkHttps_ClearSession(NetworkHttpsSession_t *session)
{
#ifdef CONFIG_ESP_TLS_CLIENT_SESSION_TICKETS
    if (session->client)
        esp_http_client_cleanup(session->client);
#endif
    memset(session, 0, sizeof(*session));
}

/* GET и POST используют одинаковые проверки TLS, чтение и освобождение клиента. */
static NetworkHttpsResult_t Request(const char *url, esp_http_client_method_t method,
    const NetworkHttpsPayload_t *payload, const NetworkHttpsAuth_t *auth,
    char *body, size_t capacity, size_t *received, int *http_status, unsigned timeout_ms)
{
#ifdef CONFIG_ESP_TLS_CLIENT_SESSION_TICKETS
    bool voice_session = payload && payload->session;
    NetworkHttpsSession_t *auth_session = !voice_session && auth ? auth->session : NULL;
    bool persistent = auth_session && auth->persistent;
#endif
    VoiceHeaderReader_t reader = { .voice = payload ? payload->voice : NULL };
    if (reader.voice) {
        reader.voice->response_type[0] = 0;
        reader.voice->response_answer[0] = 0;
        reader.voice->response_conversation[0] = 0;
        reader.voice->response_state[0] = 0;
        reader.voice->response_stream[0] = 0;
        reader.voice->response_reply[0] = 0;
        reader.voice->response_pcm_type = false;
    }
    if (received)
        *received = 0;
    if (http_status)
        *http_status = 0;
    if (!body || !capacity) {
#ifdef CONFIG_ESP_TLS_CLIENT_SESSION_TICKETS
        if (auth_session)
            NetworkHttps_ClearSession(auth_session);
#endif
        return NETWORK_HTTPS_INVALID_ARGUMENT;
    }
    body[0] = '\0';
    if (!received || !http_status || !ValidUrl(url) ||
        (method != HTTP_METHOD_GET && !ValidPayload(payload)) ||
        (payload && payload->stream && method != HTTP_METHOD_POST) ||
        (auth && (!auth->username || !auth->username[0] || strchr(auth->username, ':') ||
            !auth->password || !auth->password[0]))) {
#ifdef CONFIG_ESP_TLS_CLIENT_SESSION_TICKETS
        if (auth_session)
            NetworkHttps_ClearSession(auth_session);
#endif
        return NETWORK_HTTPS_INVALID_ARGUMENT;
    }
    if (Canceled(payload)) {
        return NETWORK_HTTPS_CANCELED;
    }
    if (!Online()) {
        return NETWORK_HTTPS_OFFLINE;
    }
    time_t utc;
    uint32_t serial;
    if (!NetworkClock_Now(&utc, &serial)) {
        return NETWORK_HTTPS_CLOCK_UNAVAILABLE;
    }

    int64_t deadline = Now() + (timeout_ms ? timeout_ms :
        payload && payload->stream ? STREAM_TIMEOUT_MS : payload ? POST_TIMEOUT_MS : GET_TIMEOUT_MS);
    const char *ca_pem = payload ? payload->ca_pem : NULL;
    if (auth && auth->ca_pem)
        ca_pem = auth->ca_pem;
#ifdef CONFIG_ESP_TLS_CLIENT_SESSION_TICKETS
    NetworkHttpsSession_t *session = voice_session ? payload->session : auth_session;
    const char *key = auth ? auth->password : NULL;
    if (auth_session && auth_session->client) {
        unsigned now_s = (unsigned)(esp_timer_get_time() / 1000000);
        if (!auth_session->auth_fresh_at_s || (unsigned)(now_s + 1 - auth_session->auth_fresh_at_s) >=
                AUTH_SESSION_MAX_AGE_S ||
            !SameHttpsOrigin(auth_session->url, url) || auth_session->ca_pem != ca_pem ||
            auth_session->key != key || !SessionAuthMatches(auth_session->client, auth))
            NetworkHttps_ClearSession(auth_session);
    } else if (voice_session && session->client &&
        (strcmp(session->url, url) || session->ca_pem != ca_pem || session->key != key)) {
        NetworkHttps_ClearSession(session);
    }
#endif
    esp_http_client_config_t config = {
        .url = url,
        .method = method,
        .username = auth ? auth->username : NULL,
        .password = auth ? auth->password : NULL,
        .auth_type = auth ? HTTP_AUTH_TYPE_BASIC : HTTP_AUTH_TYPE_NONE,
        .transport_type = HTTP_TRANSPORT_OVER_SSL,
        .cert_pem = ca_pem,
        .crt_bundle_attach = ca_pem ? NULL : esp_crt_bundle_attach,
        .skip_cert_common_name_check = false,
        .timeout_ms = IO_TIMEOUT_MS,
        .disable_auto_redirect = true,
        .max_authorization_retries = -1,
        .buffer_size = READ_BYTES,
#ifdef CONFIG_ESP_TLS_CLIENT_SESSION_TICKETS
        .save_client_session = session != NULL,
        .buffer_size_tx = session || (payload && payload->receive_pcm) ? VOICE_HEADER_BYTES : 0,
        .event_handler = session || reader.voice ? ReadVoiceHeader : NULL,
        .user_data = &reader,
#else
        .buffer_size_tx = payload && payload->receive_pcm ? VOICE_HEADER_BYTES : 0,
        .event_handler = reader.voice ? ReadVoiceHeader : NULL,
        .user_data = reader.voice ? &reader : NULL
#endif
    };
    unsigned attempts = payload && payload->retry_connect ? 2 :
#ifdef CONFIG_ESP_TLS_CLIENT_SESSION_TICKETS
        auth_session && method == HTTP_METHOD_GET ? 2 :
#endif
        1;
    NetworkHttpsResult_t result;
    bool connect_timeout;
    do {
        connect_timeout = false;
        *received = 0;
        *http_status = 0;
        bool error_body_complete = false;
        bool cancel_reusable = false;
        esp_http_client_handle_t client = NULL; // Клиент выполняет текущий обмен в этой задаче
#ifdef CONFIG_ESP_TLS_CLIENT_SESSION_TICKETS
        bool reused = false;
        bool reused_connection = false;
        reader.connection[0] = 0;
        reader.connection_seen = false;
        if (persistent)
            reader.closed = false;
        if (session && session->client) {
            client = session->client;
            session->client = NULL;
            reused_connection = persistent && session->connection_open;
            session->connection_open = false;
            bool ready = true;
            if (auth_session)
                ready = esp_http_client_set_url(client, url) == ESP_OK &&
                    esp_http_client_set_method(client, method) == ESP_OK;
            if (ready && !ResetSessionHeaders(client, &reader))
                ready = false;
            if (ready)
                reused = true;
            else {
                esp_http_client_cleanup(client);
                client = NULL;
                reused_connection = false;
                session->fresh_at_s = 0;
#ifdef PETBOX_AUDIO_DIAG
                ESP_LOGI("voice_https", "Session headers reset failed");
#endif
            }
        }
        bool fresh = !client;
        cancel_reusable = reused;
        unsigned fresh_at_s = (unsigned)(esp_timer_get_time() / 1000000);
#endif
        if (!client)
            client = esp_http_client_init(&config);
        if (!client) {
#ifdef CONFIG_ESP_TLS_CLIENT_SESSION_TICKETS
            if (auth_session) {
#ifdef PETBOX_AUDIO_DIAG
                ESP_LOGI("music_latency", "t_us=%" PRId64 " event=tls_session state=fresh init=failed method=%s",
                    esp_timer_get_time(), method == HTTP_METHOD_GET ? "get" : "write");
#endif
                NetworkHttps_ClearSession(auth_session);
            }
#endif
            return Canceled(payload) ? NETWORK_HTTPS_CANCELED : NETWORK_HTTPS_TRANSPORT_ERROR;
#ifdef CONFIG_ESP_TLS_CLIENT_SESSION_TICKETS
        }
#ifdef PETBOX_AUDIO_DIAG
        if (auth_session)
            ESP_LOGI("music_latency", "t_us=%" PRId64 " event=tls_session state=%s method=%s",
                esp_timer_get_time(),
                reused ? "reused" : "fresh", method == HTTP_METHOD_GET ? "get" : "write");
#endif
#else
        }
#endif
        // Только короткая служба, явно согласовавшая keep-alive, сохраняет сокет.
#ifdef CONFIG_ESP_TLS_CLIENT_SESSION_TICKETS
        if (persistent && esp_http_client_set_header(client, "Connection", "keep-alive") != ESP_OK) {
            esp_http_client_cleanup(client);
            NetworkHttps_ClearSession(auth_session);
            return NETWORK_HTTPS_TRANSPORT_ERROR;
        }
#endif
        /* Общий номер связывает попытку с серверным журналом. Путь исключает параметры и данные запроса. */
        char trace[DIAGNOSTIC_TRACE_BYTES]; // ID загрузки и номер запроса, ASCII
        bool traced = DiagnosticLog_TraceId(trace);
        const char *path = strchr(url + sizeof("https://") - 1, '/');
        size_t path_length = path ? strcspn(path, "?#") : 0;
        if (path_length > 64)
            path_length = 64;
        /* В журнал попадают только известные имена маршрутов, без произвольных данных URL. */
        if (path_length > 1) {
            const char *slash = memchr(path + 1, '/', path_length - 1);
            if (slash)
                path_length = slash - path;
        }
        static const char *const routes[] = { "/speech", "/api", "/diagnostics", "/pair", "/settings", "/messages",
            "/firmware", "/music", "/v1", "/first", "/second" };
        const char *route = "other";
        for (unsigned index = 0; index < sizeof(routes) / sizeof(*routes); ++index) {
            if (path && strlen(routes[index]) == path_length && !memcmp(path, routes[index], path_length)) {
                route = routes[index];
                break;
            }
        }
        const char *verb = method == HTTP_METHOD_GET ? "GET" : method == HTTP_METHOD_PUT ? "PUT" : "POST";
        int64_t trace_at = Now();
        if (traced) {
            if (esp_http_client_set_header(client, "X-PetBox-Trace-ID", trace) != ESP_OK)
                traced = false;
            else
                ESP_LOGI("https_trace", "id=%s method=%s path=%s begin", trace, verb, route);
        }
        result = Exchange(client, payload, body, capacity, received, http_status, &deadline, &connect_timeout,
            &error_body_complete, &cancel_reusable);
        if (traced)
            ESP_LOGI("https_trace", "id=%s result=%d http=%d elapsed_ms=%lld bytes=%u", trace, result,
                *http_status, (long long)(Now() - trace_at), (unsigned)*received);
#ifdef CONFIG_ESP_TLS_CLIENT_SESSION_TICKETS
        bool keep_error_body = voice_session && error_body_complete;
        bool keep_canceled = auth_session && cancel_reusable && result == NETWORK_HTTPS_CANCELED;
        if (session && (result == NETWORK_HTTPS_OK || keep_error_body || keep_canceled) &&
            strlen(url) < sizeof(session->url)) {
            bool keep_connection = persistent && result == NETWORK_HTTPS_OK &&
                !strcasecmp(reader.connection, "keep-alive") && !esp_http_client_is_chunked_response(client) &&
                esp_http_client_is_complete_data_received(client);
            if (!keep_connection)
                esp_http_client_close(client);
            esp_http_client_set_user_data(client, NULL);
            session->client = client;
            session->connection_open = keep_connection;
            session->ca_pem = ca_pem;
            session->key = key;
            if (fresh) {
                session->fresh_at_s = fresh_at_s;
                if (auth_session)
                    session->auth_fresh_at_s = fresh_at_s + 1;
            }
            if (auth_session) {
                session->renew_after_s = 0;
            } else {
                // Сторонний шлюз без этого заголовка сохраняет обычный срок обновления.
                unsigned renew = strspn(reader.tls_renew, "0123456789") == strlen(reader.tls_renew) ?
                    (unsigned)strtoul(reader.tls_renew, NULL, 10) : 0;
                session->renew_after_s = renew >= 60 && renew <= 3600 ? renew : 0;
            }
            strlcpy(session->url, url, sizeof(session->url));
#ifdef PETBOX_AUDIO_DIAG
            if (keep_canceled)
                ESP_LOGI("music_latency", "t_us=%" PRId64 " event=tls_cancel_retained", esp_timer_get_time());
            if (!auth_session)
                ESP_LOGI("voice_https", "Session retained full=%u http=%d renew_s=%u", (unsigned)fresh,
                    *http_status, session->renew_after_s);
#endif
            break;
        }
        // GET при закрытии сохранённого сокета безопасно повторяется с новым TLS.
        if (reused_connection && method == HTTP_METHOD_GET &&
                (result == NETWORK_HTTPS_TRANSPORT_ERROR || result == NETWORK_HTTPS_TIMEOUT))
            connect_timeout = true;
        if (auth_session)
            NetworkHttps_ClearSession(auth_session);
        else if (session)
            session->fresh_at_s = 0;
#endif
        esp_http_client_cleanup(client);
    } while (connect_timeout && --attempts);
    if (Canceled(payload))
        result = NETWORK_HTTPS_CANCELED;
    else if (result == NETWORK_HTTPS_OK)
        result = CheckWindow(deadline, payload);
#ifdef CONFIG_ESP_TLS_CLIENT_SESSION_TICKETS
    if (auth_session && result != NETWORK_HTTPS_OK && result != NETWORK_HTTPS_CANCELED)
        NetworkHttps_ClearSession(auth_session);
#endif
    if (result != NETWORK_HTTPS_OK) {
        *received = 0;
        if (reader.voice) {
            reader.voice->response_type[0] = 0;
            reader.voice->response_answer[0] = 0;
            reader.voice->response_conversation[0] = 0;
            reader.voice->response_state[0] = 0;
            reader.voice->response_stream[0] = 0;
        }
    }
    body[*received] = '\0';
    return result;
}

NetworkHttpsResult_t NetworkHttps_Get(const char *url, char *body, size_t capacity,
    size_t *received, int *http_status)
{
    return Request(url, HTTP_METHOD_GET, NULL, NULL, body, capacity, received, http_status, 0);
}

NetworkHttpsResult_t NetworkHttps_Post(const char *url, const NetworkHttpsPayload_t *payload,
    char *response, size_t capacity, size_t *received, int *http_status)
{
    return Request(url, HTTP_METHOD_POST, payload, NULL, response, capacity, received, http_status, 0);
}

NetworkHttpsResult_t NetworkHttps_GetAuth(const char *url, const NetworkHttpsAuth_t *auth,
    char *response, size_t capacity, size_t *received, int *http_status)
{
    if (!auth)
        return NETWORK_HTTPS_INVALID_ARGUMENT;
    return Request(url, HTTP_METHOD_GET, NULL, auth, response, capacity, received, http_status, 0);
}

NetworkHttpsResult_t NetworkHttps_GetAuthCancelable(const char *url, const NetworkHttpsAuth_t *auth,
    char *response, size_t capacity, size_t *received, int *http_status,
    unsigned timeout_ms, bool (*canceled)(void *context), void *context)
{
    if (!auth || !timeout_ms || !canceled)
        return NETWORK_HTTPS_INVALID_ARGUMENT;
    unsigned connect_limit = auth->session && timeout_ms >= GET_TIMEOUT_MS ? CONNECT_TIMEOUT_MS : 1200;
    const NetworkHttpsPayload_t options = {
        .content_type = "application/json",
        .canceled = canceled,
        .context = context,
        .connect_timeout_ms = timeout_ms < connect_limit ? timeout_ms : connect_limit,
        .response_wait_ms = timeout_ms,
    };
    return Request(url, HTTP_METHOD_GET, &options, auth, response, capacity, received, http_status, timeout_ms);
}

NetworkHttpsResult_t NetworkHttps_SendAuth(const char *url, bool put, const NetworkHttpsAuth_t *auth,
    const NetworkHttpsPayload_t *payload, char *response, size_t capacity, size_t *received, int *http_status)
{
    if (!auth)
        return NETWORK_HTTPS_INVALID_ARGUMENT;
    return Request(url, put ? HTTP_METHOD_PUT : HTTP_METHOD_POST, payload, auth,
        response, capacity, received, http_status, 0);
}
