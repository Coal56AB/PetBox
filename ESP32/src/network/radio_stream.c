#include "radio_stream.h"

#include <inttypes.h>
#include <string.h>
#include <strings.h>
#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/task.h"
#include "network.h"
#include "network_clock.h"

enum {
    RING_BYTES = 32768,
    READ_BYTES = 512,
    IO_TIMEOUT_MS = 750,
    QUIET_TIMEOUT_MS = 8000,
    ROOM_WAIT_MS = 10,
    RADIO_IDLE_MS = 2000,
};

typedef enum { RADIO_STOPPED, RADIO_OPEN, RADIO_EOF, RADIO_FAILED } RadioState_t;
typedef enum { RADIO_LENGTH, RADIO_CHUNKED, RADIO_CLOSE } RadioFraming_t;

typedef struct {
    uint32_t generation;        // Номер команды запуска или остановки
    RadioState_t state;         // Итог текущего поколения
    char url[RADIO_URL_BYTES];  // Адрес активного запроса, байты ASCII
    const char *ca_pem;         // Постоянный доверенный PEM или NULL
    unsigned setup_timeout_ms; // Общий предел установки текущего потока, мс
    size_t readPos;             // Позиция чтения в кольце, байты
    size_t used;                // Число доступных байтов
} RadioShared_t;

typedef struct {
    bool typeSeen;     // Пришел заголовок Content-Type
    bool lengthSeen;   // Пришел заголовок Content-Length
    bool chunked;      // Пришел Transfer-Encoding: chunked
    bool rejected;     // Заголовки исключают безопасную передачу PCM-декодеру
    bool finished;     // Основные заголовки уже проверены
} RadioHeaders_t;

static RadioShared_t shared;
static portMUX_TYPE guard = portMUX_INITIALIZER_UNLOCKED;
static TaskHandle_t worker;
static uint8_t *ring;

/* URL не содержит управляющих знаков, фрагмента, пробелов или userinfo. */
bool RadioStream_ValidUrl(const char *url)
{
    if (!url)
        return false;
    size_t length = strnlen(url, RADIO_URL_BYTES);
    if (!length || length == RADIO_URL_BYTES)
        return false;
    size_t scheme;
    if (!strncmp(url, "http://", 7))
        scheme = 7;
    else if (!strncmp(url, "https://", 8))
        scheme = 8;
    else
        return false;
    for (size_t i = scheme; i < length; ++i) {
        unsigned char ch = url[i];
        if (ch <= ' ' || ch >= 127 || ch == '\\' || ch == '#')
            return false;
    }

    const char *host = url + scheme;
    const char *end = host + strcspn(host, "/?");
    if (host == end || memchr(host, '@', end - host) || memchr(host, '%', end - host))
        return false;
    const char *port = memchr(host, ':', end - host);
    if (*host == '[') {
        const char *close = memchr(host, ']', end - host);
        if (!close || close == host + 1 || (close + 1 < end && close[1] != ':'))
            return false;
        port = close + 1 < end ? close + 1 : NULL;
    } else if (host == port || memchr(host, '[', end - host) || memchr(host, ']', end - host)) {
        return false;
    }
    if (port) {
        unsigned number = 0;
        for (const char *digit = port + 1; digit < end; ++digit) {
            if (*digit < '0' || *digit > '9' || number > UINT16_MAX / 10)
                return false;
            number = number * 10 + (*digit - '0');
        }
        if (!number || number > UINT16_MAX)
            return false;
    }
    return true;
}

/* Чтение и публикация ограничены одним блоком даже при большом запросе. */
size_t RadioStream_Read(uint8_t *dst, size_t cap, bool *ended, bool *error)
{
    if (cap > READ_BYTES)
        cap = READ_BYTES;
    portENTER_CRITICAL(&guard);
    size_t count = cap < shared.used ? cap : shared.used;
    if (count) {
        size_t first = RING_BYTES - shared.readPos;
        if (first > count)
            first = count;
        memcpy(dst, ring + shared.readPos, first);
        memcpy(dst + first, ring, count - first);
        shared.readPos = (shared.readPos + count) % RING_BYTES;
        shared.used -= count;
    }
    *ended = !shared.used && (shared.state == RADIO_EOF || shared.state == RADIO_STOPPED);
    *error = !shared.used && shared.state == RADIO_FAILED;
    portEXIT_CRITICAL(&guard);
    return count;
}

/* Остановка меняет поколение до того, как работник завершит сетевой вызов. */
void RadioStream_Stop(void)
{
    portENTER_CRITICAL(&guard);
    ++shared.generation;
    shared.state = RADIO_STOPPED;
    shared.readPos = 0;
    shared.used = 0;
    portEXIT_CRITICAL(&guard);
    if (worker)
        xTaskNotifyGive(worker);
}

/* Возвращает место текущего потока или признак отмененной команды. */
static int Room(uint32_t generation)
{
    portENTER_CRITICAL(&guard);
    int room = shared.generation == generation ? (int)(RING_BYTES - shared.used) : -1;
    portEXIT_CRITICAL(&guard);
    return room;
}

/* Байты устаревшего вызова не переходят в новое поколение. */
static bool Publish(uint32_t generation, const uint8_t *data, size_t count)
{
    portENTER_CRITICAL(&guard);
    bool active = shared.generation == generation;
    if (active) {
        size_t pos = (shared.readPos + shared.used) % RING_BYTES;
        size_t first = RING_BYTES - pos;
        if (first > count)
            first = count;
        memcpy(ring + pos, data, first);
        memcpy(ring, data + first, count - first);
        shared.used += count;
    }
    portEXIT_CRITICAL(&guard);
    return active;
}

/* Снимок Wi-Fi и время I/O читаются только сетевой задачей. */
static bool Online(void)
{
    NetworkStatus_t status;
    Network_Status(&status);
    return status.phase == NETWORK_ONLINE;
}

static int64_t Now(void)
{
    return esp_timer_get_time() / 1000;
}

/* Интервал ожидания SDK ограничен оставшимся временем текущего этапа. */
static bool PrepareIo(esp_http_client_handle_t client, uint32_t generation, int64_t deadline, int limit_ms)
{
    int64_t remaining = deadline - Now();
    if (Room(generation) < 0 || !Online() || remaining <= 0)
        return false;
    int timeout = remaining < limit_ms ? (int)remaining : limit_ms;
    return esp_http_client_set_timeout_ms(client, timeout) == ESP_OK;
}

/* MIME-тип сравнивается отдельно от необязательных параметров. */
static bool MediaType(const char *value, const char *type)
{
    size_t length = strlen(type);
    if (strncasecmp(value, type, length))
        return false;
    value += length;
    value += strspn(value, " \t");
    return !*value || *value == ';';
}

/* Явные границы ответа отличают HTTP chunked от потока до закрытия сокета. */
static esp_err_t OnHttp(esp_http_client_event_t *event)
{
    RadioHeaders_t *headers = event->user_data;
    if (event->event_id != HTTP_EVENT_ON_HEADER || headers->finished)
        return ESP_OK;
    const char *key = event->header_key;
    const char *value = event->header_value;
    if (!key || !value)
        return ESP_OK;
    if (!strcasecmp(key, "Content-Type")) {
        headers->rejected |= headers->typeSeen || !MediaType(value, "audio/mpeg");
        headers->typeSeen = true;
    } else if (!strcasecmp(key, "Content-Encoding")) {
        headers->rejected |= strcasecmp(value, "identity") != 0;
    } else if (!strcasecmp(key, "Transfer-Encoding")) {
        headers->rejected |= headers->chunked || strcasecmp(value, "chunked") != 0;
        headers->chunked = true;
    } else if (!strcasecmp(key, "Content-Length")) {
        headers->rejected |= headers->lengthSeen;
        headers->lengthSeen = true;
    } else if (!strcasecmp(key, "icy-metaint")) {
        // Без запроса ICY-метаданных в потоке допустимы только аудиобайты.
        value += strspn(value, "0 \t");
        headers->rejected |= *value != '\0';
    }
    return ESP_OK;
}

/* Короткий буфер чтения и ожидание места ограничивают объем сетевой очереди. */
static RadioState_t Receive(esp_http_client_handle_t client, uint32_t generation, RadioFraming_t framing, int64_t length)
{
    uint8_t data[READ_BYTES];
    int64_t received = 0;
    int64_t deadline = Now() + QUIET_TIMEOUT_MS;
    int64_t full_since = -1;
    bool idle = false;
#ifdef PETBOX_AUDIO_DIAG
    bool first_byte_logged = false;
#endif
    for (;;) {
        int room = Room(generation);
        if (room < 0)
            return RADIO_FAILED;
        if (!Online()) {
            ESP_LOGW("radio_stream", "Network lost during audio");
            return RADIO_FAILED;
        }
        if (!room) {
            int64_t now = Now();
            if (full_since < 0)
                full_since = now;
            if (!idle && now - full_since >= RADIO_IDLE_MS) {
                idle = true;
                Network_RadioActive(false);
            }
            ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(ROOM_WAIT_MS));
            continue;
        }
        /* Заполненное кольцо не расходует срок ожидания сетевых данных. */
        if (full_since >= 0) {
            full_since = -1;
            deadline = Now() + QUIET_TIMEOUT_MS;
            if (idle) {
                idle = false;
                Network_RadioActive(true);
            }
        }
        if (!PrepareIo(client, generation, deadline, IO_TIMEOUT_MS)) {
            if (Room(generation) >= 0)
                ESP_LOGW("radio_stream", "Audio read deadline");
            return RADIO_FAILED;
        }
        if (room > READ_BYTES)
            room = READ_BYTES;
        int got = esp_http_client_read(client, (char *)data, room);
        if (got > 0) {
#ifdef PETBOX_AUDIO_DIAG
            if (!first_byte_logged) {
                first_byte_logged = true;
                ESP_LOGI("music_latency", "t_us=%" PRId64 " event=stream_first_byte bytes=%d", esp_timer_get_time(), got);
            }
#endif
            if (got > room || (framing == RADIO_LENGTH && got > length - received) ||
                !Publish(generation, data, (size_t)got))
                return RADIO_FAILED;
            if (framing == RADIO_LENGTH) {
                received += got;
                if (received == length)
                    return RADIO_EOF;
            }
            deadline = Now() + QUIET_TIMEOUT_MS;
        } else if (got != -ESP_ERR_HTTP_EAGAIN) {
            if (got < 0) {
                ESP_LOGW("radio_stream", "Audio HTTP read failed (%d)", got);
                return RADIO_FAILED;
            }
            // При отсутствии границ FIN завершает поток. Для chunked обязателен последний чанк.
            if (framing == RADIO_CLOSE)
                return RADIO_EOF;
            if (framing == RADIO_LENGTH && received != length) {
                ESP_LOGW("radio_stream", "Incomplete audio body: %" PRId64 "/%" PRId64 " bytes", received, length);
                return RADIO_FAILED;
            }
            if (esp_http_client_is_complete_data_received(client))
                return RADIO_EOF;
            ESP_LOGW("radio_stream", "Incomplete chunked audio body");
            return RADIO_FAILED;
        }
    }
}

/* Один GET поддерживает прямой MP3 без изменяющих тело кодировок и авторизации. */
static RadioState_t Run(const char *url, const char *ca_pem, uint32_t generation, unsigned setup_timeout_ms)
{
    bool secure = !strncmp(url, "https://", 8);
    time_t utc;
    uint32_t sync;
    if (!Online() || (secure && !NetworkClock_Now(&utc, &sync)))
        return RADIO_FAILED;
    RadioHeaders_t headers = {0};
    esp_http_client_config_t config = {
        .url = url,
        .method = HTTP_METHOD_GET,
        .transport_type = secure ? HTTP_TRANSPORT_OVER_SSL : HTTP_TRANSPORT_OVER_TCP,
        .cert_pem = secure ? ca_pem : NULL,
        .crt_bundle_attach = secure && !ca_pem ? esp_crt_bundle_attach : NULL,
        .skip_cert_common_name_check = false,
        .timeout_ms = setup_timeout_ms,
        .disable_auto_redirect = true,
        .max_authorization_retries = -1,
        .buffer_size = READ_BYTES,
        .buffer_size_tx = RADIO_URL_BYTES + sizeof("GET  HTTP/1.1\r\n"),
        .event_handler = OnHttp,
        .user_data = &headers,
    };
    esp_http_client_handle_t client = esp_http_client_init(&config);
    if (!client)
        return RADIO_FAILED;

    RadioState_t result = RADIO_FAILED;
    bool accepted = false; // Заголовки пригодны для передачи MP3
    /* Соединение и первые заголовки делят один срок, чтение потока идет короткими интервалами. */
    int64_t deadline = Now() + setup_timeout_ms;
    if (esp_http_client_set_header(client, "Accept-Encoding", "identity") == ESP_OK &&
        esp_http_client_set_header(client, "Connection", "close") == ESP_OK &&
        PrepareIo(client, generation, deadline, setup_timeout_ms)) {
#ifdef PETBOX_AUDIO_DIAG
        int64_t open_at = esp_timer_get_time();
#endif
        bool opened = esp_http_client_open(client, 0) == ESP_OK;
#ifdef PETBOX_AUDIO_DIAG
        int64_t opened_at = esp_timer_get_time();
        ESP_LOGI("music_latency", "t_us=%" PRId64 " event=stream_open result=%u elapsed_us=%" PRId64,
            opened_at, (unsigned)opened, opened_at - open_at);
#endif
        if (opened && PrepareIo(client, generation, deadline, setup_timeout_ms)) {
#ifdef PETBOX_AUDIO_DIAG
            int64_t headers_at = esp_timer_get_time();
#endif
            int64_t length = esp_http_client_fetch_headers(client);
            headers.finished = true;
            int status = esp_http_client_get_status_code(client);
            bool prepared = length >= 0 && PrepareIo(client, generation, deadline, IO_TIMEOUT_MS);
#ifdef PETBOX_AUDIO_DIAG
            int64_t headers_done = esp_timer_get_time();
            ESP_LOGI("music_latency", "t_us=%" PRId64 " event=stream_headers status=%d type=%u rejected=%u"
                " prepared=%u elapsed_us=%" PRId64, headers_done, status, (unsigned)headers.typeSeen,
                (unsigned)headers.rejected, (unsigned)prepared, headers_done - headers_at);
#endif
            if (prepared && status == 200 && headers.typeSeen && !headers.rejected &&
                !(headers.chunked && headers.lengthSeen)) {
                // SDK помечает оба варианта без Content-Length как chunked, даже когда TE отсутствует.
                accepted = true;
                RadioFraming_t framing = headers.lengthSeen ? RADIO_LENGTH : headers.chunked ? RADIO_CHUNKED : RADIO_CLOSE;
                result = headers.lengthSeen && !length ? RADIO_EOF :
                    Receive(client, generation, framing, length);
            }
        }
    }
    if (!accepted && Room(generation) >= 0)
        ESP_LOGW("radio_stream", "Audio HTTP setup failed: status=%d headers=%u type=%u rejected=%u",
            esp_http_client_get_status_code(client), headers.finished, headers.typeSeen, headers.rejected);
    esp_http_client_cleanup(client);
    return result;
}

/* Сетевой клиент открывает и закрывает только эта задача. */
static void RadioTask(void *context)
{
    (void)context;
    uint32_t previous = 0;
    for (;;) {
        char url[RADIO_URL_BYTES];
        portENTER_CRITICAL(&guard);
        uint32_t generation = shared.generation;
        const char *ca_pem = shared.ca_pem;
        unsigned setup_timeout_ms = shared.setup_timeout_ms;
        bool start = generation != previous && shared.state == RADIO_OPEN;
        if (start)
            memcpy(url, shared.url, sizeof(url));
        portEXIT_CRITICAL(&guard);
        previous = generation;
        if (!start) {
            ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
            continue;
        }
        Network_RadioActive(true);
        RadioState_t result = Run(url, ca_pem, generation, setup_timeout_ms);
        Network_RadioActive(false);
        portENTER_CRITICAL(&guard);
        if (shared.generation == generation)
            shared.state = result;
        portEXIT_CRITICAL(&guard);
    }
}

/* Первый запрос создает кольцо в PSRAM и единственного владельца HTTP. */
bool RadioStream_Start(const char *url, const char *ca_pem, unsigned setup_timeout_ms)
{
    if (!setup_timeout_ms || !RadioStream_ValidUrl(url))
        return false;
    if (!worker) {
        ring = heap_caps_malloc(RING_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!ring)
            return false;
        // Стек не занимает внутренний непрерывный блок, нужный аппаратному AES TLS.
        if (xTaskCreateWithCaps(RadioTask, "radio", 6144, NULL, 4, &worker,
                MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
            heap_caps_free(ring);
            ring = NULL;
            return false;
        }
    }

    portENTER_CRITICAL(&guard);
    ++shared.generation;
    shared.readPos = 0;
    shared.used = 0;
    shared.state = RADIO_OPEN;
    memcpy(shared.url, url, strlen(url) + 1);
    shared.ca_pem = ca_pem;
    shared.setup_timeout_ms = setup_timeout_ms;
    portEXIT_CRITICAL(&guard);
    xTaskNotifyGive(worker);
    return true;
}
