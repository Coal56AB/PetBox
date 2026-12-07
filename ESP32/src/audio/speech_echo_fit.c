#include "speech_echo_fit.h"

#include <math.h>
#include <string.h>

enum {
    FIT_SAMPLES = 32000,   // Окно настройки при 16 кГц, отсчёты
    FIT_TRACK_BLOCK = 160, // Интервал проверки корреляции, отсчёты
};

/* Рекурсия Левинсона использует вектор корреляции вместо полной матрицы. */
static bool FitModel(SpeechEchoFit_t *fit)
{
    const float *corr = fit->autocorr;
    float predictor[SPEECH_ECHO_FIT_TAPS]; // Коэффициенты обратного предсказания по порядку
    if (corr[0] < 1e7f)
        return false;
    float error = corr[0] * 1.0005f;
    fit->weights[0] = fit->crosscorr[0] / error;
    predictor[0] = -corr[1] / error;
    error *= 1.0f - predictor[0] * predictor[0];
    for (unsigned order = 1; order < SPEECH_ECHO_FIT_TAPS; ++order) {
        if (!(error > corr[0] * 0.0001f) || !isfinite(error))
            return false;
        float residue = fit->crosscorr[order];
        for (unsigned tap = 0; tap < order; ++tap)
            residue -= corr[order - tap] * fit->weights[tap];
        float coefficient = residue / error;
        for (unsigned tap = 0; tap < order; ++tap)
            fit->weights[tap] += coefficient * predictor[order - 1 - tap];
        fit->weights[order] = coefficient;
        if (order + 1 == SPEECH_ECHO_FIT_TAPS)
            break;
        float reflection = -corr[order + 1];
        for (unsigned tap = 0; tap < order; ++tap)
            reflection -= corr[order - tap] * predictor[tap];
        reflection /= error;
        for (unsigned tap = 0; tap <= (order - 1) / 2; ++tap) {
            unsigned mirror = order - 1 - tap;
            float left = predictor[tap];
            float right = predictor[mirror];
            predictor[tap] = left + reflection * right;
            predictor[mirror] = right + reflection * left;
        }
        predictor[order] = reflection;
        error *= 1.0f - reflection * reflection;
    }
    for (unsigned tap = 0; tap < SPEECH_ECHO_FIT_TAPS; ++tap) {
        if (!isfinite(fit->weights[tap]))
            return false;
    }
    return true;
}

/* Короткая поправка следует за остатком, коррелированным с оценкой динамика. */
static float TrackEcho(SpeechEchoFit_t *fit, float mic, float estimate, bool clipped)
{
    unsigned index = (fit->track_next - 1) % SPEECH_ECHO_TRACK_TAPS;
    float previous = fit->track_history[index];
    fit->track_history[index] = fit->track_history[index + SPEECH_ECHO_TRACK_TAPS] = estimate;
    fit->track_next = index;
    fit->track_power += estimate * estimate - previous * previous;
    const float *history = fit->track_history + index;
    float corrected = 0;
    for (unsigned tap = 0; tap < SPEECH_ECHO_TRACK_TAPS; ++tap)
        corrected += history[tap] * fit->track_weights[tap];
    float error = mic - corrected;
    if (fit->track_update && !clipped && fit->track_power > 100000.0f) {
        float scale = 0.045f * error / (fit->track_power + 100000.0f);
        for (unsigned tap = 0; tap < SPEECH_ECHO_TRACK_TAPS; ++tap)
            fit->track_weights[tap] += history[tap] * scale;
    }
    fit->track_echo += corrected * corrected;
    fit->track_error += error * error;
    fit->track_dot += corrected * error;
    if (++fit->track_samples == FIT_TRACK_BLOCK) {
        fit->track_update = fit->track_echo > 100000.0f &&
            fit->track_dot * fit->track_dot > 0.12f * fit->track_echo * fit->track_error;
        fit->track_echo = fit->track_error = fit->track_dot = 0;
        fit->track_samples = 0;
    }
    return error;
}

int16_t SpeechEchoFit_Sample(SpeechEchoFit_t *fit, int16_t mic, int16_t reference, bool clipped)
{
    // Убывающий индекс оставляет текущую опору первым отсчётом непрерывной истории.
    unsigned index = (fit->next - 1) % SPEECH_ECHO_FIT_TAPS;
    fit->next = index;
    fit->history[index] = fit->history[index + SPEECH_ECHO_FIT_TAPS] = reference;
    const float *samples = fit->history + index;
    if (fit->observed < FIT_SAMPLES) {
        if (clipped)
            return 0;
        for (unsigned tap = 0; tap < SPEECH_ECHO_FIT_TAPS; ++tap) {
            fit->autocorr[tap] += reference * samples[tap];
            fit->crosscorr[tap] += mic * samples[tap];
        }
        if (++fit->observed == FIT_SAMPLES) {
            fit->ready = FitModel(fit);
            if (fit->ready)
                fit->track_weights[0] = 1;
            else {
                // После тихого или вырожденного окна следующий участок даёт новую оценку.
                memset(fit->autocorr, 0, sizeof(fit->autocorr));
                memset(fit->crosscorr, 0, sizeof(fit->crosscorr));
                fit->observed = 0;
            }
        }
    }
    if (!fit->ready)
        return 0;
    float estimate = 0;
    for (unsigned tap = 0; tap < SPEECH_ECHO_FIT_TAPS; ++tap)
        estimate += fit->weights[tap] * samples[tap];
    // Выход на тихих фразах использует запас PCM16 после вычитания.
    float clean = 8 * (fit->tracking ? TrackEcho(fit, mic, estimate, clipped) : mic - estimate);
    if (clean > INT16_MAX)
        return INT16_MAX;
    if (clean < INT16_MIN)
        return INT16_MIN;
    return (int16_t)clean;
}
