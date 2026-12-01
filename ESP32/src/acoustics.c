#include "acoustics.h"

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
