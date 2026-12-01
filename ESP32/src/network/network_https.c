#include "network_https.h"

#include <string.h>
#include "esp_crt_bundle.h"
#include "esp_http_client.h"
#include "esp_timer.h"
#include "esp_tls_errors.h"
#include "network.h"
#include "network_clock.h"

enum { IO_TIMEOUT_MS = 2000, REQUEST_TIMEOUT_MS = 10000, READ_BYTES = 512 };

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

/* Общий срок отсчитывается монотонно, отключение сети прерывает обмен между вызовами SDK */
static NetworkHttpsResult_t CheckWindow(int64_t deadline, int *timeout)
{
    if (!Online())
        return NETWORK_HTTPS_OFFLINE;
    int64_t left = deadline - Now();
    if (left <= 0)
        return NETWORK_HTTPS_TIMEOUT;
    if (timeout)
        *timeout = left < IO_TIMEOUT_MS ? (int)left : IO_TIMEOUT_MS;
    return NETWORK_HTTPS_OK;
}

static NetworkHttpsResult_t PrepareIo(esp_http_client_handle_t client, int64_t deadline)
{
    int timeout;
    NetworkHttpsResult_t result = CheckWindow(deadline, &timeout);
    if (result == NETWORK_HTTPS_OK && esp_http_client_set_timeout_ms(client, timeout) != ESP_OK)
        return NETWORK_HTTPS_TRANSPORT_ERROR;
    return result;
}

/* После заполнения буфера отдельный байт отличает точный размер от превышения */
static NetworkHttpsResult_t ReadBody(esp_http_client_handle_t client, char *body,
    size_t capacity, size_t *received, int64_t deadline)
{
    for (;;) {
        NetworkHttpsResult_t result = PrepareIo(client, deadline);
        if (result != NETWORK_HTTPS_OK)
            return result;
        size_t remaining = capacity - 1 - *received;
        char extra;
        int length = remaining > READ_BYTES ? READ_BYTES : remaining ? (int)remaining : 1;
        int read = esp_http_client_read(client, remaining ? body + *received : &extra, length);
        result = CheckWindow(deadline, NULL);
        if (result != NETWORK_HTTPS_OK)
            return result;
        if (read == -ESP_ERR_HTTP_EAGAIN)
            return NETWORK_HTTPS_TIMEOUT;
        if (read < 0)
            return NETWORK_HTTPS_TRANSPORT_ERROR;
        if (!read)
            return esp_http_client_is_complete_data_received(client) ?
                NETWORK_HTTPS_OK : NETWORK_HTTPS_TRANSPORT_ERROR;
        if ((size_t)read > remaining)
            return NETWORK_HTTPS_BODY_TOO_LARGE;
        *received += (size_t)read;
    }
}

/* Открытие в потоковом режиме выполняет единственный GET без авторизации и перенаправлений */
static NetworkHttpsResult_t Exchange(esp_http_client_handle_t client, char *body, size_t capacity,
    size_t *received, int *http_status, int64_t deadline)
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
    if (length >= 0)
        *http_status = esp_http_client_get_status_code(client);
    result = CheckWindow(deadline, NULL);
    if (result != NETWORK_HTTPS_OK)
        return result;
    if (length == -ESP_ERR_HTTP_EAGAIN)
        return NETWORK_HTTPS_TIMEOUT;
    if (length < 0)
        return NETWORK_HTTPS_TRANSPORT_ERROR;
    if (*http_status < 200 || *http_status >= 300)
        return NETWORK_HTTPS_HTTP_ERROR;
    if ((uint64_t)length >= capacity)
        return NETWORK_HTTPS_BODY_TOO_LARGE;
    return ReadBody(client, body, capacity, received, deadline);
}

NetworkHttpsResult_t NetworkHttps_Get(const char *url, char *body, size_t capacity,
    size_t *received, int *http_status)
{
    if (received)
        *received = 0;
    if (http_status)
        *http_status = 0;
    if (!body || !capacity)
        return NETWORK_HTTPS_INVALID_ARGUMENT;
    body[0] = '\0';
    if (!received || !http_status || !ValidUrl(url))
        return NETWORK_HTTPS_INVALID_ARGUMENT;
    if (!Online())
        return NETWORK_HTTPS_OFFLINE;
    time_t utc;
    uint32_t serial;
    if (!NetworkClock_Now(&utc, &serial))
        return NETWORK_HTTPS_CLOCK_UNAVAILABLE;

    int64_t deadline = Now() + REQUEST_TIMEOUT_MS;
    esp_http_client_config_t config = {
        .url = url,
        .method = HTTP_METHOD_GET,
        .transport_type = HTTP_TRANSPORT_OVER_SSL,
        .crt_bundle_attach = esp_crt_bundle_attach,
        .skip_cert_common_name_check = false,
        .timeout_ms = IO_TIMEOUT_MS,
        .disable_auto_redirect = true,
        .max_authorization_retries = -1,
        .buffer_size = READ_BYTES
    };
    esp_http_client_handle_t client = esp_http_client_init(&config);
    if (!client)
        return NETWORK_HTTPS_TRANSPORT_ERROR;

    NetworkHttpsResult_t result = Exchange(client, body, capacity, received, http_status, deadline);
    /* Очистка клиента закрывает транспорт и освобождает его при любом результате */
    esp_http_client_cleanup(client);
    if (result == NETWORK_HTTPS_OK)
        result = CheckWindow(deadline, NULL);
    if (result != NETWORK_HTTPS_OK)
        *received = 0;
    body[*received] = '\0';
    return result;
}
