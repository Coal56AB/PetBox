#pragma once

#include "settings.h"

typedef enum {
    BACKUP_IDLE, BACKUP_SAVING, BACKUP_READING, BACKUP_SAVED, BACKUP_FOUND, BACKUP_APPLYING,
    BACKUP_BUSY, BACKUP_NO_CARD, BACKUP_MISSING, BACKUP_INVALID, BACKUP_ERROR, BACKUP_BROWSER_FOUND, BACKUP_RESET_READY
} SettingsBackupStatus_t;

typedef enum {
    BACKUP_IO_SAVED, BACKUP_IO_LOADED, BACKUP_IO_BUSY, BACKUP_IO_NO_CARD,
    BACKUP_IO_MISSING, BACKUP_IO_INVALID, BACKUP_IO_ERROR
} BackupIoStatus_t;

typedef struct {
    BackupIoStatus_t status; // Итог запроса владельцу карты
    Settings_t settings;     // Снимок для успешной загрузки
} BackupIoResult_t;

/* Выделяет одно место запроса и ответа для владельца карты. */
void BackupIo_Init(void);
/* Передает копию настроек на запись либо запрашивает чтение. */
bool BackupIo_Request(bool load, const Settings_t *settings);
/* Получает завершенный снимок без ожидания карты. */
bool BackupIo_Result(BackupIoResult_t *result);
/* Забирает операцию в аудиозадаче, возвращает признак файлового доступа. */
bool BackupIo_Poll(bool card, bool idle);
