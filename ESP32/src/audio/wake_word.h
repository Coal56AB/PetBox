#ifndef PETBOX_WAKE_WORD_H
#define PETBOX_WAKE_WORD_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Аудиозадача одна передаёт PCM16, моно, 16000 Гц и читает готовое срабатывание. */
bool WakeWord_Init(void);
void WakeWord_Reset(void);
/* Имя принимает задача настроек, выбор тракта принадлежит аудиозадаче. */
void WakeWord_SetName(const char *name);
void WakeWord_SelectPersonal(bool enabled, bool music);
/* Ноль возвращает порог модели. Иное значение задано в сотых долях. */
void WakeWord_SetThreshold(unsigned percent);
bool WakeWord_Feed(const int16_t *samples, size_t count);
/* Внешнюю речь на аналоговой опоре отмечает владелец AEC блоками по 10 мс. */
bool WakeWord_FeedAnalog(const int16_t *samples, size_t count, bool near_voice, bool retry_candidate, bool ducked);
#ifdef PETBOX_AUDIO_DIAG
void WakeWord_DiagCounters(unsigned *resets, unsigned *overflows);
#endif

#endif
