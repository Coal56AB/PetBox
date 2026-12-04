#ifndef PETBOX_WAKE_WORD_H
#define PETBOX_WAKE_WORD_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Аудиозадача одна передаёт PCM16, моно, 16000 Гц и читает готовое срабатывание. */
#ifdef PETBOX_FACE_GIFT
bool WakeWord_Init(void);
void WakeWord_Reset(void);
bool WakeWord_Feed(const int16_t *samples, size_t count);
#else
static inline bool WakeWord_Init(void)
{
    return false;
}

static inline void WakeWord_Reset(void)
{
}

static inline bool WakeWord_Feed(const int16_t *samples, size_t count)
{
    (void)samples;
    (void)count;
    return false;
}
#endif

#endif
