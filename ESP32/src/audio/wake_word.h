#ifndef PETBOX_WAKE_WORD_H
#define PETBOX_WAKE_WORD_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Аудиозадача одна передаёт PCM16, моно, 16000 Гц и читает готовое срабатывание. */
bool WakeWord_Init(void);
void WakeWord_Reset(void);
bool WakeWord_Feed(const int16_t *samples, size_t count);

#endif
