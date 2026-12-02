#include "ota_https.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include "esp_crt_bundle.h"
#include "esp_http_client.h"
#include "esp_timer.h"
#include "esp_tls_errors.h"
#include "network.h"
#include "network_clock.h"

enum { IO_TIMEOUT_MS = 2000, DOWNLOAD_TIMEOUT_MS = 120000, READ_BYTES = 1024,
    URL_BYTES = 4096, REQUEST_MARGIN_BYTES = 64, REDIRECT_LIMIT = 5 };

typedef struct {
    const char *url;       // Адрес текущего запроса
    char *location;        // Адрес следующего запроса, владелец освобождает память
    bool location_seen;    // Получен заголовок Location
    bool location_invalid; // Повторный или недопустимый Location
    bool length_seen;      // Получен заголовок Content-Length
    bool length_repeated;  // Повторный заголовок Content-Length
    bool transfer_encoded; // Получен заголовок Transfer-Encoding
    bool content_encoded;  // Тело преобразовано посредством Content-Encoding
} OtaHttpsHeaders_t;

/* Адрес задает HTTPS, исключает учетные данные и не содержит фрагмент. */
static bool ValidUrl(const char *url)
{
    static const char scheme[] = "https://";
    if (!url || strncmp(url, scheme, sizeof(scheme) - 1) ||
        strnlen(url, URL_BYTES) == URL_BYTES)
        return false;
    for (const unsigned char *ch = (const unsigned char *)url; *ch; ++ch) {
        if (*ch <= ' ' || *ch >= 127 || *ch == '\\' || *ch == '#')
            return false;
    }
    const char *authority = url + sizeof(scheme) - 1;
    size_t length = strcspn(authority, "/?");
    return length && !memchr(authority, '@', length);
}

/* Путь от корня сохраняет только схему и узел текущего адреса. */
static char *RedirectUrl(const char *url, const char *location)
{
    if (location[0] != '/')
        return ValidUrl(location) ? strdup(location) : NULL;
    if (location[1] == '/')
        return NULL;
    const size_t scheme_length = sizeof("https://") - 1;
    size_t origin_length = scheme_length + strcspn(url + scheme_length, "/?");
    size_t path_length = strnlen(location, URL_BYTES);
    if (origin_length + path_length >= URL_BYTES)
        return NULL;
    char *redirect = malloc(origin_length + path_length + 1);
    if (!redirect)
        return NULL;
    memcpy(redirect, url, origin_length);
    memcpy(redirect + origin_length, location, path_length + 1);
    if (ValidUrl(redirect))
        return redirect;
    free(redirect);
    return NULL;
}

/* Заголовки задают направление и границы приема исходных байтов образа. */
static esp_err_t OnHttp(esp_http_client_event_t *event)
{
    if (event->event_id != HTTP_EVENT_ON_HEADER || !event->header_key || !event->header_value)
        return ESP_OK;
    OtaHttpsHeaders_t *headers = event->user_data;
    if (!strcasecmp(event->header_key, "Location")) {
        if (!headers->location_seen)
            headers->location = RedirectUrl(headers->url, event->header_value);
        headers->location_invalid = headers->location_seen || !headers->location;
        headers->location_seen = true;
    } else if (!strcasecmp(event->header_key, "Transfer-Encoding")) {
        headers->transfer_encoded = true;
    } else if (!strcasecmp(event->header_key, "Content-Encoding")) {
        headers->content_encoded |= strcasecmp(event->header_value, "identity") != 0;
    } else if (!strcasecmp(event->header_key, "Content-Length")) {
        headers->length_repeated = headers->length_seen;
        headers->length_seen = true;
    }
    return ESP_OK;
}

/* Монотонный срок охватывает все перенаправления и чтение тела. */
static NetworkHttpsResult_t CheckWindow(int64_t deadline, int *timeout)
{
    NetworkStatus_t state;
    Network_Status(&state);
    if (state.phase != NETWORK_ONLINE)
        return NETWORK_HTTPS_OFFLINE;
    int64_t left = deadline - esp_timer_get_time() / 1000;
    if (left <= 0)
        return NETWORK_HTTPS_TIMEOUT;
    if (timeout)
        *timeout = left < IO_TIMEOUT_MS ? (int)left : IO_TIMEOUT_MS;
    return NETWORK_HTTPS_OK;
}

/* Ожидание ввода ограничено оставшимся сроком и тайм-аутом сокета. */
static NetworkHttpsResult_t PrepareIo(esp_http_client_handle_t client, int64_t deadline)
{
    int timeout;
    NetworkHttpsResult_t result = CheckWindow(deadline, &timeout);
    if (result == NETWORK_HTTPS_OK && esp_http_client_set_timeout_ms(client, timeout) != ESP_OK)
        return NETWORK_HTTPS_TRANSPORT_ERROR;
    return result;
}

/* Приемник получает только байты внутри объявленной длины ответа. */
static NetworkHttpsResult_t Receive(esp_http_client_handle_t client, int64_t deadline,
    const OtaHttpsSink_t *sink, size_t length)
{
    char data[READ_BYTES];
    if (!sink->begin(sink->context, length))
        return NETWORK_HTTPS_CANCELED;
    while (length) {
        NetworkHttpsResult_t result = PrepareIo(client, deadline);
        if (result != NETWORK_HTTPS_OK)
            return result;
        int wanted = length > sizeof(data) ? (int)sizeof(data) : (int)length;
        int received = esp_http_client_read(client, data, wanted);
        result = CheckWindow(deadline, NULL);
        if (result != NETWORK_HTTPS_OK)
            return result;
        if (received == -ESP_ERR_HTTP_EAGAIN)
            return NETWORK_HTTPS_TIMEOUT;
        if (received <= 0 || received > wanted)
            return NETWORK_HTTPS_TRANSPORT_ERROR;
        if (!sink->write(sink->context, data, (size_t)received))
            return NETWORK_HTTPS_CANCELED;
        length -= (size_t)received;
    }
    if (!esp_http_client_is_complete_data_received(client))
        return NETWORK_HTTPS_TRANSPORT_ERROR;
    return CheckWindow(deadline, NULL);
}

/* Ответ перенаправления закрывается без передачи тела приемнику. */
static NetworkHttpsResult_t Exchange(esp_http_client_handle_t client, int64_t deadline,
    OtaHttpsHeaders_t *headers, bool redirect_allowed, const OtaHttpsSink_t *sink)
{
    NetworkHttpsResult_t result = PrepareIo(client, deadline);
    if (result != NETWORK_HTTPS_OK)
        return result;
    esp_err_t opened = esp_http_client_open(client, 0);
    result = PrepareIo(client, deadline);
    if (result != NETWORK_HTTPS_OK)
        return result;
    if (opened != ESP_OK) {
        esp_err_t cause = esp_http_client_get_and_clear_last_tls_error(client, NULL, NULL);
        return opened == ESP_ERR_TIMEOUT || cause == ESP_ERR_ESP_TLS_CONNECTION_TIMEOUT ?
            NETWORK_HTTPS_TIMEOUT : NETWORK_HTTPS_TRANSPORT_ERROR;
    }

    int64_t length = esp_http_client_fetch_headers(client);
    result = CheckWindow(deadline, NULL);
    if (result != NETWORK_HTTPS_OK)
        return result;
    if (length == -ESP_ERR_HTTP_EAGAIN)
        return NETWORK_HTTPS_TIMEOUT;
    if (length < 0)
        return NETWORK_HTTPS_TRANSPORT_ERROR;

    int status = esp_http_client_get_status_code(client);
    switch (status) {
    case 301:
    case 302:
    case 303:
    case 307:
    case 308:
        return redirect_allowed && headers->location && !headers->location_invalid ?
            NETWORK_HTTPS_OK : NETWORK_HTTPS_HTTP_ERROR;
    case 200:
        free(headers->location);
        headers->location = NULL;
        if (!length || !headers->length_seen || headers->length_repeated ||
            headers->transfer_encoded || headers->content_encoded ||
            esp_http_client_is_chunked_response(client))
            return NETWORK_HTTPS_HTTP_ERROR;
        if ((uint64_t)length > SIZE_MAX)
            return NETWORK_HTTPS_BODY_TOO_LARGE;
        return Receive(client, deadline, sink, (size_t)length);
    default:
        return NETWORK_HTTPS_HTTP_ERROR;
    }
}

/* Новый TLS-клиент проверяет имя и сертификат каждого узла цепочки. */
NetworkHttpsResult_t OtaHttps_Download(const char *url, const OtaHttpsSink_t *sink)
{
    if (!ValidUrl(url) || !sink || !sink->begin || !sink->write)
        return NETWORK_HTTPS_INVALID_ARGUMENT;
    int64_t deadline = esp_timer_get_time() / 1000 + DOWNLOAD_TIMEOUT_MS;
    NetworkHttpsResult_t result = CheckWindow(deadline, NULL);
    if (result != NETWORK_HTTPS_OK)
        return result;
    time_t utc;
    uint32_t serial;
    if (!NetworkClock_Now(&utc, &serial))
        return NETWORK_HTTPS_CLOCK_UNAVAILABLE;

    char *redirect_url = NULL;
    for (int hop = 0; hop <= REDIRECT_LIMIT; ++hop) {
        OtaHttpsHeaders_t headers = { .url = redirect_url ? redirect_url : url };
        /* Подписанный адрес файла GitHub занимает всю строку GET вместе с параметрами. */
        size_t request_bytes = strlen(headers.url) + REQUEST_MARGIN_BYTES;
        esp_http_client_config_t config = {
            .url = headers.url,
            .method = HTTP_METHOD_GET,
            .transport_type = HTTP_TRANSPORT_OVER_SSL,
            .crt_bundle_attach = esp_crt_bundle_attach,
            .skip_cert_common_name_check = false,
            .timeout_ms = IO_TIMEOUT_MS,
            .disable_auto_redirect = true,
            .max_authorization_retries = -1,
            .buffer_size = READ_BYTES,
            .buffer_size_tx = request_bytes > READ_BYTES ? (int)request_bytes : READ_BYTES,
            .event_handler = OnHttp,
            .user_data = &headers
        };
        esp_http_client_handle_t client = esp_http_client_init(&config);
        result = NETWORK_HTTPS_TRANSPORT_ERROR;
        if (client) {
            result = Exchange(client, deadline, &headers, hop < REDIRECT_LIMIT, sink);
            esp_http_client_cleanup(client);
        }
        free(redirect_url);
        redirect_url = headers.location;
        if (result != NETWORK_HTTPS_OK || !redirect_url)
            break;
    }
    free(redirect_url);
    return result;
}
