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

Noise_t Acoustics_Update(AcousticState_t *state, AcousticBlock_t block, unsigned sensitivity,
    bool listen, int64_t now_ms)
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
    float gate = state->background * (2 + 3 * quiet) + 150 + 500 * margin;
    state->background += ((float)block.mean - state->background) * (block.mean < gate ? 0.025f : 0.003f);
    if (now_ms < state->next_ms)
        return NO_NOISE;

    bool bright = block.edge > block.mean * (0.25f + 0.35f * quiet);
    if (block.mean > gate * 1.5f && block.mean > 1200 + 5000 * margin)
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
            if (bright && block.mean > 250 + 1200 * margin)
                ++state->bright_blocks;
            if (++state->impulse_blocks > 6)
                state->impulse_blocks = 0;
        }
    }
    else if (bright && block.mean > gate && block.mean > 180 + 2800 * margin &&
        block.mean > previous * 2 + 60 && block.peak > gate * 4 && block.peak > 1600 + 13500 * margin) {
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

/* При 16 кГц три отсчета покрывают разность пути до 6,4 см */
SoundBearing_t Acoustics_Bearing(const int16_t *frames, unsigned count)
{
    enum { MAX_LAG = 3 };
    if (count < 24)
        return BEARING_UNKNOWN;

    float first_energy = 0, second_energy = 0, center_score = 0, best_score = 0;
    float first_score = 0, second_score = 0;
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
        if (lag == 0) {
            center_score = score;
            first_energy = aa;
            second_energy = bb;
        }
        else if (lag > 0)
            first_score = fmaxf(first_score, score);
        else
            second_score = fmaxf(second_score, score);
        if (score > best_score) {
            best_score = score;
            best_lag = lag;
        }
    }

    /* Тихие, несогласованные и одноканальные сигналы направления не дают */
    if (best_score < 0.72f || first_energy < count * 100.0f || second_energy < count * 100.0f)
        return BEARING_UNKNOWN;
    if (best_lag && best_score > center_score + 0.075f) {
        float opposite = best_lag > 0 ? second_score : first_score;
        if (best_score > opposite + 0.06f)
            return best_lag > 0 ? BEARING_FIRST : BEARING_SECOND;
        return BEARING_UNKNOWN;
    }

    /* Сильная разница уровней уточняет сторону близкого источника */
    if (first_energy > second_energy * 2.25f)
        return BEARING_FIRST;
    if (second_energy > first_energy * 2.25f)
        return BEARING_SECOND;
    return BEARING_CENTER;
}

SoundBearing_t Acoustics_Focus(AcousticFocus_t *focus, SoundBearing_t bearing, Noise_t event, int64_t now_ms)
{
    if (now_ms - focus->last_ms > 35) {
        focus->candidate = BEARING_UNKNOWN;
        focus->blocks = 0;
    }
    if (bearing != BEARING_UNKNOWN) {
        if (focus->candidate != bearing || now_ms - focus->last_ms > 15)
            focus->blocks = 0;
        focus->candidate = bearing;
        focus->last_ms = now_ms;
        if (focus->blocks < 3)
            ++focus->blocks;
    }
    if (event != NO_NOISE && (bearing != BEARING_UNKNOWN || event == NOISE_CLAP)) {
        focus->next_ms = now_ms + 400;
        return focus->candidate;
    }
    if (bearing != BEARING_UNKNOWN && focus->blocks >= 3 && now_ms >= focus->next_ms) {
        focus->next_ms = now_ms + 400;
        return bearing;
    }
    return BEARING_UNKNOWN;
}
