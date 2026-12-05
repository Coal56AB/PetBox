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

/* Захват следует только после нескольких согласованных интервалов. */
static bool LearnPeriod(MusicBeat_t *beat, int64_t interval)
{
    if (interval < MUSIC_BEAT_MIN_PERIOD_MS || interval > MUSIC_BEAT_MAX_PERIOD_MS) {
        beat->intervals = 0;
        beat->candidate_ms = 0;
        return false;
    }
    int tolerance = (int)beat->candidate_ms / 10 + 15;
    if (abs((int)interval - (int)beat->candidate_ms) > tolerance) {
        beat->candidate_ms = (unsigned)interval;
        beat->intervals = 1;
    } else {
        beat->candidate_ms = (beat->candidate_ms * 3 + (unsigned)interval + 2) / 4;
        if (beat->intervals < MUSIC_BEAT_LOCK_INTERVALS)
            ++beat->intervals;
    }
    return beat->intervals == MUSIC_BEAT_LOCK_INTERVALS;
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
    beat->next_ms += error / 2;
    beat->confirmed_ms = now_ms;
}

bool MusicBeat_Update(MusicBeat_t *beat, const int16_t *pcm, unsigned count, int64_t now_ms)
{
    bool attack = DetectOnset(beat, pcm, count) &&
        (!beat->onset_ms || now_ms - beat->onset_ms >= MUSIC_BEAT_REFRACTORY_MS);
    if (attack) {
        int64_t interval = beat->onset_ms ? now_ms - beat->onset_ms : 0;
        beat->onset_ms = now_ms;
        bool learned = LearnPeriod(beat, interval);
        /* Повторяющийся новый интервал заменяет прежнюю долю. */
        if (learned && abs((int)beat->candidate_ms - (int)beat->period_ms) > (int)beat->period_ms / 7) {
            beat->period_ms = beat->candidate_ms;
            beat->confirmed_ms = now_ms;
            beat->last_ms = now_ms;
            beat->next_ms = now_ms + beat->period_ms;
            return true;
        }
    }

    if (beat->period_ms) {
        if (attack)
            TrackPhase(beat, now_ms);
        /* Короткий пропуск оставляет сетку, длинный сбрасывает захват. */
        if (now_ms - beat->confirmed_ms > (int64_t)beat->period_ms * 5 / 2) {
            beat->period_ms = 0;
            beat->candidate_ms = 0;
            beat->intervals = 0;
            beat->last_ms = 0;
        } else {
            if (now_ms < beat->next_ms)
                return false;
            beat->last_ms = beat->next_ms;
            beat->next_ms += beat->period_ms;
            return true;
        }
    }

    if (!attack)
        return false;
    beat->last_ms = now_ms;
    return true;
}
