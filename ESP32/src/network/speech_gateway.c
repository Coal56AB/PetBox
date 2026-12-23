#include "speech_gateway.h"

#include <inttypes.h>
#include <stdatomic.h>
#include <string.h>

#include "audio/audio.h"
#include "audio/codec.h"
#include "audio/wav.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/queue.h"
#include "freertos/stream_buffer.h"
#include "freertos/task.h"
#include "mbedtls/base64.h"
#include "hosted_music.h"
#include "network.h"
#include "network_https.h"
#include "app/settings_browser.h"
#include "app/voice_command.h"
#include "network_clock.h"
#include "sensors/services.h"
#include "weather_service.h"

enum { REPLY_RING_BYTES = 64000, REPLY_START_BYTES = 6400 }; // Две секунды буфера и 200 мс перед стартом
enum { REPLY_RECEIVING, REPLY_COMPLETE, REPLY_FAILED };

struct SpeechGatewayPcm {
    StreamBufferHandle_t ring; // Один сетевой писатель и один аудиочитатель
    atomic_uint owners; // Сетевой владелец и получатель очереди
    atomic_int state; // Сетевой результат после последнего отсчёта
    atomic_bool discarded; // Аудиозадача прекратила чтение
    size_t bytes; // Полная длина потока, байты
    bool queued; // Сетевой владелец передал право чтения
    bool partial; // Остался младший байт последнего отсчёта
    uint8_t low_byte; // Младший байт с границы сетевых порций
    StaticStreamBuffer_t control; // Состояние кольца FreeRTOS в том же блоке
    uint8_t samples[REPLY_RING_BYTES]; // Байты PCM16 по позиции в кольце
};

typedef struct {
    uint32_t request;    // Номер ручной отправки
    int16_t *allocation; // Переданный буфер захвата в PSRAM
    unsigned offset;    // Первый отсчет фразы от начала буфера
    unsigned samples;   // Число отсчетов фразы на 16 кГц
    SpeechMessageKind_t kind; // Выбранный перед отправкой тип
    bool music_only;    // Только команда плеера или NO_COMMAND от шлюза
    const char *entry_reason; // Постоянная метка причины захвата
    bool streaming;     // PCM поступает параллельно записи от аудиозадачи
    SpeechGatewayPcm_t *reply_pcm; // Сетевое владение кольцом ответа
    unsigned conversation_epoch; // Номер открытого диалога при передаче
    char url[SPEECH_GATEWAY_URL_BYTES]; // UTF-8 адрес до 255 байт
    const char *ca_pem; // Постоянный PEM с карты или NULL для встроенных корней
    const char *key; // Постоянный пароль с карты или NULL для локального шлюза
} SpeechJob_t;

static QueueHandle_t jobs;                    // Вход одного сетевого владельца
static QueueHandle_t returned;                // Буфер неудавшейся отправки для аудиозадачи
static QueueHandle_t replies;                 // Проверенный WAV для аудиозадачи
static _Atomic(QueueHandle_t) responses;      // Снимок ответа для прикладной задачи
static _Atomic uint32_t active;               // Номер запроса, старший бит отмечает отмену
static atomic_uint interrupted_reply;        // Услышанные кадры плюс один, ноль вне прерывания
static atomic_uint conversation_epoch;       // Смена диалога после выхода или отмены
static StreamBufferHandle_t stream_pcm;      // Кольцо PCM16 в PSRAM, один писатель и читатель
static int16_t *stream_chunk;               // Читаемая сетевая порция в PSRAM
static atomic_bool stream_supported;        // Возможность подтверждена обслуживающим шлюзом
static atomic_bool stream_finished;         // Писатель больше не добавляет отсчёты
static atomic_bool voice_pet_male;           // Пол из настроек питомца
static atomic_uint probe_state;             // Состояние фоновой пробы между аудио и сетью
static atomic_uint probe_after_s;           // Время следующего обновления билета TLS, секунды работы
static atomic_bool probe_ready;              // Первый успешный ответ голосового шлюза
enum { STREAM_RING_BYTES = 192000, STREAM_CHUNK_BYTES = 2048 }; // Байты PCM16
enum {
    PROBE_WINDOW_US = 2200000, // Открытие HTTPS и короткий ответ фоновой пробы, мкс
    PROBE_COLD_WINDOW_US = 3600000, // Первое подключение без билета TLS, мкс
    PROBE_STARTUP_WINDOW_US = 5500000, // Полный обмен при запуске одновременно с подготовкой других служб, мкс
    PROBE_WAIT_MS = 500,       // Ожидание заголовков, мс
    PROBE_CONNECT_MS = 1200,   // Фоновая проба уступает реальному запросу, мс
    PROBE_COLD_CONNECT_MS = 2800, // Первое открытие сохраняет билет после полного обмена TLS, мс
    PROBE_STARTUP_CONNECT_MS = 4200, // Время первого соединения до окончания загрузки, мс
    PROBE_RENEW_S = 240,       // Обновление билета шлюза без согласованного срока TLS, с
    PROBE_RETRY_S = 30,        // Интервал после сетевого сбоя, с
    PROBE_ATTEMPTS = 3         // Число быстрых проб после запуска
};
enum { PROBE_IDLE, PROBE_QUEUED, PROBE_DONE };
static portMUX_TYPE name_guard = portMUX_INITIALIZER_UNLOCKED;
static char voice_name[25] = "esp"; // Имя колонки с завершающим нулём, байты UTF-8

static const char *const voice_types[] = { // Значения заголовка по типу отправки
    [SPEECH_MESSAGE_AUTO] = "auto",
    [SPEECH_MESSAGE_MESSAGE] = "message",
    [SPEECH_MESSAGE_WISH] = "wish"
};
static const char recovery_prompt[] = "VOICE STATE REQUIRED "; // Префикс токена отложенной реплики

typedef struct {
    char info[NETWORK_HTTPS_VOICE_LOCAL_BYTES]; // Время, температура и код условий
    char place[NETWORK_HTTPS_VOICE_PLACE_BYTES]; // Байт места после процентного кодирования
    char date[NETWORK_HTTPS_VOICE_DATE_BYTES]; // Байт местной даты в ISO
    char weather_at[NETWORK_HTTPS_VOICE_WEATHER_AT_BYTES]; // Байт отметки свежих условий UTC
    char schedules[NETWORK_HTTPS_VOICE_SCHEDULE_BYTES]; // Будильники и напоминания по номеру позиции
    char name[NETWORK_HTTPS_VOICE_NAME_BYTES]; // Байт имени после процентного кодирования
    char temperament[2]; // Настройка характера, ASCII и завершающий нуль
} LocalVoice_t;

/* Поля UTF-8 не попадают в заголовок напрямую. */
static void EncodeHeader(char *output, const char *value)
{
    static const char hex[] = "0123456789ABCDEF"; // Символ по значению полубайта
    size_t length = 0;
    for (const unsigned char *p = (const unsigned char *)value; *p; ++p) {
        unsigned ch = *p;
        bool plain = (ch >= '0' && ch <= '9') || (ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') ||
            ch == '-' || ch == '.' || ch == '_' || ch == '~';
        if (plain)
            output[length++] = ch;
        else {
            output[length++] = '%';
            output[length++] = hex[ch >> 4];
            output[length++] = hex[ch & 15];
        }
    }
    output[length] = 0;
}

static void EncodePlace(char output[NETWORK_HTTPS_VOICE_PLACE_BYTES], const WeatherStatus_t *weather)
{
    if (!weather->configured)
        return;
    char place[WEATHER_PLACE_BYTES + WEATHER_COUNTRY_BYTES + 2];
    if (weather->place[0])
        snprintf(place, sizeof(place), "%s%s%s", weather->place, weather->country[0] ? ", " : "", weather->country);
    else {
        int lat = weather->latitude_cdeg, lon = weather->longitude_cdeg;
        unsigned latitude = lat < 0 ? -lat : lat, longitude = lon < 0 ? -lon : lon;
        snprintf(place, sizeof(place), "%s%u.%02u, %s%u.%02u", lat < 0 ? "-" : "", latitude / 100, latitude % 100,
            lon < 0 ? "-" : "", longitude / 100, longitude % 100);
    }
    EncodeHeader(output, place);
}

void SpeechGateway_SetName(const char *name)
{
    portENTER_CRITICAL(&name_guard);
    strlcpy(voice_name, name, sizeof(voice_name));
    portEXIT_CRITICAL(&name_guard);
}

/* Новый пол действует со следующего запроса шлюза. */
void SpeechGateway_SetPetMale(bool male)
{
    atomic_store(&voice_pet_male, male);
}

/* Снимок отличает отсутствие активных расписаний от недоступных настроек. */
static void EncodeSchedules(char output[NETWORK_HTTPS_VOICE_SCHEDULE_BYTES], const Settings_t *settings)
{
    size_t written = 0;
    for (unsigned index = 0; index < 3 + REMINDER_COUNT; ++index) {
        unsigned slot = index < 3 ? index : index - 3;
        bool reminder = index >= 3;
        const AlarmConfig_t *config = &(reminder ? settings->reminders : settings->alarms)[slot];
        uint32_t date = (reminder ? settings->reminder_dates : settings->alarm_dates)[slot];
        if (index)
            output[written++] = ',';
        if (config->enabled)
            written += snprintf(output + written, NETWORK_HTTPS_VOICE_SCHEDULE_BYTES - written,
                "%02u%02u:%u:%" PRIu32, (unsigned)config->hour, (unsigned)config->minute,
                (unsigned)config->days, date);
        else
            output[written++] = '-';
    }
    output[written] = 0;
}

/* Имя снимается отдельно для фонового распознавания поверх музыки. */
static void ReadVoiceName(LocalVoice_t *local)
{
    char name[sizeof(voice_name)]; // Снимок имени UTF-8 для одного запроса
    portENTER_CRITICAL(&name_guard);
    memcpy(name, voice_name, sizeof(name));
    portEXIT_CRITICAL(&name_guard);
    EncodeHeader(local->name, name);
}

/* Голосовой ответ получает часы и текущие условия из тех же снимков, что экран. */
static void ReadLocalInfo(LocalVoice_t *local)
{
    enum { WEATHER_AGE_SECONDS = 2 * 60 * 60 };
    Sensors_t sensors;
    WeatherStatus_t weather;
    time_t utc;
    uint32_t sync;
    Services_Read(&sensors);
    Settings_t settings;
    bool configured = SettingsBrowser_Snapshot(&settings);
    local->temperament[0] = '0' + (configured ? Setting_Value(&settings, SET_TEMPERAMENT) : TEMPERAMENT_NORMAL);
    if (!sensors.storage_error && configured)
        EncodeSchedules(local->schedules, &settings);
    Weather_Status(&weather);
    EncodePlace(local->place, &weather);
    ReadVoiceName(local);
    if (sensors.clock_valid)
        strftime(local->date, sizeof(local->date), "%Y-%m-%d", &sensors.date);
    size_t written = sensors.clock_valid ? snprintf(local->info, sizeof(local->info),
        "%02u:%02u", (unsigned)sensors.date.tm_hour, (unsigned)sensors.date.tm_min) :
        strlcpy(local->info, "-", sizeof(local->info));
    bool fresh = weather.available && NetworkClock_Now(&utc, &sync) &&
        weather.forecast.current_unix > 0 && weather.forecast.current_unix <= utc &&
        utc - weather.forecast.current_unix <= WEATHER_AGE_SECONDS &&
        weather.forecast.current_unix <= INT64_C(253402300799);
    if (fresh) {
        snprintf(local->info + written, sizeof(local->info) - written, ";%d;%u",
            (int)weather.forecast.current_deci_c, (unsigned)weather.forecast.code);
        snprintf(local->weather_at, sizeof(local->weather_at), "%" PRIu64, (uint64_t)weather.forecast.current_unix);
    }
    else
        strlcpy(local->info + written, ";-;-", sizeof(local->info) - written);
}

/* Между сетевыми вызовами проверяется номер переданного запроса. */
static bool Canceled(void *context)
{
    const SpeechJob_t *job = context;
    return atomic_load_explicit(&active, memory_order_acquire) != job->request;
}

/* Небольшие порции собираются до отправки, конец выпускает остаток кольца. */
static NetworkHttpsStream_t ReadStream(void *context, const void **data, size_t *size)
{
    if (Canceled(context))
        return NETWORK_HTTPS_STREAM_ERROR;
    bool last = atomic_load_explicit(&stream_finished, memory_order_acquire);
    if (!last && xStreamBufferBytesAvailable(stream_pcm) < STREAM_CHUNK_BYTES / 2)
        return NETWORK_HTTPS_STREAM_WAIT;
    *size = xStreamBufferReceive(stream_pcm, stream_chunk, STREAM_CHUNK_BYTES, 0);
    *data = stream_chunk;
    return *size ? NETWORK_HTTPS_STREAM_DATA : last ? NETWORK_HTTPS_STREAM_END : NETWORK_HTTPS_STREAM_WAIT;
}

/* Подпись использует тот же текстовый формат, что отдельный ответ шлюза. */
static void DecodeAnswer(char text[SPEECH_GATEWAY_TEXT_BYTES], const char *encoded)
{
    size_t bytes = 0;
    size_t length = strlen(encoded);
    if (!length || mbedtls_base64_decode((unsigned char *)text, SPEECH_GATEWAY_TEXT_BYTES - 1, &bytes,
            (const unsigned char *)encoded, length) || memchr(text, '\0', bytes)) {
        text[0] = 0;
        return;
    }
    text[bytes] = 0;
}

/* Тихие интервалы получают меньший вес, речь с разной громкостью сохраняет равномерность. */
/* Аудиозадача получает готовый поток вместе с буфером WAV. */
static NetworkHttpsResult_t QueueReply(SpeechJob_t *job, char *body, size_t received)
{
    SpeechGatewayReply_t reply = { .request = job->request, .allocation = body, .music_only = job->music_only };
    reply.stream = fmemopen(body, received, "rb");
    if (!reply.stream)
        return NETWORK_HTTPS_TRANSPORT_ERROR;

    NetworkHttpsResult_t result = NETWORK_HTTPS_INVALID_ARGUMENT;
    if (Wav_Open(reply.stream, &reply.samples)) {
        if (reply.samples > (job->music_only ? SPEECH_GATEWAY_MUSIC_REPLY_MAX_SAMPLES : SPEECH_GATEWAY_REPLY_MAX_SAMPLES))
            result = NETWORK_HTTPS_BODY_TOO_LARGE;
        else if (Canceled(job))
            result = NETWORK_HTTPS_CANCELED;
        else if (xQueueSend(replies, &reply, 0) == pdTRUE)
            return NETWORK_HTTPS_OK;
        else
            result = NETWORK_HTTPS_TRANSPORT_ERROR;
    }
    fclose(reply.stream);
    return result;
}

static void ReleasePcm(SpeechGatewayPcm_t *pcm)
{
    if (atomic_fetch_sub_explicit(&pcm->owners, 1, memory_order_acq_rel) == 1) {
        vStreamBufferDelete(pcm->ring);
        heap_caps_free(pcm);
    }
}

void SpeechGateway_ClosePcm(SpeechGatewayPcm_t *pcm)
{
    if (!pcm)
        return;
    atomic_store_explicit(&pcm->discarded, true, memory_order_release);
    ReleasePcm(pcm);
}

bool SpeechGateway_PcmEnded(SpeechGatewayPcm_t *pcm)
{
    return pcm && atomic_load_explicit(&pcm->state, memory_order_acquire) == REPLY_COMPLETE &&
        !xStreamBufferBytesAvailable(pcm->ring);
}

unsigned SpeechGateway_ReadPcm(SpeechGatewayPcm_t *pcm, int16_t *samples, unsigned count, bool *ended, bool *failed)
{
    size_t bytes = count * sizeof(*samples); // Байты кадра аудиозадачи
    int status = atomic_load_explicit(&pcm->state, memory_order_acquire);
    size_t available = xStreamBufferBytesAvailable(pcm->ring);
    *failed = status == REPLY_FAILED;
    if (*failed || (status == REPLY_RECEIVING && available < bytes))
        return 0;
    size_t take = available < bytes ? available : bytes;
    size_t read = take ? xStreamBufferReceive(pcm->ring, samples, take, 0) : 0;
    *ended = status == REPLY_COMPLETE && read == available;
    return read / sizeof(*samples);
}

/* Очередь удерживает кольцо, пока его не заберёт аудиозадача. */
static NetworkHttpsResult_t QueuePcm(SpeechJob_t *job)
{
    SpeechGatewayPcm_t *pcm = job->reply_pcm;
    SpeechGatewayReply_t reply = { .request = job->request, .samples = pcm->bytes / sizeof(int16_t), .pcm = pcm };
    atomic_fetch_add_explicit(&pcm->owners, 1, memory_order_relaxed);
    if (xQueueSend(replies, &reply, 0) != pdTRUE) {
        ReleasePcm(pcm);
        return NETWORK_HTTPS_TRANSPORT_ERROR;
    }
    pcm->queued = true;
    return NETWORK_HTTPS_OK;
}

/* Ожидает место только в сетевой задаче. Читатель забирает целые отсчёты. */
static NetworkHttpsResult_t WritePcm(SpeechJob_t *job, const void *data, size_t size)
{
    SpeechGatewayPcm_t *pcm = job->reply_pcm;
    int64_t deadline = esp_timer_get_time() + 2000000; // Ожидание освободившегося места, мкс
    while (xStreamBufferSpacesAvailable(pcm->ring) < size) {
        if (Canceled(job))
            return NETWORK_HTTPS_CANCELED;
        if (atomic_load_explicit(&pcm->discarded, memory_order_acquire))
            return NETWORK_HTTPS_OK;
        if (esp_timer_get_time() >= deadline)
            return NETWORK_HTTPS_TIMEOUT;
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    if (atomic_load_explicit(&pcm->discarded, memory_order_acquire))
        return NETWORK_HTTPS_OK;
    return xStreamBufferSend(pcm->ring, data, size, 0) == size ?
        NETWORK_HTTPS_OK : NETWORK_HTTPS_TRANSPORT_ERROR;
}

static NetworkHttpsResult_t ReceivePcm(void *context, const void *data, size_t size, size_t total)
{
    SpeechJob_t *job = context;
    SpeechGatewayPcm_t *pcm = job->reply_pcm;
    if (!data) {
        if (total > SPEECH_GATEWAY_PCM_MAX_SECONDS * 16000 * sizeof(int16_t))
            return NETWORK_HTTPS_BODY_TOO_LARGE;
        pcm = heap_caps_calloc(1, sizeof(*pcm), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!pcm)
            return NETWORK_HTTPS_TRANSPORT_ERROR;
        pcm->ring = xStreamBufferCreateStatic(sizeof(pcm->samples), 1, pcm->samples, &pcm->control);
        if (!pcm->ring) {
            heap_caps_free(pcm);
            return NETWORK_HTTPS_TRANSPORT_ERROR;
        }
        atomic_init(&pcm->owners, 1);
        atomic_init(&pcm->state, REPLY_RECEIVING);
        atomic_init(&pcm->discarded, false);
        pcm->bytes = total;
        job->reply_pcm = pcm;
        return NETWORK_HTTPS_OK;
    }

    const uint8_t *input = data; // Порция TLS может завершиться посередине отсчёта
    NetworkHttpsResult_t result = NETWORK_HTTPS_OK;
    if (pcm->partial) {
        uint8_t sample[] = { pcm->low_byte, *input++ }; // Два байта одного отсчёта
        --size;
        result = WritePcm(job, sample, sizeof(sample));
    }
    pcm->partial = size % sizeof(int16_t);
    if (pcm->partial)
        pcm->low_byte = input[--size];
    if (result == NETWORK_HTTPS_OK && size)
        result = WritePcm(job, input, size);
    if (result == NETWORK_HTTPS_OK && !pcm->queued && xStreamBufferBytesAvailable(pcm->ring) >= REPLY_START_BYTES)
        result = QueuePcm(job);
    return result;
}

static NetworkHttpsResult_t CompletePcm(SpeechJob_t *job, NetworkHttpsResult_t result)
{
    SpeechGatewayPcm_t *pcm = job->reply_pcm;
    if (result == NETWORK_HTTPS_OK && (pcm->partial || (!pcm->queued && !xStreamBufferBytesAvailable(pcm->ring))))
        result = NETWORK_HTTPS_TRANSPORT_ERROR;
    if (result == NETWORK_HTTPS_OK && !pcm->queued)
        result = QueuePcm(job);
    atomic_store_explicit(&pcm->state, result == NETWORK_HTTPS_OK ? REPLY_COMPLETE : REPLY_FAILED, memory_order_release);
    ReleasePcm(pcm);
    job->reply_pcm = NULL;
    return result;
}

/* За WAV передаётся поколение каталога и список названий по порядку индексов. */
static size_t PackCatalog(AudioMusicCatalog_t *catalog, char *wire, size_t capacity,
    char *accounts, size_t accounts_capacity)
{
    if (accounts_capacity)
        accounts[0] = 0;
    if (!Audio_MusicCatalog(catalog) || !catalog->generation || !catalog->count || catalog->count > AUDIO_TRACK_LIMIT)
        return 0;
    unsigned available = 1u << MUSIC_ORIGIN_LOCAL;
    unsigned known = 0;
    unsigned configured = HostedMusic_Configured() ?
        (1u << MUSIC_ORIGIN_YANDEX) | (1u << MUSIC_ORIGIN_VK) : 0;
    for (MusicOrigin_t origin = MUSIC_ORIGIN_YANDEX; origin < MUSIC_ORIGIN_COUNT; ++origin) {
        bool connected;
        if (HostedMusic_Account(origin, &connected)) {
            known |= 1u << origin;
            if (connected)
                available |= 1u << origin;
        }
    }
    int header = snprintf(wire, capacity, "%" PRIu32 ";%u;%u;%u;%u;%u;1\n",
        catalog->generation, catalog->selected, (unsigned)catalog->order, (unsigned)catalog->playing,
        (unsigned)catalog->origin, available);
    if (header < 0 || (size_t)header >= capacity)
        return 0;
    if (accounts_capacity) {
        int length = snprintf(accounts, accounts_capacity, "%u;%u", known, configured);
        if (length < 0 || (size_t)length >= accounts_capacity) {
            accounts[0] = 0;
            return 0;
        }
    }
    size_t used = header;
    for (unsigned index = 0; index < catalog->count; ++index) {
        size_t bytes = strlen(catalog->titles[index]) + 1;
        if (bytes > capacity - used)
            return 0;
        memcpy(wire + used, catalog->titles[index], bytes);
        used += bytes;
    }
    return used;
}

/* Все голосовые запросы используют один ключ устройства при его наличии. */
static NetworkHttpsResult_t PostSpeech(const SpeechJob_t *job, const NetworkHttpsPayload_t *payload,
    char *body, size_t capacity, size_t *received, int *status)
{
    if (!job->key)
        return NetworkHttps_Post(job->url, payload, body, capacity, received, status);
    const NetworkHttpsAuth_t auth = { .username = "petbox", .password = job->key };
    return NetworkHttps_SendAuth(job->url, false, &auth, payload, body, capacity, received, status);
}

/* Реальный вопрос получает сетевой поток сразу после ближайшей проверки отмены. */
static bool ProbeCanceled(void *context)
{
    const int64_t *deadline = context;
    return atomic_load_explicit(&active, memory_order_acquire) || esp_timer_get_time() >= *deadline;
}

static bool ProbeStream(const SpeechJob_t *job, NetworkHttpsSession_t *session)
{
    bool cold = !session->client;
    bool startup = !atomic_load_explicit(&probe_ready, memory_order_acquire);
    int64_t deadline = esp_timer_get_time() + (startup ? PROBE_STARTUP_WINDOW_US :
        cold ? PROBE_COLD_WINDOW_US : PROBE_WINDOW_US);
    const NetworkHttpsPayload_t payload = {
        .content_type = "application/vnd.petbox.voice-probe",
        .canceled = ProbeCanceled,
        .context = &deadline,
        .response_wait_ms = PROBE_WAIT_MS,
        .connect_timeout_ms = startup ? PROBE_STARTUP_CONNECT_MS : cold ? PROBE_COLD_CONNECT_MS : PROBE_CONNECT_MS,
        .ca_pem = job->ca_pem,
        .session = session,
    };
    char body[sizeof("pcm16")]; // ASCII-ответ и завершающий нуль
    size_t received;
    int status;
    if (startup)
        Network_SpeechActive(true);
    NetworkHttpsResult_t result = PostSpeech(job, &payload, body, sizeof(body), &received, &status);
    if (startup)
        Network_SpeechActive(false);
#ifdef PETBOX_AUDIO_DIAG
    ESP_LOGI("speech_net", "Probe result=%d http=%d bytes=%u full=%u retained=%u", result, status,
        (unsigned)received, (unsigned)cold, (unsigned)(session->client != NULL));
#endif
    if (result == NETWORK_HTTPS_OK && status == 200 && received == sizeof("pcm16") - 1 &&
        !memcmp(body, "pcm16", received))
        atomic_store_explicit(&stream_supported, true, memory_order_release);
    if (result == NETWORK_HTTPS_OK && status == 200 &&
        !atomic_exchange_explicit(&probe_ready, true, memory_order_acq_rel))
        ESP_LOGI("speech_net", "Startup gateway ready at %u ms", (unsigned)(esp_timer_get_time() / 1000));
    // Устойчивый HTTP-ответ завершает проверку, временный сбой допускает повтор.
    return result == NETWORK_HTTPS_OK ||
        (result == NETWORK_HTTPS_HTTP_ERROR && status >= 400 && status < 500 && status != 408 && status != 429);
}

/* Возобновленный билет сохраняет срок исходного полного обмена TLS. */
static void SetProbeDeadline(unsigned after_s)
{
    atomic_store_explicit(&probe_after_s, after_s, memory_order_release);
    atomic_store_explicit(&probe_state, PROBE_DONE, memory_order_release);
}

/* Срок считают от полного обмена; без согласования действует прежний интервал. */
static unsigned SessionRenewAt(const NetworkHttpsSession_t *session)
{
    return session->fresh_at_s + (session->renew_after_s ? session->renew_after_s : PROBE_RENEW_S);
}

/* Явный ввод имени отправляет только WAV, без контекста и режима диалога. */
static SpeechGatewayResponse_t RecognizeName(SpeechJob_t *job, NetworkHttpsSession_t *session)
{
    SpeechGatewayResponse_t result = { .request = job->request, .kind = SPEECH_MESSAGE_MESSAGE,
        .result = NETWORK_HTTPS_INVALID_ARGUMENT };
    uint8_t header[WAV_HEADER_BYTES]; // Заголовок записи по позиции байта
    if (!job->streaming && Wav_MakeHeader(header, job->samples)) {
        const NetworkHttpsPayload_t payload = {
            .content_type = "application/vnd.petbox.name-wav",
            .prefix = header,
            .prefix_size = sizeof(header),
            .data = job->allocation + job->offset,
            .data_size = job->samples * sizeof(*job->allocation),
            .canceled = Canceled,
            .context = job,
            .response_wait_ms = SPEECH_GATEWAY_RESPONSE_WAIT_MS,
            .retry_connect = true,
            .ca_pem = job->ca_pem,
            .session = session,
        };
        size_t received = 0;
        int status = 0;
        Network_SpeechActive(true);
        result.result = PostSpeech(job, &payload, result.text, sizeof(result.text), &received, &status);
        Network_SpeechActive(false);
        if (result.result == NETWORK_HTTPS_OK && (status != 200 || received >= sizeof(result.text) ||
            memchr(result.text, 0, received) || strncmp(result.text, "NAME ", sizeof("NAME ") - 1)))
            result.result = NETWORK_HTTPS_INVALID_ARGUMENT;
        if (Canceled(job))
            result.result = NETWORK_HTTPS_CANCELED;
    }
    if (result.result != NETWORK_HTTPS_OK)
        result.text[0] = 0;
    return result;
}

/* Сетевой поток собирает WAV и необязательный снимок плеера. */
static void SpeechTask(void *context)
{
    enum { CATALOG_BYTES = 32 + AUDIO_TRACK_LIMIT * AUDIO_TRACK_TITLE_BYTES };
    QueueHandle_t inbox = context;
    char conversation[NETWORK_HTTPS_VOICE_CONVERSATION_BYTES] = {0}; // Токен текущего диалога в RAM
    char conversation_url[SPEECH_GATEWAY_URL_BYTES] = {0}; // Адрес выдавшего токен шлюза
    unsigned epoch = 0; // Диалог, которому принадлежит токен
    LocalVoice_t acknowledged = {0}; // Последние подтверждённые поля этого диалога
    char *acknowledged_catalog = NULL; // Подтверждённое приложение к WAV в PSRAM
    size_t acknowledged_size = 0; // Размер сохранённого каталога, байты
    bool synchronized = false;
    static NetworkHttpsSession_t session; // Билет TLS использует только эта задача
    unsigned probe_attempts = 0; // Число фоновых сетевых попыток до первого диалога
    for (;;) {
        SpeechJob_t job;
        if (xQueueReceive(inbox, &job, portMAX_DELAY) != pdTRUE)
            continue;
        if (!job.request) {
            if (atomic_load_explicit(&active, memory_order_acquire)) {
                atomic_store_explicit(&probe_state, PROBE_IDLE, memory_order_release);
                continue;
            }
            unsigned now = (unsigned)(esp_timer_get_time() / 1000000);
            if (session.client && now >= SessionRenewAt(&session))
                NetworkHttps_ClearSession(&session);
            bool done = ProbeStream(&job, &session);
            if (session.client) {
                probe_attempts = 0;
                SetProbeDeadline(SessionRenewAt(&session));
            } else if (done || ++probe_attempts >= PROBE_ATTEMPTS) {
                probe_attempts = 0;
                SetProbeDeadline((unsigned)(esp_timer_get_time() / 1000000) + PROBE_RETRY_S);
            } else {
                atomic_store_explicit(&probe_state, PROBE_IDLE, memory_order_release);
            }
            continue;
        }
        if (job.entry_reason && !strcmp(job.entry_reason, "name_input")) {
            SpeechGatewayResponse_t result = RecognizeName(&job, &session);
            if (session.client) {
                probe_attempts = 0;
                SetProbeDeadline(SessionRenewAt(&session));
            } else
                atomic_store_explicit(&probe_state, PROBE_IDLE, memory_order_release);
            heap_caps_free(job.allocation);
            xQueueOverwrite(atomic_load_explicit(&responses, memory_order_acquire), &result);
            atomic_store_explicit(&active, 0, memory_order_release);
            continue;
        }
        uint8_t header[WAV_HEADER_BYTES];
        char *catalog_buffer = heap_caps_malloc(sizeof(AudioMusicCatalog_t) + CATALOG_BYTES, MALLOC_CAP_SPIRAM);
        char *catalog_wire = catalog_buffer ? catalog_buffer + sizeof(AudioMusicCatalog_t) : NULL;
        char music_accounts[8] = {0}; // Проверенные и настроенные сервисы в двух битовых масках
        size_t catalog_size = catalog_wire ? PackCatalog((AudioMusicCatalog_t *)catalog_buffer,
            catalog_wire, CATALOG_BYTES, music_accounts, sizeof(music_accounts)) : 0;
        LocalVoice_t local = {0}; // Снимок для текущей отправки
        // Токен действителен только в том же сеансе и на том же шлюзе.
        if (job.music_only)
            ReadVoiceName(&local);
        else {
            ReadLocalInfo(&local);
            if (epoch != job.conversation_epoch || strcmp(conversation_url, job.url)) {
                conversation[0] = 0;
                synchronized = false;
                epoch = job.conversation_epoch;
                strlcpy(conversation_url, job.url, sizeof(conversation_url));
            }
        }
        bool unchanged = !job.music_only && synchronized && conversation[0] &&
            !memcmp(&local, &acknowledged, sizeof(local)) && catalog_size == acknowledged_size &&
            (!catalog_size || !memcmp(catalog_wire, acknowledged_catalog, catalog_size));
        char played[12] = {0}; // Позиция в последнем ответе, кадры PCM
        if (!job.music_only) {
            unsigned interrupted = atomic_exchange_explicit(&interrupted_reply, 0, memory_order_acq_rel);
            if (interrupted && conversation[0])
                snprintf(played, sizeof(played), "%u", interrupted - 1);
        }
        char music_position[40] = {0}; // Позиция и длительность в секундах, номер серверного выбора
        if (!job.music_only && catalog_size) {
            AudioStatus_t playback;
            Audio_Status(&playback);
            snprintf(music_position, sizeof(music_position), "%u;%u;%" PRIu64,
                (unsigned)playback.music_elapsed_s, (unsigned)playback.music_duration_s, playback.music_selection_revision);
        }
        const NetworkHttpsVoiceHeaders_t full = {
            .music_position = music_position[0] ? music_position : NULL,
            .music_accounts = catalog_size ? music_accounts : NULL,
            .reply_played = played[0] ? played : NULL,
            .request = voice_types[job.kind],
            .entry_reason = job.entry_reason,
            .conversation = job.music_only ? NULL : conversation[0] ? conversation : "new",
            .local_info = job.music_only ? NULL : local.info,
            .place = local.place[0] ? local.place : NULL,
            .date = local.date[0] ? local.date : NULL,
            .weather_at = local.weather_at[0] ? local.weather_at : NULL,
            .schedules = local.schedules[0] ? local.schedules : NULL,
            .name = local.name[0] ? local.name : NULL,
            .gender = job.music_only ? NULL : atomic_load(&voice_pet_male) ? "male" : "female",
            .temperament = job.music_only ? NULL : local.temperament,
            .state = job.music_only ? NULL : "full",
            .music_only = job.music_only,
        };
        NetworkHttpsVoiceHeaders_t voice = full;
        if (unchanged) {
            voice = (NetworkHttpsVoiceHeaders_t){
                .request = full.request, .entry_reason = full.entry_reason, .conversation = conversation, .state = "same",
                .music_position = full.music_position,
                .music_accounts = full.music_accounts,
                .reply_played = full.reply_played,
                .gender = full.gender,
                .recovery = job.streaming ? "1" : NULL,
            };
        }
        NetworkHttpsPayload_t payload = {
            .content_type = job.streaming ? "application/vnd.petbox.pcm" : "audio/wav",
            .prefix = header,
            .prefix_size = job.streaming ? 0 : sizeof(header),
            .data = job.streaming ? NULL : job.allocation + job.offset,
            .data_size = job.streaming ? 0 : job.samples * sizeof(*job.allocation),
            .stream = job.streaming ? ReadStream : NULL,
            .suffix = catalog_wire,
            .suffix_size = unchanged ? 0 : catalog_size,
            .canceled = Canceled,
            .context = &job,
            .voice = &voice,
            .response_wait_ms = SPEECH_GATEWAY_RESPONSE_WAIT_MS,
            .retry_connect = true,
            .ca_pem = job.ca_pem,
            .receive_pcm = job.music_only ? NULL : ReceivePcm,
            .reply_limit_seconds = job.music_only ? 0 : SPEECH_GATEWAY_PCM_MAX_SECONDS,
            .session = &session,
        };
        SpeechGatewayResponse_t result = {
            .request = job.request,
            .result = NETWORK_HTTPS_INVALID_ARGUMENT,
            .kind = job.kind == SPEECH_MESSAGE_AUTO ? SPEECH_MESSAGE_MESSAGE : job.kind,
            .music_only = job.music_only,
        };
        char music_body[SPEECH_GATEWAY_TEXT_BYTES]; // Резерв короткого текстового ответа в байтах UTF-8
        size_t body_capacity = (job.music_only ? SPEECH_GATEWAY_MUSIC_REPLY_MAX_BYTES : SPEECH_GATEWAY_REPLY_MAX_BYTES) + 1;
        char *body = heap_caps_malloc(body_capacity, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (job.music_only) {
            if (body) {
                voice.music_reply_wav = true;
                voice.gender = atomic_load(&voice_pet_male) ? "male" : "female";
            } else {
                body = music_body;
                body_capacity = sizeof(music_body);
            }
        }
        int status = 0;
        size_t received = 0;
        if (!body)
            result.result = NETWORK_HTTPS_TRANSPORT_ERROR;
        else if (job.streaming || Wav_MakeHeader(header, job.samples)) {
            Network_SpeechActive(true);
            result.result = PostSpeech(&job, &payload, body, body_capacity, &received, &status);
            // После перезапуска шлюз просит снимок заново для этой же записи.
            size_t prefix_size = sizeof(recovery_prompt) - 1; // Длина ASCII-префикса ответа, байты
            bool retained = job.streaming && unchanged && result.result == NETWORK_HTTPS_OK && status == 200 &&
                received == prefix_size + NETWORK_HTTPS_VOICE_CONVERSATION_BYTES - 1 &&
                !memcmp(body, recovery_prompt, prefix_size) && NetworkHttps_VoiceToken(body + prefix_size);
            bool retry_wav = !job.streaming && unchanged && result.result == NETWORK_HTTPS_HTTP_ERROR && status == 409;
            if ((retained || retry_wav) && !Canceled(&job)) {
                char recovery[NETWORK_HTTPS_VOICE_CONVERSATION_BYTES]; // Токен сохраняется отдельно от буфера ответа
                unchanged = false;
                voice = full;
                voice.conversation = "new";
                payload.suffix_size = catalog_size;
                if (retained) {
                    memcpy(recovery, body + prefix_size, sizeof(recovery));
                    voice.recovery = recovery;
                    payload.content_type = "application/vnd.petbox.voice-recover";
                    payload.stream = NULL;
                }
                result.result = PostSpeech(&job, &payload, body, body_capacity, &received, &status);
            }
            Network_SpeechActive(false);
        }
        bool pcm_reply = job.reply_pcm != NULL;
        if (pcm_reply)
            result.result = CompletePcm(&job, result.result);
#ifdef PETBOX_AUDIO_DIAG
        ESP_LOGI("speech_net", "Reply request=%" PRIu32 " result=%d http=%d streaming=%u pcm=%u bytes=%u",
            job.request, result.result, status, (unsigned)job.streaming, (unsigned)pcm_reply, (unsigned)received);
#endif
        if (session.client) {
            probe_attempts = 0;
            SetProbeDeadline(SessionRenewAt(&session));
        } else {
            atomic_store_explicit(&probe_state, PROBE_IDLE, memory_order_release);
        }
        if (!job.music_only) {
            if (result.result == NETWORK_HTTPS_OK) {
                atomic_store_explicit(&stream_supported, !strcmp(voice.response_stream, "pcm16"), memory_order_release);
            } else if (job.streaming && (status == 400 || status == 415)) {
                atomic_store_explicit(&stream_supported, false, memory_order_release);
            }
            synchronized = result.result == NETWORK_HTTPS_OK && !strcmp(voice.response_state, "ok") &&
                NetworkHttps_VoiceToken(voice.response_conversation);
            if (synchronized && !unchanged) {
                if (catalog_size && !acknowledged_catalog)
                    acknowledged_catalog = heap_caps_malloc(CATALOG_BYTES, MALLOC_CAP_SPIRAM);
                synchronized = !catalog_size || acknowledged_catalog;
                if (synchronized) {
                    acknowledged = local;
                    acknowledged_size = catalog_size;
                    if (catalog_size)
                        memcpy(acknowledged_catalog, catalog_wire, catalog_size);
                }
            }
        }
        heap_caps_free(catalog_buffer);

        if (result.result == NETWORK_HTTPS_OK) {
            if (Canceled(&job))
                result.result = NETWORK_HTTPS_CANCELED;
            else if (job.music_only && (status != 200 || !received))
                result.result = NETWORK_HTTPS_INVALID_ARGUMENT;
            else if (pcm_reply) {
                result.audio = true;
                DecodeAnswer(result.text, voice.response_answer);
            }
            else if (received >= 4 && !memcmp(body, "RIFF", 4)) {
                DecodeAnswer(result.text, voice.response_answer);
                VoicePlan_t plan;
                if (job.music_only && (!voice.music_reply_wav ||
                    strncmp(result.text, "ACTION ", sizeof("ACTION ") - 1) ||
                    !VoiceCommand_MusicPlan(result.text + sizeof("ACTION ") - 1, &plan)))
                    result.result = NETWORK_HTTPS_INVALID_ARGUMENT;
                else
                    result.result = QueueReply(&job, body, received);
                result.audio = result.result == NETWORK_HTTPS_OK;
                if (result.audio)
                    body = NULL;
            }
            else if (received >= sizeof(result.text))
                result.result = NETWORK_HTTPS_BODY_TOO_LARGE;
            else if (memchr(body, '\0', received))
                result.result = NETWORK_HTTPS_INVALID_ARGUMENT;
            else
                memcpy(result.text, body, received + 1);
        }
        if (body != music_body)
            heap_caps_free(body);

        if (!job.music_only && result.result == NETWORK_HTTPS_OK) {
            if (job.kind == SPEECH_MESSAGE_AUTO && !strcmp(voice.response_type, voice_types[SPEECH_MESSAGE_WISH]))
                result.kind = SPEECH_MESSAGE_WISH;
            if (epoch == atomic_load_explicit(&conversation_epoch, memory_order_acquire) &&
                !Canceled(&job) && NetworkHttps_VoiceToken(voice.response_conversation))
                memcpy(conversation, voice.response_conversation, sizeof(conversation));
        }
        else if (result.result != NETWORK_HTTPS_OK) {
            result.speech_unrecognized = !job.music_only && result.result == NETWORK_HTTPS_HTTP_ERROR && status == 422;
            result.text[0] = 0;
            SpeechGatewayClip_t clip = { .request = job.request, .allocation = job.allocation };
            if (!job.music_only && !job.streaming && !Canceled(&job) && xQueueSend(returned, &clip, 0) == pdTRUE)
                job.allocation = NULL;
        }
        heap_caps_free(job.allocation);
        xQueueOverwrite(atomic_load_explicit(&responses, memory_order_acquire), &result);
        atomic_store_explicit(&active, 0, memory_order_release);
    }
}

/* Вход вмещает пробу без номера и один реальный запрос. */
static bool InitGateway(void)
{
    unsigned psram = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
    QueueHandle_t inbox = xQueueCreateWithCaps(2, sizeof(SpeechJob_t), psram);
    QueueHandle_t outbox = xQueueCreateWithCaps(1, sizeof(SpeechGatewayResponse_t), psram);
    QueueHandle_t clips = xQueueCreate(1, sizeof(SpeechGatewayClip_t));
    QueueHandle_t audio = xQueueCreate(1, sizeof(SpeechGatewayReply_t));
    enum { SPEECH_STACK_BYTES = 8192 }; // Запас для первого TLS-соединения, байты
    // Стек сетевой задачи не занимает память DMA, пока работает локальный детектор.
    unsigned stack_caps = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
    if (inbox && outbox && clips && audio &&
        xTaskCreateWithCaps(SpeechTask, "speech_net", SPEECH_STACK_BYTES, inbox, 3, NULL, stack_caps) == pdPASS) {
        jobs = inbox;
        returned = clips;
        replies = audio;
        atomic_store_explicit(&responses, outbox, memory_order_release);
        return true;
    }
    if (inbox)
        vQueueDeleteWithCaps(inbox);
    if (outbox)
        vQueueDeleteWithCaps(outbox);
    if (clips)
        vQueueDelete(clips);
    if (audio)
        vQueueDelete(audio);
    return false;
}

static size_t GatewayUrlLength(const char *url)
{
    size_t length = url ? strnlen(url, SPEECH_GATEWAY_URL_BYTES) : 0;
    return length > 8 && length < SPEECH_GATEWAY_URL_BYTES && !strncmp(url, "https://", 8) ? length : 0;
}

bool SpeechGateway_Probe(const char *url, const char *ca_pem, const char *key)
{
    unsigned state = atomic_load_explicit(&probe_state, memory_order_acquire);
    unsigned now = (unsigned)(esp_timer_get_time() / 1000000);
    if (state == PROBE_DONE && now < atomic_load_explicit(&probe_after_s, memory_order_acquire))
        return true;
    if (state == PROBE_QUEUED || atomic_load_explicit(&active, memory_order_acquire))
        return false;
    size_t length = GatewayUrlLength(url);
    if (!length || (!jobs && !InitGateway()))
        return false;
    SpeechJob_t job = { .ca_pem = ca_pem, .key = key };
    memcpy(job.url, url, length + 1);
    atomic_store_explicit(&probe_state, PROBE_QUEUED, memory_order_release);
    if (xQueueSend(jobs, &job, 0) != pdTRUE)
        atomic_store_explicit(&probe_state, PROBE_IDLE, memory_order_release);
    return false;
}

bool SpeechGateway_ProbeReady(void)
{
    return atomic_load_explicit(&probe_ready, memory_order_acquire);
}

static bool Submit(const char *url, const char *ca_pem, const char *key, uint32_t request, int16_t *allocation,
    unsigned offset, unsigned samples, SpeechMessageKind_t kind, bool music_only, bool streaming, const char *entry_reason)
{
    if (!request || request > INT32_MAX || (!streaming && (!allocation || !samples || samples > (UINT32_MAX - 36) / 2)) ||
        (unsigned)kind > SPEECH_MESSAGE_WISH)
        return false;
    size_t length = GatewayUrlLength(url);
    if (!length)
        return false;
    uint32_t available = 0;
    if (!atomic_compare_exchange_strong_explicit(&active, &available, request,
        memory_order_acq_rel, memory_order_acquire))
        return false;
    if (jobs || InitGateway()) {
        if (streaming) {
            if (!stream_pcm)
                stream_pcm = xStreamBufferCreateWithCaps(STREAM_RING_BYTES, 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
            if (!stream_chunk)
                stream_chunk = heap_caps_malloc(STREAM_CHUNK_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
            if (!stream_pcm || !stream_chunk || xStreamBufferReset(stream_pcm) != pdPASS) {
                atomic_store_explicit(&active, 0, memory_order_release);
                return false;
            }
            atomic_store_explicit(&stream_finished, false, memory_order_release);
        }
        SpeechJob_t job = {
            .request = request, .allocation = allocation, .offset = offset, .samples = samples,
            .kind = kind, .music_only = music_only, .streaming = streaming, .entry_reason = entry_reason,
            .conversation_epoch = atomic_load_explicit(&conversation_epoch, memory_order_acquire),
            .ca_pem = ca_pem, .key = key
        };
        memcpy(job.url, url, length + 1);
        if (xQueueSend(jobs, &job, 0) == pdTRUE)
            return true;
    }
    atomic_store_explicit(&active, 0, memory_order_release);
    return false;
}

bool SpeechGateway_Start(const char *url, const char *ca_pem, const char *key, uint32_t request, int16_t *allocation,
    unsigned offset, unsigned samples, SpeechMessageKind_t kind, const char *entry_reason)
{
    return Submit(url, ca_pem, key, request, allocation, offset, samples, kind, false, false, entry_reason);
}

bool SpeechGateway_BeginStream(const char *url, const char *ca_pem, const char *key, uint32_t request,
    const char *entry_reason)
{
    return atomic_load_explicit(&stream_supported, memory_order_acquire) &&
        Submit(url, ca_pem, key, request, NULL, 0, 0, SPEECH_MESSAGE_AUTO, false, true, entry_reason);
}

bool SpeechGateway_FeedStream(uint32_t request, const int16_t *pcm, unsigned samples)
{
    size_t bytes = samples * sizeof(*pcm);
    if (!request || atomic_load_explicit(&active, memory_order_acquire) != request ||
        xStreamBufferSpacesAvailable(stream_pcm) < bytes)
        return false;
    return xStreamBufferSend(stream_pcm, pcm, bytes, 0) == bytes;
}

void SpeechGateway_EndStream(uint32_t request)
{
    if (atomic_load_explicit(&active, memory_order_acquire) == request)
        atomic_store_explicit(&stream_finished, true, memory_order_release);
}

bool SpeechGateway_Music(const char *url, const char *ca_pem, const char *key, uint32_t request,
    int16_t *allocation, unsigned samples)
{
    return Submit(url, ca_pem, key, request, allocation, 0, samples, SPEECH_MESSAGE_MESSAGE, true, false, NULL);
}

void SpeechGateway_Cancel(uint32_t request)
{
    if (request && request <= INT32_MAX) {
        uint32_t canceled = request | (UINT32_C(1) << 31);
        atomic_compare_exchange_strong_explicit(&active, &request, canceled,
            memory_order_acq_rel, memory_order_acquire);
    }
}

bool SpeechGateway_Busy(void)
{
    return atomic_load_explicit(&active, memory_order_acquire) != 0;
}

/* Аудиозадача сохраняет позицию до освобождения потока ответа. */
void SpeechGateway_ReplyInterrupted(unsigned played_frames)
{
    atomic_store_explicit(&interrupted_reply, played_frames + 1, memory_order_release);
}

bool SpeechGateway_HasInterruptedReply(void)
{
    return atomic_load_explicit(&interrupted_reply, memory_order_acquire) != 0;
}

void SpeechGateway_EndConversation(void)
{
    atomic_store_explicit(&interrupted_reply, 0, memory_order_release);
    atomic_fetch_add_explicit(&conversation_epoch, 1, memory_order_release);
}

bool SpeechGateway_Response(SpeechGatewayResponse_t *response)
{
    QueueHandle_t outbox = atomic_load_explicit(&responses, memory_order_acquire);
    return outbox && response && xQueueReceive(outbox, response, 0) == pdTRUE;
}

bool SpeechGateway_TakeClip(SpeechGatewayClip_t *clip)
{
    return returned && xQueueReceive(returned, clip, 0) == pdTRUE;
}

bool SpeechGateway_TakeReply(SpeechGatewayReply_t *reply)
{
    return replies && reply && xQueueReceive(replies, reply, 0) == pdTRUE;
}
