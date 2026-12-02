#pragma once

#include "lvgl.h"
#include "settings_backup_io.h"

/* Открывает экран сохранения и подтверждения восстановления. */
void SettingsBackupScreen_Build(lv_obj_t *root, bool (*input_allowed)(void),
    void (*save)(void), void (*load)(void), void (*apply)(void), void (*prepare_reset)(void), void (*cancel)(void));
/* Показывает текущий результат запроса к карте или памяти. */
void SettingsBackupScreen_Show(SettingsBackupStatus_t status, bool card);
