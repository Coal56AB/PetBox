#pragma once

#ifdef PETBOX_AUDIO_DIAG
#include <stdbool.h>
#include <stdint.h>

enum {
    SPEECH_ECHO_SPECTRUM_SAMPLES = 512, // Размер блока PCM16, отсчётов
    SPEECH_ECHO_SPECTRUM_LATENCY = 256, // Задержка выхода, отсчётов
};

typedef struct SpeechEchoSpectrum SpeechEchoSpectrum_t;

/* Одним экземпляром владеет задача DSP. */
SpeechEchoSpectrum_t *SpeechEchoSpectrum_Create(void);
void SpeechEchoSpectrum_Destroy(SpeechEchoSpectrum_t *filter);

/* Сбрасывает историю сигнала и оценку акустического тракта. */
void SpeechEchoSpectrum_Reset(SpeechEchoSpectrum_t *filter);

/* Принимает моно PCM16 и синхронную опору. Первый выход после сброса
 * начинается с 256 нулевых отсчётов. При ошибке обнуляет весь выход. */
bool SpeechEchoSpectrum_Process(SpeechEchoSpectrum_t *filter,
    const int16_t mic[SPEECH_ECHO_SPECTRUM_SAMPLES],
    const int16_t reference[SPEECH_ECHO_SPECTRUM_SAMPLES],
    int16_t clean[SPEECH_ECHO_SPECTRUM_SAMPLES]);
#endif
