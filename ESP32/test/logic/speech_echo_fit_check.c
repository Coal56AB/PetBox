#include "audio/speech_echo_fit.h"

#include <assert.h>
#include <stdio.h>

/* Независимый сигнал на микрофоне сохраняется после оценки двух задержек динамика. */
static void EchoAndSpeech(void)
{
    SpeechEchoFit_t fit = {0};
    uint32_t random = 527;
    int16_t history[256] = {0}; // Последние отсчёты искусственной опоры
    uint64_t error = 0;
    for (unsigned index = 0; index < 34560; ++index) {
        random = random * 1664525u + 1013904223u;
        int16_t reference = (int16_t)((random >> 16) & 8191) - 4096;
        history[index % 256] = reference;
        int near = index < 32000 ? 0 : (index % 80 < 40 ? 96 : -96);
        int echo = history[(index - 29) % 256] / 2 - history[(index - 71) % 256] / 8;
        int16_t clean = SpeechEchoFit_Sample(&fit, echo + near, reference, false);
        if (index >= 32000) {
            assert(fit.ready);
            int deviation = clean - 8 * near;
            error += deviation * deviation;
        }
    }
    assert(error / 2560 < 2000);
}

/* Тишина и насыщение не блокируют настройку после появления пригодной опоры. */
static void ReferenceRecovery(void)
{
    SpeechEchoFit_t fit = {0};
    for (unsigned index = 0; index < 32000; ++index)
        assert(SpeechEchoFit_Sample(&fit, 0, 0, false) == 0);
    assert(!fit.ready);
    for (unsigned index = 0; index < 160; ++index)
        assert(SpeechEchoFit_Sample(&fit, INT16_MAX, 22000, true) == 0);
    uint32_t random = 527;
    for (unsigned index = 0; index < 32000; ++index) {
        random = random * 1664525u + 1013904223u;
        int16_t reference = (int16_t)((random >> 16) & 8191) - 4096;
        SpeechEchoFit_Sample(&fit, reference / 2, reference, false);
    }
    assert(fit.ready);
}

/* Короткая поправка успевает за изменением уровня динамика и сохраняет независимый голос. */
static void LevelChange(void)
{
    SpeechEchoFit_t fit = { .tracking = true };
    uint32_t random = 527;
    int16_t history[256] = {0}; // Последние отсчёты искусственной опоры
    uint64_t error = 0;
    for (unsigned index = 0; index < 39000; ++index) {
        random = random * 1664525u + 1013904223u;
        int16_t reference = (int16_t)((random >> 16) & 8191) - 4096;
        history[index % 256] = reference;
        int near = index < 36000 ? 0 : (index % 80 < 40 ? 96 : -96);
        int echo = history[(index - 29) % 256] / (index < 32000 ? 2 : 3);
        int16_t clean = SpeechEchoFit_Sample(&fit, echo + near, reference, false);
        if (index >= 36000) {
            assert(fit.ready);
            int deviation = clean - 8 * near;
            error += deviation * deviation;
        }
    }
    assert(error / 3000 < 4000);
}

int main(void)
{
    EchoAndSpeech();
    ReferenceRecovery();
    LevelChange();
    puts("speech echo fit: OK");
}
