#pragma once

#include <stdint.h>
#include "network_https.h"
#include "ota_update.h"

enum { REMOTE_FIRMWARE_URL_BYTES = 272, REMOTE_FIRMWARE_RESPONSE_BYTES = 384, REMOTE_FIRMWARE_PAYLOAD_BYTES = 256 };

typedef struct {
    int64_t next_poll;             // Срок следующего HTTPS обмена, мс с запуска
    int64_t heartbeat_at;          // Срок периодического отчета о версии, мс с запуска
    uint32_t waiting;              // Номер задания, ожидающего простоя либо 0
    OtaRemoteSnapshot_t reported;  // Последнее подтвержденное состояние задания
    char url[REMOTE_FIRMWARE_URL_BYTES]; // Адрес API задания по индексу байта
    char response[REMOTE_FIRMWARE_RESPONSE_BYTES]; // Ответ сервера по индексу байта
    char payload[REMOTE_FIRMWARE_PAYLOAD_BYTES]; // JSON отчета по индексу байта
} RemoteFirmware_t;

/* Сетевой владелец сверяет задание и сообщает ход обновления по существующим учетным данным. */
void RemoteFirmware_Poll(RemoteFirmware_t *firmware, const char *settings_url, const NetworkHttpsAuth_t *auth,
    bool (*settings_priority)(void *context));
