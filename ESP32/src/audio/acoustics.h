#pragma once

#include <stdbool.h>
#include <stdint.h>

typedef enum { NO_NOISE, NOISE_CLAP, NOISE_LOUD, NOISE_VOICE } Noise_t;

enum { MIC_FIRST_SLOT = 1, MIC_SECOND_SLOT = 3, MIC_FRAME_WORDS = 4 };
typedef enum { BEARING_UNKNOWN, BEARING_FIRST, BEARING_CENTER, BEARING_SECOND } SoundBearing_t;

typedef struct {
    SoundBearing_t candidate; // Сторона последних согласованных блоков
    unsigned blocks;          // Число блоков подряд с общей стороной
    int64_t last_ms;          // Последнее подтверждение, мс
    int64_t next_ms;          // Ближайший самостоятельный перевод взгляда, мс
} AcousticFocus_t;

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

/* Сравнивает две микрофонные дорожки одного блока RMNM, результат относительно первой и второй дорожек */
SoundBearing_t Acoustics_Bearing(const int16_t *frames, unsigned count);
/* Короткий хлопок получает направление своего фронта, длительный звук требует трех блоков */
SoundBearing_t Acoustics_Focus(AcousticFocus_t *focus, SoundBearing_t bearing, Noise_t event, int64_t now_ms);
