#include "music_beat.h"

bool MusicBeat_Update(MusicBeat_t *beat, const int16_t *pcm, unsigned count, int64_t now_ms)
{
    unsigned sum = 0; // Сумма амплитуд отфильтрованных отсчетов, единицы PCM
    for (unsigned index = 0; index < count; ++index) {
        int32_t sample = (int32_t)pcm[index] * 256;
        beat->bass += (sample - beat->bass) / MUSIC_BEAT_FAST_DIVISOR;
        beat->dc += (beat->bass - beat->dc) / MUSIC_BEAT_SLOW_DIVISOR;
        int32_t band = (beat->bass - beat->dc) / 256;
        sum += band < 0 ? -band : band;
    }

    int32_t level = count ? (int32_t)(sum / count) * 256 : 0;
    /* Начало удара выше и среднего баса, и огибающей последних блоков. */
    bool rising = level > beat->average + beat->average / 2 + MUSIC_BEAT_MIN_RISE * 256 &&
        level > beat->recent + beat->recent / 4 + MUSIC_BEAT_MIN_RISE * 256;
    beat->recent += (level - beat->recent) / MUSIC_BEAT_ATTACK_BLOCKS;
    beat->average += (level - beat->average) / MUSIC_BEAT_BASELINE_BLOCKS;
    if (!rising || (beat->last_ms && now_ms - beat->last_ms < MUSIC_BEAT_REFRACTORY_MS))
        return false;
    beat->last_ms = now_ms;
    return true;
}
