#pragma once

#include <stdbool.h>
#include <stdint.h>

enum {
    MUSIC_BEAT_FAST_DIVISOR = 32, // Сглаживание полосы баса, отсчеты
    MUSIC_BEAT_SLOW_DIVISOR = 128, // Сглаживание постоянной составляющей, отсчеты
    MUSIC_BEAT_ATTACK_BLOCKS = 4, // Сглаживание недавнего уровня, блоки по 10 мс
    MUSIC_BEAT_BASELINE_BLOCKS = 32, // Сглаживание среднего уровня, блоки по 10 мс
    MUSIC_BEAT_MIN_RISE = 64, // Минимальный прирост уровня, единицы PCM
    MUSIC_BEAT_REFRACTORY_MS = 240 // Наименьший интервал между движениями, мс
};

typedef struct {
    int32_t bass, dc; // Выходы фильтров в единицах PCM Q8
    int32_t recent, average; // Огибающие уровня баса в единицах PCM Q8
    int64_t last_ms; // Момент последнего удара, мс, ноль до первого удара
} MusicBeat_t;

/* Выделяет начало удара в очередном блоке моно PCM 16 кГц. */
bool MusicBeat_Update(MusicBeat_t *beat, const int16_t *pcm, unsigned count, int64_t now_ms);
