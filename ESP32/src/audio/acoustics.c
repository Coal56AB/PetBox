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

/* Внешние точки окна корреляции окружают физический максимум задержки около двух отсчетов */
SoundBearing_t Acoustics_Bearing(const int16_t *frames, unsigned count)
{
    enum { MAX_LAG = 3 };
    if (count < 24)
        return BEARING_UNKNOWN;

    float first_energy = 0, second_energy = 0;
    float scores[2 * MAX_LAG + 1]; // Корреляция по индексу задержка + MAX_LAG
    int best_lag = 0;
    for (int lag = -MAX_LAG; lag <= MAX_LAG; ++lag) {
        float aa = 0, bb = 0, ab = 0;
        /* Одинаковое окно для всех задержек. Разности ослабляют постоянную составляющую и гул */
        for (int index = MAX_LAG + 1; index < (int)count - MAX_LAG; ++index) {
            int first = index * MIC_FRAME_WORDS + MIC_FIRST_SLOT;
            int second = (index + lag) * MIC_FRAME_WORDS + MIC_SECOND_SLOT;
            float a = frames[first] - frames[first - MIC_FRAME_WORDS];
            float b = frames[second] - frames[second - MIC_FRAME_WORDS];
            aa += a * a;
            bb += b * b;
            ab += a * b;
        }
        float score = aa > 0 && bb > 0 ? ab / (sqrtf(aa) * sqrtf(bb)) : 0;
        scores[lag + MAX_LAG] = score;
        if (lag == 0) {
            first_energy = aa;
            second_energy = bb;
        }
    }

    for (int lag = -MAX_LAG; lag <= MAX_LAG; ++lag) {
        if (scores[lag + MAX_LAG] > scores[best_lag + MAX_LAG])
            best_lag = lag;
    }
    int peak = best_lag + MAX_LAG;
    // Умеренная корреляция проходит только при обособленном пике и физической задержке.
    if (abs(best_lag) == MAX_LAG || scores[peak] < 0.55f ||
        first_energy < count * 100.0f || second_energy < count * 100.0f)
        return BEARING_UNKNOWN;

    /* Сопоставимый дальний пик у периодического звука оставляет угол неизвестным */
    for (int lag = -MAX_LAG; lag <= MAX_LAG; ++lag) {
        if (abs(lag - best_lag) > 1 && scores[lag + MAX_LAG] >= scores[peak] - 0.06f)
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

/* Фон оценивается по разностям в более тихом канале, без влияния постоянного смещения. */
SoundBearing_t Acoustics_Locate(AcousticDirection_t *direction, const int16_t *frames,
    unsigned count, unsigned sensitivity, bool strong, bool *signal)
{
    *signal = false;
    if (!sensitivity || count < 24)
        return BEARING_UNKNOWN;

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
    SoundBearing_t bearing = strong || *signal ? Acoustics_Bearing(frames, count) : BEARING_UNKNOWN;
    /* Активность без направления поднимает фон медленнее, чем тихий неразличимый фон. */
    if (bearing == BEARING_UNKNOWN) {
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
