#pragma once

#include <stdbool.h>
#include <stddef.h>

/* Сетевой владелец готовит и подтверждает последовательные части дампа. */
bool DiagnosticCrash_Init(void);
size_t DiagnosticCrash_Packet(char *out, size_t capacity);
bool DiagnosticCrash_Acknowledge(void);

/* Владелец Flash очищает заголовок только после полного подтверждения. */
void DiagnosticCrash_Clear(void);
