#pragma once

#include <stdbool.h>
#include <stdint.h>

typedef enum { NO_NOISE, NOISE_CLAP, NOISE_LOUD, NOISE_VOICE } Noise_t;

typedef struct {
    unsigned mean;           // Средний модуль отсчета PCM16
    unsigned peak;           // Пиковый модуль отсчета PCM16
    unsigned edge;           // Средний модуль разности соседних отсчетов PCM16
    unsigned crossings;      // Число смен знака в блоке
} AcousticBlock_t;

typedef struct {
    float background;        // Средняя амплитуда фонового PCM16
    unsigned previous_mean;  // Средняя амплитуда предыдущего блока
    unsigned warmup;         // Число блоков начальной оценки фона
    unsigned voice_blocks;   // Длительность активности в блоках по 10 мс
    unsigned impulse_blocks; // Возраст резкого фронта в блоках по 10 мс
    unsigned bright_blocks;  // Блоки импульса с быстрыми изменениями сигнала
    unsigned loud_blocks;    // Последовательные громкие блоки по 10 мс
    unsigned sensitivity;    // Последняя чувствительность, проценты
    int64_t next_ms;         // Момент разрешения следующей реакции, мс
} AcousticState_t;

/* Измеряет звуковой блок по исходным отсчетам микрофона */
AcousticBlock_t Acoustics_Measure(const int16_t *samples, unsigned count);

/* Оценивает один блок 160 отсчетов PCM16, чувствительность 0-100 */
Noise_t Acoustics_Update(AcousticState_t *state, AcousticBlock_t block,
    unsigned sensitivity, bool listen, int64_t now_ms);
