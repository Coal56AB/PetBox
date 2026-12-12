#pragma once

#include <stdbool.h>
#include <stdint.h>

enum {
    MUSIC_BEAT_BANDS = 3, // Низкие, средние и высокие частоты
    MUSIC_BEAT_LOW_DIVISOR = 32, // Сглаживание низких частот, отсчеты
    MUSIC_BEAT_DC_DIVISOR = 128, // Сглаживание постоянной составляющей, отсчеты
    MUSIC_BEAT_MID_DIVISOR = 4, // Сглаживание средних частот, отсчеты
    MUSIC_BEAT_ATTACK_BLOCKS = 4, // Сглаживание недавнего уровня, блоки по 10 мс
    MUSIC_BEAT_BASELINE_BLOCKS = 32, // Сглаживание среднего уровня, блоки по 10 мс
    MUSIC_BEAT_MIN_RISE = 32, // Минимальный прирост уровня, единицы PCM
    MUSIC_BEAT_REFRACTORY_MS = 110, // Разделение двух соседних атак, мс
    MUSIC_BEAT_MIN_PERIOD_MS = 260, // Нижняя граница периода, мс
    MUSIC_BEAT_MAX_PERIOD_MS = 1000, // Верхняя граница периода, мс
    MUSIC_BEAT_FAST_PERIOD_MS = 400, // Периоды короче этой границы чаще совпадают с подразделениями, мс
    MUSIC_BEAT_FAST_PENALTY = 6, // Штраф за миллисекунду ниже границы при наибольшей ошибке, баллы/мс
    MUSIC_BEAT_HISTORY = 40, // Число последних атак в кольце
    MUSIC_BEAT_GRID_SLOTS = 4, // Позиции сетки перед последней атакой
    MUSIC_BEAT_GRID_MATCHES = 3 // Минимум совпадений в позициях сетки
};

typedef struct {
    int32_t recent; // Быстрая огибающая, PCM Q8
    int32_t average; // Средняя огибающая, PCM Q8
} MusicBeatBand_t;

typedef struct {
    MusicBeatBand_t bands[MUSIC_BEAT_BANDS]; // Огибающие по полосам от низкой к высокой
    int32_t bass; // Выход фильтра низкой полосы, PCM Q8
    int32_t dc; // Выход фильтра постоянной составляющей, PCM Q8
    int32_t mid; // Выход фильтра средней полосы, PCM Q8
    int64_t last_ms; // Момент последнего фазового импульса, мс, ноль до первого
    int64_t onsets[MUSIC_BEAT_HISTORY]; // Моменты атак по позиции кольца, мс
    int64_t confirmed_ms; // Момент последней атаки на доле, мс
    int64_t next_ms; // Момент следующего импульса захваченного темпа, мс
    unsigned period_ms; // Оценка периода при захвате, мс, ноль при свободном ритме
    unsigned onset_head; // Позиция следующей записи в кольце
    unsigned onset_count; // Число заполненных позиций кольца
} MusicBeat_t;

/* Возвращает новый импульс для блока моно PCM 16 кГц. Период меняется и без импульса. */
bool MusicBeat_Update(MusicBeat_t *beat, const int16_t *pcm, unsigned count, int64_t now_ms);
