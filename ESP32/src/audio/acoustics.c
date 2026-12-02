#include "acoustics.h"

#include <math.h>
#include <stdlib.h>

/* Низкочастотный удар дает малые разности даже при большом пике */
AcousticBlock_t Acoustics_Measure(const int16_t *samples, unsigned count)
{
    AcousticBlock_t block = {0};
    for (unsigned index = 0; index < count; ++index) {
        unsigned amplitude = abs(samples[index]);
        block.mean += amplitude;
        if (amplitude > block.peak)
            block.peak = amplitude;
        if (index) {
            block.edge += abs((int)samples[index] - samples[index - 1]);
            if ((samples[index] < 0) != (samples[index - 1] < 0))
                ++block.crossings;
        }
    }
    if (count)
        block.mean /= count;
    if (count > 1)
        block.edge /= count - 1;
    return block;
}

static void ClearCandidates(AcousticState_t *state)
{
    state->impulse_blocks = 0;
    state->bright_blocks = 0;
    state->voice_blocks = 0;
    state->loud_blocks = 0;
}

void Acoustics_Sleep(AcousticState_t *state, bool sleeping)
{
    if (state->sleeping != sleeping) {
        state->sleeping = sleeping;
        state->impulse_blocks = state->bright_blocks = state->loud_blocks = 0;
    }
}

/* Нижний порог речи зависит от фона и настройки чувствительности */
float Acoustics_VoiceGate(float background, unsigned sensitivity)
{
    float quiet = (100 - sensitivity) * 0.01f;
    return background * (2 + 3 * quiet) + 150 + 500 * (quiet * quiet);
}

Noise_t Acoustics_Update(AcousticState_t *state, AcousticBlock_t block, unsigned sensitivity,
    bool listen, bool near_press, int64_t now_ms)
{
    unsigned previous = state->previous_mean;
    state->previous_mean = block.mean;
    if (state->sensitivity != sensitivity) {
        ClearCandidates(state);
        state->sensitivity = sensitivity;
    }
    if (!listen || !sensitivity) {
        ClearCandidates(state);
        return NO_NOISE;
    }
    if (state->warmup < 25) {
        ++state->warmup;
        state->background += ((float)block.mean - state->background) / state->warmup;
        return NO_NOISE;
    }

    /* Нижний предел растет в тихой комнате вместе со снижением чувствительности */
    float quiet = (100 - sensitivity) * 0.01f;
    float margin = quiet * quiet;
    float gate = Acoustics_VoiceGate(state->background, sensitivity);
    state->background += ((float)block.mean - state->background) * (block.mean < gate ? 0.025f : 0.003f);
    if (now_ms < state->next_ms)
        return NO_NOISE;

    /* Вблизи нажатия выше порог испуга, а фон и речь сохраняют свои уставки */
    float impact_gate = (near_press ? 1.8f : 1.0f) * (state->sleeping ? 0.70f : 1.0f);
    bool bright = block.edge > block.mean * (0.25f + 0.35f * quiet);
    if (block.mean > gate * 1.5f * impact_gate && block.mean > (1200 + 5000 * margin) * impact_gate)
        ++state->loud_blocks;
    else
        state->loud_blocks = 0;

    Noise_t event = NO_NOISE;
    if (state->loud_blocks >= 7)
        event = NOISE_LOUD;
    else if (state->impulse_blocks) {
        if (block.mean < gate) {
            if (state->bright_blocks >= (sensitivity <= 20 ? 2u : 1u))
                event = NOISE_CLAP;
            state->impulse_blocks = 0;
        }
        else {
            if (bright && block.mean > (250 + 1200 * margin) * impact_gate)
                ++state->bright_blocks;
            if (++state->impulse_blocks > 6)
                state->impulse_blocks = 0;
        }
    }
    else if (bright && block.mean > gate * impact_gate && block.mean > (180 + 2800 * margin) * impact_gate &&
        block.mean > previous * 2 + 60 && block.peak > gate * 4 * impact_gate &&
        block.peak > (1600 + 13500 * margin) * impact_gate) {
        state->impulse_blocks = 1;
        state->bright_blocks = 1;
        state->voice_blocks = 0;
    }
    else if (block.mean > gate && block.crossings >= 3 && block.crossings < 75) {
        if (++state->voice_blocks >= 12)
            event = NOISE_VOICE;
    }
    else
        state->voice_blocks = 0;

    if (event != NO_NOISE) {
        state->next_ms = now_ms + 1200;
        ClearCandidates(state);
    }
    return event;
}

/* Полосовой фильтр ослабляет медленный фон и шум вблизи частоты Найквиста. */
static float Difference(const int16_t *frames, unsigned index, unsigned slot, bool filter)
{
    const int16_t *sample = frames + index * MIC_FRAME_WORDS + slot;
    if (filter)
        return 0.25f * (sample[MIC_FRAME_WORDS] + sample[0] -
            sample[-MIC_FRAME_WORDS] - sample[-2 * MIC_FRAME_WORDS]);
    return sample[0] - sample[-MIC_FRAME_WORDS];
}

/* Скользящее окно вычисляет разности второго канала один раз для всех задержек. */
static bool Profile(const int16_t *frames, unsigned count, bool filter, float scores[ACOUSTIC_LAGS])
{
    unsigned first = ACOUSTIC_MAX_LAG + (filter ? 2 : 1);
    unsigned end = count - ACOUSTIC_MAX_LAG - (filter ? 1 : 0);
    float aa = 0, bb[ACOUSTIC_LAGS] = {0}, ab[ACOUSTIC_LAGS] = {0};
    float window[ACOUSTIC_LAGS]; // Разности второго канала по задержке + ACOUSTIC_MAX_LAG
    for (unsigned lag = 0; lag < ACOUSTIC_LAGS; ++lag)
        window[lag] = Difference(frames, first - ACOUSTIC_MAX_LAG + lag, MIC_SECOND_SLOT, filter);
    for (unsigned index = first; index < end; ++index) {
        float a = Difference(frames, index, MIC_FIRST_SLOT, filter);
        aa += a * a;
        for (unsigned lag = 0; lag < ACOUSTIC_LAGS; ++lag) {
            float b = window[lag];
            bb[lag] += b * b;
            ab[lag] += a * b;
        }
        if (index + 1 < end) {
            for (unsigned lag = 0; lag + 1 < ACOUSTIC_LAGS; ++lag)
                window[lag] = window[lag + 1];
            window[ACOUSTIC_LAGS - 1] = Difference(frames, index + ACOUSTIC_MAX_LAG + 1, MIC_SECOND_SLOT, filter);
        }
    }
    if (aa < count * 100.0f || bb[ACOUSTIC_MAX_LAG] < count * 100.0f)
        return false;
    for (unsigned lag = 0; lag < ACOUSTIC_LAGS; ++lag)
        scores[lag] = bb[lag] > 0 ? ab[lag] / sqrtf(aa * bb[lag]) : 0;
    return true;
}

/* Выбирает единственный физически допустимый пик, включая дробный сдвиг. */
static SoundBearing_t Peak(const float scores[ACOUSTIC_LAGS], float threshold, float separation)
{
    int best_lag = 0;
    for (int lag = -ACOUSTIC_MAX_LAG; lag <= ACOUSTIC_MAX_LAG; ++lag) {
        if (scores[lag + ACOUSTIC_MAX_LAG] > scores[best_lag + ACOUSTIC_MAX_LAG])
            best_lag = lag;
    }
    int peak = best_lag + ACOUSTIC_MAX_LAG;
    if (abs(best_lag) == ACOUSTIC_MAX_LAG || scores[peak] < threshold)
        return BEARING_UNKNOWN;

    /* Сопоставимый дальний пик у периодического звука оставляет угол неизвестным */
    for (int lag = -ACOUSTIC_MAX_LAG; lag <= ACOUSTIC_MAX_LAG; ++lag) {
        if (abs(lag - best_lag) > 1 && scores[lag + ACOUSTIC_MAX_LAG] >= scores[peak] - separation)
            return BEARING_UNKNOWN;
    }

    float curvature = 2 * scores[peak] - scores[peak - 1] - scores[peak + 1];
    if (curvature < 0.035f)
        return BEARING_UNKNOWN;
    float lag = best_lag + 0.5f * (scores[peak + 1] - scores[peak - 1]) / curvature;
    float projection = -lag * (343000.0f / (MIC_SPACING_MM * MIC_RATE_HZ));
    if (fabsf(projection) > 1.15f)
        return BEARING_UNKNOWN;

    return (SoundBearing_t)lroundf(100 * fmaxf(-1, fminf(1, projection)));
}

SoundBearing_t Acoustics_Bearing(const int16_t *frames, unsigned count)
{
    float scores[ACOUSTIC_LAGS]; // Профиль по задержке + ACOUSTIC_MAX_LAG
    return count >= 24 && Profile(frames, count, false, scores) ? Peak(scores, 0.55f, 0.06f) : BEARING_UNKNOWN;
}

void Acoustics_DirectionReset(AcousticDirection_t *direction)
{
    direction->correlation = (AcousticCorrelation_t){0};
}

/* Пропущенный блок вытесняет прежнюю оценку наравне со следующей записью. */
static SoundBearing_t Accumulate(AcousticCorrelation_t *history, const float scores[ACOUSTIC_LAGS], bool valid)
{
    unsigned slot = history->next;
    history->count -= history->valid[slot];
    history->valid[slot] = valid;
    history->count += valid;
    history->next = (slot + 1) % ACOUSTIC_WINDOW;
    for (unsigned lag = 0; lag < ACOUSTIC_LAGS; ++lag) {
        float score = valid ? scores[lag] : 0;
        history->sum[lag] += score - history->blocks[slot][lag];
        history->blocks[slot][lag] = score;
    }
    if (history->count < 6)
        return BEARING_UNKNOWN;

    float mean[ACOUSTIC_LAGS]; // Средний профиль по задержке + ACOUSTIC_MAX_LAG
    float weight = 1.0f / history->count;
    for (unsigned lag = 0; lag < ACOUSTIC_LAGS; ++lag)
        mean[lag] = history->sum[lag] * weight;
    // У устойчивого направления требуется явное преимущество над дальним пиком.
    return Peak(mean, 0.40f, 0.12f);
}

/* Фон оценивается по разностям в более тихом канале, без влияния постоянного смещения. */
SoundBearing_t Acoustics_Locate(AcousticDirection_t *direction, const int16_t *frames,
    unsigned count, unsigned sensitivity, bool strong, bool *signal, SoundBearing_t *onset)
{
    *signal = false;
    *onset = BEARING_UNKNOWN;
    if (!sensitivity || count < 24) {
        Acoustics_DirectionReset(direction);
        return BEARING_UNKNOWN;
    }

    unsigned first = 0, second = 0;
    for (unsigned index = MIC_FRAME_WORDS; index < count * MIC_FRAME_WORDS; index += MIC_FRAME_WORDS) {
        first += abs((int)frames[index + MIC_FIRST_SLOT] - frames[index - MIC_FRAME_WORDS + MIC_FIRST_SLOT]);
        second += abs((int)frames[index + MIC_SECOND_SLOT] - frames[index - MIC_FRAME_WORDS + MIC_SECOND_SLOT]);
    }
    float level = (float)(first < second ? first : second) / (count - 1);
    if (direction->warmup < 25) {
        ++direction->warmup;
        direction->background += (level - direction->background) / direction->warmup;
        return BEARING_UNKNOWN;
    }

    float gate = direction->background * 1.20f + 7 + (100 - sensitivity) * 0.12f;
    *signal = level > gate;
    AcousticCorrelation_t *history = &direction->correlation;
    bool active = strong || *signal;
    if (active)
        history->quiet = 0;
    else if (history->quiet < ACOUSTIC_WINDOW && ++history->quiet == ACOUSTIC_WINDOW) {
        Acoustics_DirectionReset(direction);
        history->quiet = ACOUSTIC_WINDOW;
    }

    /* Между пиками музыки оценка использует достаточно энергичные блоки того же окна. */
    float scores[ACOUSTIC_LAGS]; // Профиль по задержке + ACOUSTIC_MAX_LAG
    bool follow = history->count && history->quiet < ACOUSTIC_WINDOW &&
        level >= fmaxf(10.0f, direction->background * 0.75f);
    bool valid = (active || follow) && Profile(frames, count, true, scores);
    if (active && valid)
        *onset = Peak(scores, 0.55f, 0.06f);
    if (strong && *onset == BEARING_UNKNOWN)
        *onset = Acoustics_Bearing(frames, count);
    SoundBearing_t bearing = Accumulate(history, scores, valid);
    if (!valid || (*onset != BEARING_UNKNOWN && bearing != BEARING_UNKNOWN && abs(*onset - bearing) > 36))
        bearing = BEARING_UNKNOWN;

    /* Активность без направления поднимает фон медленнее, чем тихий неразличимый фон. */
    if (bearing == BEARING_UNKNOWN && *onset == BEARING_UNKNOWN) {
        float noise = fminf(level, gate * 2);
        direction->background += (noise - direction->background) *
            (noise > direction->background ? (*signal ? 0.003f : 0.015f) : 0.07f);
    }
    return bearing;
}

bool Acoustics_SameBearing(SoundBearing_t first, SoundBearing_t second)
{
    return first != BEARING_UNKNOWN && second != BEARING_UNKNOWN && abs(first - second) <= 24;
}

SoundBearing_t Acoustics_Focus(AcousticFocus_t *focus, SoundBearing_t bearing, Noise_t event, int64_t now_ms)
{
    enum { FOCUS_WINDOW_MS = 140, CLAP_LOOKBACK_MS = 35, LOUD_LOOKBACK_MS = 70 };
    if (focus->blocks && now_ms - focus->start_ms > FOCUS_WINDOW_MS) {
        /* Свежая оценка начинает следующее окно и остается доступна для хлопка. */
        focus->start_ms = focus->last_ms;
        focus->blocks = now_ms - focus->last_ms <= FOCUS_WINDOW_MS ? 1 : 0;
    }
    if (bearing != BEARING_UNKNOWN) {
        if (!focus->blocks || !Acoustics_SameBearing(focus->candidate, bearing)) {
            focus->blocks = 0;
            focus->candidate = bearing;
            focus->start_ms = now_ms;
        }
        else
            focus->candidate = (2 * focus->candidate + bearing) / 3;
        focus->last_ms = now_ms;
        if (focus->blocks < 3)
            ++focus->blocks;
    }
    bool recent_impact = (event == NOISE_CLAP && now_ms - focus->last_ms <= CLAP_LOOKBACK_MS) ||
        (event == NOISE_LOUD && focus->blocks >= 2 && now_ms - focus->last_ms <= LOUD_LOOKBACK_MS);
    if (event != NO_NOISE && (bearing != BEARING_UNKNOWN || recent_impact)) {
        focus->next_ms = now_ms + 400;
        return focus->blocks ? focus->candidate : BEARING_UNKNOWN;
    }
    if (bearing != BEARING_UNKNOWN && focus->blocks >= 3 && now_ms >= focus->next_ms) {
        focus->next_ms = now_ms + 150;
        return focus->candidate;
    }
    return BEARING_UNKNOWN;
}
