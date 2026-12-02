#pragma once

#include <stdbool.h>
#include <stdint.h>

typedef enum { NO_NOISE, NOISE_CLAP, NOISE_LOUD, NOISE_VOICE } Noise_t;

enum { MIC_FIRST_SLOT = 1, MIC_SECOND_SLOT = 3, MIC_FRAME_WORDS = 4 };
/* Проекция направления на линию микрофонов, от -100 у первого до +100 у второго */
typedef int16_t SoundBearing_t;
enum { BEARING_UNKNOWN = -128, BEARING_FIRST = -100, BEARING_CENTER = 0, BEARING_SECOND = 100,
    MIC_SPACING_MM = 43, MIC_RATE_HZ = 16000, MIC_AXIS_DEG = -19 }; // Геометрия V2 по фото, USB снизу
enum { ACOUSTIC_MARK_MS = 500 };

typedef struct {
    float background;        // Фоновый средний модуль разности отсчетов PCM16
    unsigned warmup;         // Число блоков начальной оценки фона
} AcousticDirection_t;

typedef struct {
    SoundBearing_t candidate; // Сглаженная проекция по согласованным блокам, проценты
    unsigned blocks;          // Число согласованных блоков в текущем окне
    int64_t start_ms;         // Первая оценка в текущем окне, мс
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
    bool sleeping;           // Снижен только порог испуга
    int64_t next_ms;         // Момент разрешения следующей реакции, мс
} AcousticState_t;

/* Измеряет звуковой блок по исходным отсчетам микрофона */
AcousticBlock_t Acoustics_Measure(const int16_t *samples, unsigned count);

/* Возвращает порог речи в единицах среднего модуля PCM16 */
float Acoustics_VoiceGate(float background, unsigned sensitivity);
void Acoustics_Sleep(AcousticState_t *state, bool sleeping);

/* Оценивает один блок 160 отсчетов PCM16, чувствительность 0-100 */
Noise_t Acoustics_Update(AcousticState_t *state, AcousticBlock_t block,
    unsigned sensitivity, bool listen, bool near_press, int64_t now_ms);

/* Сравнивает две микрофонные дорожки одного блока RMNM, результат относительно первой и второй дорожек */
SoundBearing_t Acoustics_Bearing(const int16_t *frames, unsigned count);
bool Acoustics_SameBearing(SoundBearing_t first, SoundBearing_t second);
/* Отдельно оценивает прохождение стереопорога и направление звука. */
SoundBearing_t Acoustics_Locate(AcousticDirection_t *direction, const int16_t *frames,
    unsigned count, unsigned sensitivity, bool strong, bool *signal);
/* Короткий хлопок получает направление своего фронта, длительный звук требует трех блоков */
SoundBearing_t Acoustics_Focus(AcousticFocus_t *focus, SoundBearing_t bearing, Noise_t event, int64_t now_ms);
