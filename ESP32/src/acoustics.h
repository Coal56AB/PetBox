#pragma once

#include <stdbool.h>
#include <stdint.h>

typedef enum { NO_NOISE, NOISE_CLAP, NOISE_LOUD, NOISE_VOICE } Noise_t;

typedef struct {
    float background;        // Средняя амплитуда фонового PCM16
    unsigned previous_mean;  // Средняя амплитуда предыдущего блока
    unsigned warmup;         // Число блоков начальной оценки фона
    unsigned voice_blocks;   // Длительность активности в блоках по 10 мс
    unsigned impulse_blocks; // Возраст резкого фронта в блоках по 10 мс
    int64_t next_ms;         // Момент разрешения следующей реакции, мс
} AcousticState_t;

/* Оценивает один блок 160 отсчетов PCM16, чувствительность 0-100 */
Noise_t Acoustics_Update(AcousticState_t *state, unsigned mean, unsigned peak, unsigned crossings,
    unsigned sensitivity, bool listen, int64_t now_ms);
