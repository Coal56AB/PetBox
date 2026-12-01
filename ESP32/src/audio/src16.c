#include "src16.h"

#include <string.h>

#include "src16_coeffs.inc"

enum { RATE_BYPASS = 160, RATE_DOUBLE = 320, RATE_FRACTIONAL = 441, RATE_TRIPLE = 480 };

void Src16_MixStereo(int16_t *interleaved, size_t frames)
{
    for (size_t frame = 0; frame < frames; ++frame)
        interleaved[frame] = ((int32_t)interleaved[2 * frame] + interleaved[2 * frame + 1]) / 2;
}

bool Src16_Init(Src16_t *state, unsigned rate)
{
    *state = (Src16_t){0};
    switch (rate) {
    case 16000: state->step = RATE_BYPASS; break;
    case 32000: state->step = RATE_DOUBLE; break;
    case 44100: state->step = RATE_FRACTIONAL; break;
    case 48000: state->step = RATE_TRIPLE; break;
    default: return false;
    }
    if (state->step == RATE_FRACTIONAL)
        state->phase = 3 * SRC16_SOURCE_STEP;
    return true;
}

/* Транспонированная форма II хранит две задержки на секцию */
static float Filter(Src16_t *state, const float sections[SRC16_SECTIONS][5], float input)
{
    for (unsigned index = 0; index < SRC16_SECTIONS; ++index) {
        const float *c = sections[index];
        float output = c[0] * input + state->delay[index][0];
        state->delay[index][0] = c[1] * input - c[3] * output + state->delay[index][1];
        state->delay[index][1] = c[2] * input - c[4] * output;
        input = output;
    }
    return input;
}

static int16_t Pcm16(float sample)
{
    if (sample >= 32767)
        return INT16_MAX;
    if (sample <= -32768)
        return INT16_MIN;
    return (int16_t)(sample + (sample < 0 ? -0.5f : 0.5f));
}

size_t Src16_Process(Src16_t *state, const int16_t *input, size_t count,
    int16_t *output, size_t capacity, size_t *written)
{
    *written = 0;
    if (!state->step)
        return 0;
    if (state->step == RATE_BYPASS) {
        size_t used = count < capacity ? count : capacity;
        if (used)
            memmove(output, input, used * sizeof(*output));
        *written = used;
        return used;
    }

    bool fractional = state->step == RATE_FRACTIONAL;
    const float (*sections)[5] = sos[state->step == RATE_DOUBLE ? 0 : fractional ? 1 : 2];
    unsigned phase = state->phase;
    size_t accepted = 0, produced = 0;
    for (; accepted < count; ++accepted) {
        bool emit = phase < SRC16_SOURCE_STEP;
        if (emit && produced == capacity)
            break;
        float sample = Filter(state, sections, input[accepted]);
        if (fractional) {
            /* Шесть фиксированных отсчетов обходятся без вызова memmove на каждый вход */
            state->history[0] = state->history[1];
            state->history[1] = state->history[2];
            state->history[2] = state->history[3];
            state->history[3] = state->history[4];
            state->history[4] = state->history[5];
            state->history[5] = sample;
        }
        if (emit) {
            if (fractional) {
                const float *weights = interpolate[phase];
                sample = weights[0] * state->history[0];
                for (unsigned index = 1; index < SRC16_TAPS; ++index)
                    sample += weights[index] * state->history[index];
            }
            output[produced++] = Pcm16(sample);
            phase += state->step;
        }
        phase -= SRC16_SOURCE_STEP;
    }
    state->phase = (uint16_t)phase;
    *written = produced;
    return accepted;
}

size_t Src16_Finish(Src16_t *state, int16_t tail[SRC16_TAIL_COUNT])
{
    size_t produced = 0;
    if (state->step == RATE_FRACTIONAL && state->phase < 3 * SRC16_SOURCE_STEP) {
        const int16_t zeros[3] = {0}; // Виртуальные отсчеты по позиции после конца потока
        unsigned remaining = 3 * SRC16_SOURCE_STEP - state->phase;
        size_t pending = (remaining + RATE_FRACTIONAL - 1) / RATE_FRACTIONAL;
        Src16_Process(state, zeros, 3, tail, pending, &produced);
    }
    state->step = 0;
    return produced;
}
