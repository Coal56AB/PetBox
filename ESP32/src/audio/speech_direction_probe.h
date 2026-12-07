#pragma once

#ifdef PETBOX_AUDIO_DIAG
#include <stdbool.h>
#include <stdint.h>

enum { SPEECH_DIRECTION_PROBE_SAMPLES = 160 }; // Отсчётов PCM16 на канал, 10 мс

typedef struct SpeechDirectionProbe SpeechDirectionProbe_t;

/* Одним экземпляром владеет задача DSP. */
SpeechDirectionProbe_t *SpeechDirectionProbe_Create(void);
void SpeechDirectionProbe_Destroy(SpeechDirectionProbe_t *probe);

/* Очищает наблюдения. mic_delay задаёт внесённую задержку микрофонов в отсчётах. */
void SpeechDirectionProbe_Reset(SpeechDirectionProbe_t *probe, unsigned mic_delay);

/* Возвращает вспомогательный признак внешней речи на текущем блоке. */
bool SpeechDirectionProbe_Feed(SpeechDirectionProbe_t *probe,
    const int16_t mic_first[SPEECH_DIRECTION_PROBE_SAMPLES],
    const int16_t mic_second[SPEECH_DIRECTION_PROBE_SAMPLES],
    const int16_t reference[SPEECH_DIRECTION_PROBE_SAMPLES]);
#endif
