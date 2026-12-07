#pragma once

#include <stdbool.h>

/* Запуск проверяет предыдущие ранние сбросы и начинает самопроверку OTA. */
void OtaBoot_Begin(void);
/* Задача графики публикует готовность экрана, звука и настроек. */
void OtaBoot_ReportHealth(bool healthy);
/* Задача платы подтверждает новый раздел со стека во внутренней памяти. */
void OtaBoot_Poll(void);
/* Явный перезапуск устройства завершает наблюдение за текущим стартом. */
void OtaBoot_PrepareRestart(void);
/* Результат последнего отката доступен после перехода в прежний раздел. */
bool OtaBoot_RolledBack(void);
