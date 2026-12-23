#pragma once

#include <stdbool.h>
#include <stdint.h>

enum { DIAGNOSTIC_TRACE_BYTES = 41 };

/* Подключает неблокирующее копирование штатного журнала до запуска подсистем. */
bool DiagnosticLog_Init(void);

/* Техническая пара предоставляет отдельное авторизованное подключение. */
bool DiagnosticLog_Configure(const char *base, const char *device, const char *token, const char *ca);

/* Снимок навигации публикуется графической задачей без записи на карту. */
void DiagnosticLog_Ui(unsigned page, unsigned target, unsigned welcome);
/* Каждый HTTPS-обмен получает ID текущей загрузки и порядковый номер. */
bool DiagnosticLog_TraceId(char trace[DIAGNOSTIC_TRACE_BYTES]);

/* Намеренный программный перезапуск оставляет причину в RTC до следующего запуска. */
void DiagnosticLog_Restart(const char *reason);

/* Владелец Flash записывает один критический снимок в свободное звуковое окно. */
void DiagnosticLog_Service(void);

/* Владелец карты обслуживает журнал малыми порциями между звуковыми операциями. */
void DiagnosticLog_Poll(bool card, bool idle);
