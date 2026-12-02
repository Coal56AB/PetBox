#pragma once

#include <stdbool.h>

typedef enum {
    OTA_STABLE, OTA_TEST
} OtaChannel_t;

typedef enum {
    OTA_IDLE, OTA_DOWNLOADING, OTA_RESTARTING, OTA_FAILED
} OtaUpdateStatus_t;

/* Канал доступен, когда в сборке указан адрес подписанного образа. */
bool OtaUpdate_Available(OtaChannel_t channel);
/* Один фоновый владелец скачивает и устанавливает образ. */
bool OtaUpdate_Start(OtaChannel_t channel);
OtaUpdateStatus_t OtaUpdate_Status(void);
