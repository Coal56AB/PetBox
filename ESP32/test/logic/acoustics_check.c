#include "acoustics.h"
#include <assert.h>
#include <stdio.h>

/* Проверяет устойчивый фон, импульс, удержание уровня, речь и собственный звук */
int main(void)
{
    AcousticState_t state = {0};
    for (int ms = 0; ms < 300; ms += 10)
        assert(Acoustics_Update(&state, 100, 220, 12, 50, true, ms) == NO_NOISE);

    assert(Acoustics_Update(&state, 1500, 13000, 35, 50, true, 300) == NO_NOISE);
    assert(Acoustics_Update(&state, 100, 200, 15, 50, true, 310) == NOISE_CLAP);
    assert(Acoustics_Update(&state, 3000, 13000, 35, 50, true, 350) == NO_NOISE);
    assert(Acoustics_Update(&state, 100, 200, 15, 50, true, 1600) == NO_NOISE);

    for (int block = 0; block < 7; ++block) {
        Noise_t event = Acoustics_Update(&state, 4000, 15000, 20, 50, true, 1610 + block * 10);
        assert(event == (block == 6 ? NOISE_LOUD : NO_NOISE));
    }
    for (int block = 0; block < 12; ++block) {
        Noise_t event = Acoustics_Update(&state, 1100, 1700, 7, 50, true, 3000 + block * 10);
        assert(event == (block == 11 ? NOISE_VOICE : NO_NOISE));
    }
    for (int block = 0; block < 50; ++block)
        assert(Acoustics_Update(&state, 5000, 19000, 11, 50, false, 5000 + block * 10) == NO_NOISE);
    puts("acoustics: OK");
    return 0;
}
