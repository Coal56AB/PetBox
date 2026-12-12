#include "music_beat.h"

#include <stdlib.h>

/* Независимые огибающие замечают атаку даже без удара баса. */
static bool DetectOnset(MusicBeat_t *beat, const int16_t *pcm, unsigned count)
{
    unsigned sum[MUSIC_BEAT_BANDS] = {0}; // Суммы амплитуд по полосам, единицы PCM
    for (unsigned index = 0; index < count; ++index) {
        int32_t sample = (int32_t)pcm[index] * 256;
        beat->bass += (sample - beat->bass) / MUSIC_BEAT_LOW_DIVISOR;
        beat->dc += (beat->bass - beat->dc) / MUSIC_BEAT_DC_DIVISOR;
        beat->mid += (sample - beat->mid) / MUSIC_BEAT_MID_DIVISOR;
        sum[0] += abs((beat->bass - beat->dc) / 256);
        sum[1] += abs((beat->mid - beat->bass) / 256);
        sum[2] += abs((sample - beat->mid) / 256);
    }

    bool onset = false;
    for (unsigned index = 0; index < MUSIC_BEAT_BANDS; ++index) {
        MusicBeatBand_t *band = &beat->bands[index];
        int32_t level = count ? (int32_t)(sum[index] / count) * 256 : 0;
        onset |= level > band->average + band->average / 2 + MUSIC_BEAT_MIN_RISE * 256 &&
            level > band->recent + band->recent / 4 + MUSIC_BEAT_MIN_RISE * 256;
        band->recent += (level - band->recent) / MUSIC_BEAT_ATTACK_BLOCKS;
        band->average += (level - band->average) / MUSIC_BEAT_BASELINE_BLOCKS;
    }
    return onset;
}

/* Отсчет истории идет от новой атаки к более старым. */
static int64_t OnsetAt(const MusicBeat_t *beat, unsigned age)
{
    return beat->onsets[(beat->onset_head + MUSIC_BEAT_HISTORY - 1 - age) % MUSIC_BEAT_HISTORY];
}

/* Сетка допускает посторонние атаки и пропуск одной доли. */
static unsigned GridScore(const MusicBeat_t *beat, int64_t anchor, unsigned *period)
{
    unsigned step = *period;
    unsigned tolerance = step / 12 + 10;
    unsigned errors[MUSIC_BEAT_GRID_SLOTS + 1]; // Отклонения от сетки по числу долей назад, мс
    unsigned intervals[MUSIC_BEAT_GRID_SLOTS + 1] = {0}; // Интервалы до выбранных атак, мс
    for (unsigned slot = 1; slot <= MUSIC_BEAT_GRID_SLOTS; ++slot)
        errors[slot] = tolerance;
    for (unsigned age = 1; age < beat->onset_count; ++age) {
        int64_t elapsed = anchor - OnsetAt(beat, age);
        if (elapsed < step / 2)
            continue;
        if (elapsed > MUSIC_BEAT_GRID_SLOTS * step + tolerance)
            break;
        unsigned slot = ((unsigned)elapsed + step / 2) / step;
        unsigned error = abs((int)elapsed - (int)(slot * step));
        if (error < errors[slot]) {
            errors[slot] = error;
            intervals[slot] = elapsed;
        }
    }
    unsigned matches = 0, score = 0, span = 0, slots = 0;
    for (unsigned slot = 1; slot <= MUSIC_BEAT_GRID_SLOTS; ++slot) {
        if (!intervals[slot])
            continue;
        ++matches;
        score += 100 - 50 * errors[slot] / tolerance;
        span += intervals[slot];
        slots += slot;
    }
    if (matches < MUSIC_BEAT_GRID_MATCHES)
        return 0;
    /* Дальние совпадения точнее определяют период при блочном времени. */
    *period = (span + slots / 2) / slots;
    return score;
}

/* Быстрая сетка требует более точных совпадений, поскольку ее заполняют и промежуточные удары. */
static unsigned TempoScore(unsigned score, unsigned period)
{
    if (period >= MUSIC_BEAT_FAST_PERIOD_MS)
        return score;
    unsigned penalty = (MUSIC_BEAT_FAST_PERIOD_MS - period) * MUSIC_BEAT_FAST_PENALTY *
        (100 * MUSIC_BEAT_GRID_SLOTS - score) / (100 * MUSIC_BEAT_GRID_SLOTS);
    return score > penalty ? score - penalty : 0;
}

/* Новая опора должна объяснять больше атак, чем уже захваченный темп. */
static unsigned LearnPeriod(const MusicBeat_t *beat, int64_t now_ms)
{
    unsigned best_period = 0, best_score = 0;
    if (beat->period_ms) {
        unsigned previous = beat->period_ms;
        unsigned score = GridScore(beat, beat->confirmed_ms, &previous);
        best_score = TempoScore(score, previous) + 60;
    }
    for (unsigned index = 1; index < beat->onset_count; ++index) {
        int64_t lag = now_ms - OnsetAt(beat, index);
        if (lag < MUSIC_BEAT_MIN_PERIOD_MS)
            continue;
        if (lag > MUSIC_BEAT_MAX_PERIOD_MS)
            break;
        unsigned period = (unsigned)lag;
        unsigned score = GridScore(beat, now_ms, &period);
        score = TempoScore(score, period);
        if (score > best_score && abs((int)period - (int)beat->period_ms) > (int)beat->period_ms / 7) {
            best_score = score;
            best_period = period;
        }
    }
    return best_period;
}

/* Ближайшая атака лишь подправляет фазу: синкопа не сдвигает весь танец. */
static void TrackPhase(MusicBeat_t *beat, int64_t now_ms)
{
    int tolerance = (int)beat->period_ms / 7;
    int64_t error = now_ms - beat->next_ms;
    if (error < -(int64_t)beat->period_ms / 2)
        error += beat->period_ms;
    if (error < -tolerance || error > tolerance)
        return;

    int64_t interval = now_ms - beat->confirmed_ms;
    if (interval >= (int64_t)beat->period_ms - tolerance &&
        interval <= (int64_t)beat->period_ms + tolerance)
        beat->period_ms = (beat->period_ms * 3 + (unsigned)interval + 2) / 4;
    beat->next_ms += error / 3;
    beat->confirmed_ms = now_ms;
}

bool MusicBeat_Update(MusicBeat_t *beat, const int16_t *pcm, unsigned count, int64_t now_ms)
{
    bool attack = DetectOnset(beat, pcm, count) &&
        (!beat->onset_count || now_ms - OnsetAt(beat, 0) >= MUSIC_BEAT_REFRACTORY_MS);
    if (attack) {
        beat->onsets[beat->onset_head] = now_ms;
        beat->onset_head = (beat->onset_head + 1) % MUSIC_BEAT_HISTORY;
        if (beat->onset_count < MUSIC_BEAT_HISTORY)
            ++beat->onset_count;
        if (beat->period_ms)
            TrackPhase(beat, now_ms);
    }

    /* Короткий пропуск оставляет сетку, длинный освобождает ее для нового темпа. */
    if (beat->period_ms && now_ms - beat->confirmed_ms > (int64_t)beat->period_ms * 5 / 2) {
        beat->period_ms = 0;
        beat->last_ms = 0;
    }
    /* Атаки вне доли также могут указывать на новый темп. */
    if (attack && (!beat->period_ms || now_ms != beat->confirmed_ms)) {
        unsigned period = LearnPeriod(beat, now_ms);
        if (period) {
            beat->period_ms = period;
            beat->confirmed_ms = now_ms;
            beat->last_ms = now_ms;
            beat->next_ms = now_ms + beat->period_ms;
            return true;
        }
    }

    if (!beat->period_ms || now_ms < beat->next_ms)
        return false;
    beat->last_ms = beat->next_ms;
    beat->next_ms += beat->period_ms;
    return true;
}
