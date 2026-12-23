#pragma once

#include <stdbool.h>

/* Подключает неблокирующее копирование штатного журнала до запуска подсистем. */
bool DiagnosticLog_Init(void);

/* Техническая пара предоставляет отдельное авторизованное подключение. */
bool DiagnosticLog_Configure(const char *base, const char *device, const char *token, const char *ca);

/* Владелец карты обслуживает журнал малыми порциями между звуковыми операциями. */
void DiagnosticLog_Poll(bool card, bool idle);
