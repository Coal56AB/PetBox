#pragma once

#include "network_https.h"

typedef struct {
    bool (*begin)(void *context, size_t content_length);     // Начало приема с известной длиной, байты
    bool (*write)(void *context, const void *data, size_t size); // Участок ответа до возврата вызова, байты
    void *context;                                              // Общий аргумент приемника
} OtaHttpsSink_t;

/* Фоновый владелец принимает образ по HTTPS. Отказ приемника означает CANCELED. */
NetworkHttpsResult_t OtaHttps_Download(const char *url, const OtaHttpsSink_t *sink);
