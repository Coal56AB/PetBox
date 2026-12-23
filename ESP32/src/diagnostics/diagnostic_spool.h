#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Функции вызывает только владелец microSD. */
bool DiagnosticSpool_Init(void);
bool DiagnosticSpool_Append(const void *packet, size_t size);
bool DiagnosticSpool_Peek(void *out, size_t capacity, size_t *size, uint64_t *ticket);
bool DiagnosticSpool_Acknowledge(uint64_t ticket);
bool DiagnosticSpool_Empty(void);
unsigned DiagnosticSpool_TakeDropped(void);
