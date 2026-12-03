#pragma once

#include <stdbool.h>

typedef enum {
    OTA_STABLE, OTA_TEST
} OtaChannel_t;

typedef enum {
    OTA_IDLE, OTA_DOWNLOADING, OTA_RESTARTING, OTA_FAILED
} OtaUpdateStatus_t;

typedef enum {
    OTA_FAILURE_NONE, OTA_FAILURE_OFFLINE, OTA_FAILURE_CLOCK, OTA_FAILURE_TIMEOUT,
    OTA_FAILURE_DOWNLOAD, OTA_FAILURE_VARIANT, OTA_FAILURE_IMAGE, OTA_FAILURE_STORAGE,
    OTA_FAILURE_ROLLBACK
} OtaUpdateFailure_t;

typedef struct {
    OtaUpdateStatus_t status;    // Фаза фонового обновления
    OtaUpdateFailure_t failure;  // Причина отказа в фазе OTA_FAILED
} OtaUpdateSnapshot_t;

/* Канал доступен, когда в сборке указан адрес подписанного образа. */
bool OtaUpdate_Available(OtaChannel_t channel);
/* Один фоновый владелец скачивает и устанавливает образ. */
bool OtaUpdate_Start(OtaChannel_t channel);
/* В состоянии покоя снимок также отражает сохраненный факт отката. */
OtaUpdateSnapshot_t OtaUpdate_Snapshot(void);
