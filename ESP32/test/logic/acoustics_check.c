#include "acoustics.h"
#include <assert.h>
#include <stdio.h>
#include <math.h>

/* Модели низкого стука, одиночного щелчка и двух блоков широкополосного хлопка */
static void QuietRoom(void)
{
    int16_t thump[160], clap[160];
    uint32_t random = 17;
    for (int index = 0; index < 160; ++index) {
        thump[index] = (int16_t)(13500 * sin(index * 0.0471) * exp(-index / 60.0));
        random = random * 1664525u + 1013904223u;
        clap[index] = (int16_t)((int)(random >> 17) - 16384);
    }
    AcousticBlock_t knock = Acoustics_Measure(thump, 160);
    AcousticBlock_t burst = Acoustics_Measure(clap, 160);
    AcousticBlock_t silence = {0};
    assert(knock.peak > 5000 && knock.edge < knock.mean / 4);
    AcousticState_t state = {0};
    for (int ms = 0; ms < 300; ms += 10)
        Acoustics_Update(&state, silence, 5, true, ms);
    for (int ms = 300; ms < 1200; ms += 100) {
        assert(Acoustics_Update(&state, knock, 5, true, ms) == NO_NOISE);
        assert(Acoustics_Update(&state, silence, 5, true, ms + 10) == NO_NOISE);
    }
    assert(Acoustics_Update(&state, burst, 5, true, 1300) == NO_NOISE);
    assert(Acoustics_Update(&state, silence, 5, true, 1310) == NO_NOISE);
    assert(Acoustics_Update(&state, burst, 5, true, 1500) == NO_NOISE);
    assert(Acoustics_Update(&state, burst, 5, true, 1510) == NO_NOISE);
    assert(Acoustics_Update(&state, silence, 5, true, 1520) == NOISE_CLAP);
    for (int ms = 3000; ms < 3600; ms += 10)
        assert(Acoustics_Update(&state, burst, 0, true, ms) == NO_NOISE);
}

/* Проверяет устойчивый фон, импульс, удержание уровня, речь и собственный звук */
int main(void)
{
    AcousticState_t state = {0};
    for (int ms = 0; ms < 300; ms += 10)
        assert(Acoustics_Update(&state, (AcousticBlock_t){100, 220, 100, 12}, 50, true, ms) == NO_NOISE);

    assert(Acoustics_Update(&state, (AcousticBlock_t){1500, 13000, 1500, 35}, 50, true, 300) == NO_NOISE);
    assert(Acoustics_Update(&state, (AcousticBlock_t){100, 200, 100, 15}, 50, true, 310) == NOISE_CLAP);
    assert(Acoustics_Update(&state, (AcousticBlock_t){3000, 13000, 3000, 35}, 50, true, 350) == NO_NOISE);
    assert(Acoustics_Update(&state, (AcousticBlock_t){100, 200, 100, 15}, 50, true, 1600) == NO_NOISE);

    for (int block = 0; block < 7; ++block) {
        Noise_t event = Acoustics_Update(&state, (AcousticBlock_t){4000, 15000, 4000, 20}, 50, true, 1610 + block * 10);
        assert(event == (block == 6 ? NOISE_LOUD : NO_NOISE));
    }
    for (int block = 0; block < 12; ++block) {
        Noise_t event = Acoustics_Update(&state, (AcousticBlock_t){1100, 1700, 1100, 7}, 50, true, 3000 + block * 10);
        assert(event == (block == 11 ? NOISE_VOICE : NO_NOISE));
    }
    for (int block = 0; block < 50; ++block)
        assert(Acoustics_Update(&state, (AcousticBlock_t){5000, 19000, 5000, 11}, 50, false, 5000 + block * 10) == NO_NOISE);
    QuietRoom();
    puts("acoustics: OK");
    return 0;
}
