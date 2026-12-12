#include "audio/music_beat.h"
#include "pet/pet.h"
#include <assert.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

enum { RATE = 16000, BLOCK = 160, BLOCK_MS = 10, KICK_MS = 100 };

/* Удар звучит поверх слабого постоянного баса и средней ноты. */
static void PulseBlock(int16_t *pcm, unsigned ms, unsigned phase, unsigned frequency)
{
    for (unsigned index = 0; index < BLOCK; ++index) {
        double time = (ms * RATE / 1000 + index) / (double)RATE;
        double sample = 180 * sin(2 * 3.141592653589793 * 60 * time) +
            1000 * sin(2 * 3.141592653589793 * 2300 * time);
        unsigned kick_frame = phase * RATE / 1000 + index;
        if (phase < KICK_MS)
            sample += 14000 * (1.0 - kick_frame / (double)(RATE * KICK_MS / 1000)) *
                sin(2 * 3.141592653589793 * frequency * kick_frame / RATE);
        pcm[index] = (int16_t)sample;
    }
}

static void PulseTrain(unsigned period_ms, unsigned frequency)
{
    MusicBeat_t beat = {0};
    int16_t pcm[BLOCK]; // Отсчеты очередного моно блока по положению
    unsigned hits = 0;
    bool predicted = false;
    for (unsigned ms = BLOCK_MS; ms < 5500; ms += BLOCK_MS) {
        unsigned phase = ms < 1000 ? KICK_MS : (ms - 1000) % period_ms;
        bool missing = ms >= 1000 && (ms - 1000) / period_ms == 6;
        PulseBlock(pcm, ms, missing ? KICK_MS : phase, frequency);
        bool hit = MusicBeat_Update(&beat, pcm, BLOCK, ms);
        if (ms < 1000) {
            assert(!hit);
            continue;
        }
        if (hit) {
            assert(phase <= BLOCK_MS);
            assert(beat.last_ms <= ms && beat.last_ms >= ms - BLOCK_MS);
            predicted |= missing;
            ++hits;
        }
    }
    assert(hits >= (4499 / period_ms) - 2);
    assert(predicted);
    assert(abs((int)beat.period_ms - (int)period_ms) <= BLOCK_MS);
    for (unsigned ms = 5500; ms < 5500 + 3 * period_ms; ms += BLOCK_MS)
        MusicBeat_Update(&beat, NULL, 0, ms);
    assert(beat.period_ms == 0 && beat.last_ms == 0);
}

static void ChangingTempo(void)
{
    MusicBeat_t beat = {0};
    int16_t pcm[BLOCK]; // Отсчеты очередного моно блока по положению
    for (unsigned ms = BLOCK_MS; ms <= 8000; ms += BLOCK_MS) {
        unsigned phase = ms < 4000 ? ms % 500 : (ms - 4000) % 330;
        PulseBlock(pcm, ms, phase, 1100);
        MusicBeat_Update(&beat, pcm, BLOCK, ms);
        if (ms == 3500)
            assert(beat.period_ms >= 490 && beat.period_ms <= 510);
    }
    assert(beat.period_ms >= 320 && beat.period_ms <= 340);
}

static void IrregularAttacks(void)
{
    static const unsigned attack_ms[] = {1000, 1490, 1820, 2540, 3030, 3360, 4080}; // Моменты атак, мс
    MusicBeat_t beat = {0};
    int16_t pcm[BLOCK]; // Отсчеты очередного моно блока по положению
    unsigned attack = 0;
    for (unsigned ms = BLOCK_MS; ms < 4800; ms += BLOCK_MS) {
        if (attack + 1 < sizeof(attack_ms) / sizeof(*attack_ms) && ms >= attack_ms[attack + 1])
            ++attack;
        PulseBlock(pcm, ms, ms < attack_ms[attack] ? KICK_MS : ms - attack_ms[attack], 3900);
        MusicBeat_Update(&beat, pcm, BLOCK, ms);
        assert(!beat.period_ms);
    }
}

/* Посторонние атаки меняют соседние интервалы, но сохраняют сетку долей. */
static void BetweenBeats(void)
{
    MusicBeat_t beat = {0};
    int16_t pcm[BLOCK]; // Отсчеты очередного моно блока по положению
    for (unsigned ms = BLOCK_MS; ms < 6000; ms += BLOCK_MS) {
        unsigned phase = ms % 500;
        unsigned between = ms / 500 % 2 ? 300 : 180;
        PulseBlock(pcm, ms, phase >= between ? phase - between : phase, 1100);
        if (MusicBeat_Update(&beat, pcm, BLOCK, ms)) {
            unsigned grid = (unsigned)beat.last_ms % 500;
            assert(grid < 30 || grid > 470);
        }
    }
    assert(beat.period_ms >= 490 && beat.period_ms <= 510);
}

/* Почти регулярные промежуточные удары не задают удвоенный темп. */
static void DoubleTempo(void)
{
    enum { PERIOD_MS = 750 };
    static const unsigned offsets[] = {330, 350, 360, 380, 350, 350, 420, 380, 350, 360, 340,
        420, 370, 330, 410, 390, 330, 410, 420, 370, 330}; // Промежуточный удар по номеру доли, мс
    MusicBeat_t beat = {0};
    int16_t pcm[BLOCK]; // Отсчеты очередного моно блока по положению
    for (unsigned ms = BLOCK_MS; ms <= 15000; ms += BLOCK_MS) {
        unsigned phase = ms % PERIOD_MS;
        unsigned between = offsets[ms / PERIOD_MS];
        PulseBlock(pcm, ms, phase >= between ? phase - between : phase, 1100);
        MusicBeat_Update(&beat, pcm, BLOCK, ms);
        if (ms > 5000)
            assert(abs((int)beat.period_ms - PERIOD_MS) <= 60);
    }
}

/* Проверяет обе стороны, небольшую глубину и непрерывность при смене опоры. */
static void Dancing(void)
{
    Pet_t pet = { .mood = PET_DANCE, .music_beat_ms = 1000 };
    Face_t pose = {0};
    float previous = 0;
    for (unsigned ms = 1000; ms <= 3000; ms += 20) {
        if (ms == 1200)
            pet.music_period_ms = 500;
        if (ms >= 1500 && ms % 500 == 0)
            pet.music_beat_ms = ms;
        Pet_Animate(&pet, &pose, ms);
        assert(fabsf(pose.sway - previous) < 1.5f);
        previous = pose.sway;
        if (ms < 1200)
            assert(pose.sway == 0 && pose.dance_lift == 0);
        if (ms >= 1700)
            assert(fabsf(pose.lift + pose.dance_lift) < 2.0f);
        if (ms == 2000)
            assert(pose.sway > 9.0f && pose.lift + pose.dance_lift > 1.5f);
        if (ms == 2500)
            assert(pose.sway < -9.0f && pose.lift + pose.dance_lift > 1.5f);
    }
    pet.music_beat_ms += 80;
    pet.music_period_ms = 400;
    for (unsigned ms = 3020; ms <= 3700; ms += 20) {
        if (ms == 3320)
            pet.mood = PET_IDLE;
        Pet_Animate(&pet, &pose, ms);
        assert(fabsf(pose.sway - previous) < 2.2f);
        previous = pose.sway;
    }
    assert(pose.sway == 0 && pose.dance_lift == 0);
}

int main(void)
{
    MusicBeat_t beat = {0};
    int16_t pcm[BLOCK] = {0}; // Отсчеты блока по положению
    for (unsigned block = 1; block <= 100; ++block)
        assert(!MusicBeat_Update(&beat, pcm, BLOCK, block * BLOCK_MS));
    PulseTrain(500, 67);
    PulseTrain(670, 90);
    PulseTrain(400, 2300);
    PulseTrain(330, 1100);
    PulseTrain(500, 4900);
    ChangingTempo();
    IrregularAttacks();
    BetweenBeats();
    DoubleTempo();
    Dancing();
    puts("music beat: OK");
    return 0;
}
