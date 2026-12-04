#pragma once

#include "settings.h"

enum { SETTINGS_BACKUP_LEGACY_BYTES = 110, SETTINGS_BACKUP_V2_BYTES = 112,
    SETTINGS_BACKUP_V3_BYTES = SETTINGS_BACKUP_V2_BYTES + SETTINGS_EXTRA_COLOR_BYTES,
    SETTINGS_BACKUP_BYTES = SETTINGS_BACKUP_V3_BYTES + 2 * ALARM_COUNT * 4 };

/* Записывает переносимую копию настроек. Ошибка оставляет буфер без изменений. */
bool SettingsBackup_Encode(const Settings_t *settings, uint8_t bytes[SETTINGS_BACKUP_BYTES]);
/* Принимает ровно один снимок. Ошибка оставляет прежние настройки. */
bool SettingsBackup_Decode(Settings_t *settings, const uint8_t *bytes, size_t size);
