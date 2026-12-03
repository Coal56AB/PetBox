#pragma once

#include <stdbool.h>

/* Запуск проверяет предыдущие ранние сбросы и начинает самопроверку OTA. */
void OtaBoot_Begin(void);
/* Дисплей, звук и чтение настроек подтверждают новый раздел. */
void OtaBoot_Check(bool healthy);
/* Явный перезапуск устройства завершает наблюдение за текущим стартом. */
void OtaBoot_PrepareRestart(void);
/* Результат последнего отката доступен после перехода в прежний раздел. */
bool OtaBoot_RolledBack(void);
