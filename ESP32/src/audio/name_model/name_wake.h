#pragma once

#include <stdbool.h>
#include <stdint.h>

enum { NAME_WAKE_TEXT_BYTES = 25 };

bool NameWake_Default(const char *name);
/* Зарезервированная текстовая реплика сопоставляется только с полным обращением. */
bool NameWake_MatchesText(const char *name, const char *transcript);
bool NameWake_Set(const char *name);
void NameWake_Reset(void);
/* Отрицательное число оставляет оценку активности модели имени. */
bool NameWake_Feed(const int16_t *samples, unsigned count, bool music, int near_blocks);
