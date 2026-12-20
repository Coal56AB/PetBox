#pragma once

#include <stdbool.h>
#include <stdint.h>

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
    unsigned progress;          // Доля записанного образа, проценты 0-100
} OtaUpdateSnapshot_t;

typedef enum {
    OTA_REMOTE_NONE, OTA_REMOTE_DOWNLOADING, OTA_REMOTE_RESTARTING,
    OTA_REMOTE_INSTALLED, OTA_REMOTE_FAILED, OTA_REMOTE_ROLLBACK
} OtaRemoteStatus_t;

typedef struct {
    uint32_t id;                // Номер задания сервера, 0 без задания
    OtaRemoteStatus_t status;   // Фаза задания, включая итог после перезапуска
    OtaUpdateFailure_t failure; // Причина отказа
    unsigned progress;         // Доля записанного образа, проценты 0-100
} OtaRemoteSnapshot_t;

/* До старта рабочих задач читает сохраненное состояние удаленного обновления. */
void OtaUpdate_Init(void);
/* Владелец платы завершает отчет о подтвержденном запуске со стека во внутренней памяти. */
void OtaUpdate_Poll(void);
/* Графическая задача публикует возможность автоматического обновления. */
void OtaUpdate_SetAutoReady(bool ready);
bool OtaUpdate_AutoAvailable(void);
bool OtaUpdate_StartRemote(uint32_t id, const char *url);
OtaRemoteSnapshot_t OtaUpdate_RemoteSnapshot(void);
/* Фаза записи или запланированного перезапуска блокирует новые действия. */
bool OtaUpdate_Busy(void);

/* Канал доступен, когда в сборке указан адрес подписанного образа. */
bool OtaUpdate_Available(OtaChannel_t channel);
/* Один фоновый владелец скачивает и устанавливает образ. */
bool OtaUpdate_Start(OtaChannel_t channel);
/* В состоянии покоя снимок также отражает сохраненный факт отката. */
OtaUpdateSnapshot_t OtaUpdate_Snapshot(void);
