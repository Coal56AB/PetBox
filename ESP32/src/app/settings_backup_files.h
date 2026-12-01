#pragma once

#include "settings.h"

typedef enum {
    BACKUP_FILE_OK,
    BACKUP_FILE_MISSING,
    BACKUP_FILE_INVALID,
    BACKUP_FILE_IO
} SettingsBackupFileResult_t;

/* Публикует снимок в каталоге одного владельца, при необходимости создает каталог. */
SettingsBackupFileResult_t SettingsBackupFiles_Write(const char *directory, const Settings_t *settings);
/* Читает текущий или предыдущий снимок. При отказе настройки сохраняются. */
SettingsBackupFileResult_t SettingsBackupFiles_Read(const char *directory, Settings_t *settings);
