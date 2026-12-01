#pragma once

#include <stddef.h>

typedef enum {
    NETWORK_HTTPS_OK, NETWORK_HTTPS_INVALID_ARGUMENT, NETWORK_HTTPS_OFFLINE,
    NETWORK_HTTPS_CLOCK_UNAVAILABLE, NETWORK_HTTPS_TIMEOUT, NETWORK_HTTPS_BODY_TOO_LARGE,
    NETWORK_HTTPS_HTTP_ERROR, NETWORK_HTTPS_TRANSPORT_ERROR
} NetworkHttpsResult_t;

/* Фоновый владелец читает один ответ HTTPS. Емкость в байтах учитывает завершающий нуль */
NetworkHttpsResult_t NetworkHttps_Get(const char *url, char *body, size_t capacity,
    size_t *received, int *http_status);
