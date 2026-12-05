#include "audio/music_beat.h"
#include "pet/pet.h"
#include <assert.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>

enum { RATE = 16000, BLOCK = 160, BLOCK_MS = 10, KICK_MS = 100 };

/* Ритмический бас звучит поверх постоянной ноты и редких высоких акцентов. */
static void PulseTrain(unsigned period_ms)
{
    MusicBeat_t beat = {0};
    int16_t pcm[BLOCK]; // Отсчеты очередного моно блока по положению
    unsigned hits = 0;
    for (unsigned ms = BLOCK_MS; ms < 5500; ms += BLOCK_MS) {
        unsigned phase = ms < 1000 ? period_ms - BLOCK_MS : (ms - 1000) % period_ms;
        for (unsigned index = 0; index < BLOCK; ++index) {
            double time = (ms * RATE / 1000 + index) / (double)RATE;
            double bass = 850 * sin(2 * 3.141592653589793 * 60 * time);
            unsigned kick_frame = phase * RATE / 1000 + index;
            if (ms >= 1000 && phase < KICK_MS)
                bass += 14000 * (1.0 - kick_frame / (double)(RATE * KICK_MS / 1000)) *
                    sin(2 * 3.141592653589793 * 67 * kick_frame / RATE);
            pcm[index] = (int16_t)(bass + 1000 * sin(2 * 3.141592653589793 * 2300 * time));
        }
        bool hit = MusicBeat_Update(&beat, pcm, BLOCK, ms);
        if (ms < 1000) {
            assert(!hit || ms <= 20);
            continue;
        }
        if (hit) {
            assert(phase <= BLOCK_MS);
            ++hits;
        }
    }
    assert(hits == (4499 / period_ms) + 1);
}

int main(void)
{
    MusicBeat_t beat = {0};
    int16_t pcm[BLOCK] = {0}; // Отсчеты блока по положению
    for (unsigned block = 1; block <= 100; ++block)
        assert(!MusicBeat_Update(&beat, pcm, BLOCK, block * BLOCK_MS));
    PulseTrain(500);
    PulseTrain(330);

    Pet_t pet = { .mood = PET_DANCE, .music_beat_ms = 1000 };
    Face_t pose = {0};
    Pet_Animate(&pet, &pose, 990, 50);
    assert(pose.lift == 0);
    Pet_Animate(&pet, &pose, 1040, 50);
    assert(pose.lift <= -14);
    Pet_Animate(&pet, &pose, 1200, 50);
    assert(pose.lift == 0);
    pet.music_beat_ms = 1490;
    Pet_Animate(&pet, &pose, 1510, 50);
    assert(pose.lift < -6);
    puts("music beat: OK");
    return 0;
}
