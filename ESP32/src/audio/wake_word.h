#ifndef PETBOX_WAKE_WORD_H
#define PETBOX_WAKE_WORD_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Аудиозадача одна передаёт PCM16, моно, 16000 Гц и читает готовое срабатывание. */
bool WakeWord_Init(void);
void WakeWord_Reset(void);
/* Ноль возвращает порог модели. Иное значение задано в сотых долях. */
void WakeWord_SetThreshold(unsigned percent);
bool WakeWord_Feed(const int16_t *samples, size_t count);
#ifdef PETBOX_AUDIO_DIAG
void WakeWord_DiagCounters(unsigned *resets, unsigned *overflows);
#endif

#endif
