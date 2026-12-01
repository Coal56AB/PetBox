#include "acoustics.h"

/* Начальный фон, скорость нарастания и длительность различают типы событий */
Noise_t Acoustics_Update(AcousticState_t *state, unsigned mean, unsigned peak, unsigned crossings,
    unsigned sensitivity, bool listen, int64_t now_ms)
{
    unsigned previous = state->previous_mean;
    state->previous_mean = mean;
    if (!listen) {
        state->voice_blocks = 0;
        state->impulse_blocks = 0;
        return NO_NOISE;
    }
    if (state->warmup < 25) {
        ++state->warmup;
        state->background += ((float)mean - state->background) / state->warmup;
        return NO_NOISE;
    }

    /* Постоянный шум постепенно входит в фон даже после смены обстановки */
    float gate = state->background * (5.0f - sensitivity * 0.03f) + 150;
    float adjustment = ((float)mean - state->background) * (mean < gate ? 0.025f : 0.003f);
    state->background += adjustment;
    if (now_ms < state->next_ms)
        return NO_NOISE;

    Noise_t event = NO_NOISE;
    if (state->impulse_blocks) {
        /* Хлопок имеет резкий фронт и спад в пределах 60 мс */
        if (mean < gate)
            event = NOISE_CLAP;
        else if (++state->impulse_blocks > 6)
            event = NOISE_LOUD;
    }
    else if (mean > gate && peak > gate * 5 && mean > previous * 2 + 60)
        state->impulse_blocks = 1;
    else if (mean > gate && crossings >= 2 && crossings < 75) {
        if (++state->voice_blocks >= 12)
            event = NOISE_VOICE;
    }
    else
        state->voice_blocks = 0;

    if (event != NO_NOISE) {
        state->next_ms = now_ms + 1200;
        state->voice_blocks = 0;
        state->impulse_blocks = 0;
    }
    return event;
}
