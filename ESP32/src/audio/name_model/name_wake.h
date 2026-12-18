#pragma once

#include <stdbool.h>
#include <stdint.h>

enum {
    NAME_WAKE_TEXT_BYTES = 25,
    NAME_WAKE_HISTORY_BLOCKS = 6,     // Блоки PCM перед началом голоса
    NAME_WAKE_ANALOG_NEAR_BLOCKS = 2  // Блоки по 10 мс с внешним голосом в порции PCM
};

bool NameWake_Default(const char *name);
/* Зарезервированная текстовая реплика сопоставляется только с полным обращением. */
bool NameWake_MatchesText(const char *name, const char *transcript);
bool NameWake_Set(const char *name);
void NameWake_Reset(void);
/* Отрицательное число оставляет оценку активности модели имени. */
bool NameWake_Feed(const int16_t *samples, unsigned count, bool music, int near_blocks);
/* Длительность завершённого близкого кандидата вместе с предысторией. */
unsigned NameWake_RetryBlocks(void);
