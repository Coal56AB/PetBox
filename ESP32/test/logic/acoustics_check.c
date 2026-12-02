#include "audio/acoustics.h"
#include <assert.h>
#include <stdio.h>
#include <math.h>
#include <stdlib.h>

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
        Acoustics_Update(&state, silence, 5, true, false, ms);
    for (int ms = 300; ms < 1200; ms += 100) {
        assert(Acoustics_Update(&state, knock, 5, true, false, ms) == NO_NOISE);
        assert(Acoustics_Update(&state, silence, 5, true, false, ms + 10) == NO_NOISE);
    }
    assert(Acoustics_Update(&state, burst, 5, true, false, 1300) == NO_NOISE);
    assert(Acoustics_Update(&state, silence, 5, true, false, 1310) == NO_NOISE);
    assert(Acoustics_Update(&state, burst, 5, true, false, 1500) == NO_NOISE);
    assert(Acoustics_Update(&state, burst, 5, true, false, 1510) == NO_NOISE);
    assert(Acoustics_Update(&state, silence, 5, true, false, 1520) == NOISE_CLAP);
    for (int ms = 3000; ms < 3600; ms += 10)
        assert(Acoustics_Update(&state, burst, 0, true, false, ms) == NO_NOISE);
}

/* Два микрофонных входа с известной задержкой. Эхо-опора и пустой слот содержат помеху */
static void Bearings(void)
{
    enum { FRAMES = 160 };
    int16_t input[FRAMES * MIC_FRAME_WORDS] = {0}, source[FRAMES + 8], other[FRAMES];
    uint32_t random = 23;
    for (unsigned index = 0; index < FRAMES + 8; ++index) {
        random = random * 1664525u + 1013904223u;
        source[index] = (int16_t)((int)(random >> 17) - 16384);
        if (index < FRAMES) {
            random = random * 1664525u + 1013904223u;
            other[index] = (int16_t)((int)(random >> 17) - 16384);
            input[index * MIC_FRAME_WORDS] = other[index];
            input[index * MIC_FRAME_WORDS + 2] = other[index];
        }
    }
    assert(Acoustics_Bearing(input, FRAMES) == BEARING_UNKNOWN);
    for (int lag = -3; lag <= 3; ++lag) {
        for (int index = 0; index < FRAMES; ++index) {
            input[index * MIC_FRAME_WORDS + MIC_FIRST_SLOT] = source[index + 4];
            input[index * MIC_FRAME_WORDS + MIC_SECOND_SLOT] = source[index + 4 - lag];
        }
        int observed = Acoustics_Bearing(input, FRAMES);
        if (abs(lag) == 3)
            assert(observed == BEARING_UNKNOWN);
        else
            assert(abs(observed + 50 * lag) <= 3);
    }
    for (unsigned index = 0; index < FRAMES; ++index)
        input[index * MIC_FRAME_WORDS + MIC_SECOND_SLOT] = source[index + 4] / 2;
    assert(abs(Acoustics_Bearing(input, FRAMES)) <= 3);
    for (unsigned index = 0; index < FRAMES; ++index)
        input[index * MIC_FRAME_WORDS + MIC_SECOND_SLOT] = other[index];
    assert(Acoustics_Bearing(input, FRAMES) == BEARING_UNKNOWN);
    for (unsigned index = 0; index < FRAMES; ++index)
        input[index * MIC_FRAME_WORDS + MIC_SECOND_SLOT] = 0;
    assert(Acoustics_Bearing(input, FRAMES) == BEARING_UNKNOWN);

    /* Широкополосный сигнал с дробной задержкой. У зеркальных источников одна проекция */
    for (int degrees = 0; degrees < 360; degrees += 18) {
        double projection = cos(degrees * 0.017453293);
        double delay = -projection * MIC_SPACING_MM * MIC_RATE_HZ / 343000.0;
        for (int i = 0; i < FRAMES; ++i) {
            for (int ch = 0; ch < 2; ++ch) {
                double position = i - (ch ? delay : 0);
                input[i * MIC_FRAME_WORDS + (ch ? MIC_SECOND_SLOT : MIC_FIRST_SLOT)] =
                    (int16_t)(5000 * sin(position * 0.32) + 3600 * sin(position * 0.74) + 2750 * cos(position * 1.61));
            }
        }
        int observed = Acoustics_Bearing(input, FRAMES);
        assert(observed != BEARING_UNKNOWN);
        assert(fabs(acos(observed / 100.0) - acos(projection)) * 57.29578 < 18);
    }
    for (int i = 0; i < FRAMES; ++i) {
        input[i * MIC_FRAME_WORDS + MIC_FIRST_SLOT] = (int16_t)(4000 * sin(i * 1.5707963));
        input[i * MIC_FRAME_WORDS + MIC_SECOND_SLOT] = (int16_t)(4000 * sin((i - 2) * 1.5707963));
    }
    assert(Acoustics_Bearing(input, FRAMES) == BEARING_UNKNOWN);

    AcousticFocus_t focus = {0};
    assert(Acoustics_Focus(&focus, BEARING_FIRST, NO_NOISE, 100) == BEARING_UNKNOWN);
    assert(Acoustics_Focus(&focus, BEARING_UNKNOWN, NOISE_CLAP, 110) == BEARING_FIRST);
    assert(Acoustics_Focus(&focus, BEARING_UNKNOWN, NOISE_CLAP, 700) == BEARING_UNKNOWN);
    assert(Acoustics_Focus(&focus, BEARING_FIRST, NO_NOISE, 1300) == BEARING_UNKNOWN);
    assert(Acoustics_Focus(&focus, BEARING_SECOND, NO_NOISE, 1310) == BEARING_UNKNOWN);
    assert(Acoustics_Focus(&focus, BEARING_SECOND, NO_NOISE, 1320) == BEARING_UNKNOWN);
    assert(Acoustics_Focus(&focus, BEARING_SECOND, NO_NOISE, 1330) == BEARING_SECOND);
    assert(Acoustics_Focus(&focus, BEARING_SECOND, NO_NOISE, 1340) == BEARING_UNKNOWN);
}

static int Sample(uint32_t *random, unsigned amplitude)
{
    *random = *random * 1664525u + 1013904223u;
    return (int)((*random >> 16) % (2 * amplitude + 1)) - (int)amplitude;
}

/* Тихий источник с задержкой одного отсчета поверх раздельного шума микрофонов. */
static void DirectionFrames(int16_t input[160 * MIC_FRAME_WORDS], uint32_t *random, unsigned source, unsigned noise)
{
    int previous = Sample(random, source);
    for (unsigned index = 0; index < 160; ++index) {
        int next = Sample(random, source);
        input[index * MIC_FRAME_WORDS + MIC_FIRST_SLOT] = (int16_t)(next + Sample(random, noise));
        input[index * MIC_FRAME_WORDS + MIC_SECOND_SLOT] = (int16_t)(previous + Sample(random, noise));
        previous = next;
    }
}

static void WeakDirection(void)
{
    const unsigned sensitivity = 20;
    int16_t input[160 * MIC_FRAME_WORDS] = {0};
    uint32_t random = 101;
    AcousticDirection_t direction = {0};
    bool signal;
    SoundBearing_t onset;
    AcousticFocus_t focus = {0};
    for (unsigned index = 0; index < 80; ++index) {
        DirectionFrames(input, &random, 0, 8);
        assert(Acoustics_Locate(&direction, input, 160, sensitivity, false, &signal, &onset) == BEARING_UNKNOWN);
        assert(!signal);
    }
    float background = direction.background;
    assert(background > 0);

    /* Слабый источник сохраняет направление после долгого непрерывного звучания. */
    for (int index = 0; index < 200; ++index) {
        DirectionFrames(input, &random, 52, 8);
        SoundBearing_t bearing = Acoustics_Locate(&direction, input, 160, sensitivity, false, &signal, &onset);
        assert(signal && abs(onset + 50) <= 5);
        if (index < 5)
            assert(bearing == BEARING_UNKNOWN);
        else
            assert(abs(bearing + 50) <= 5);
        SoundBearing_t confirmed = Acoustics_Focus(&focus, bearing, NO_NOISE, 800 + index * 10);
        if (index < 7)
            assert(confirmed == BEARING_UNKNOWN);
        if (index == 7)
            assert(abs(confirmed + 50) <= 5);
    }
    assert(direction.background == background);
    assert(Acoustics_Locate(&direction, input, 160, 0, true, &signal, &onset) == BEARING_UNKNOWN);
    assert(!signal);
    assert(direction.background == background);

    /* Затухший источник и пауза перестают подтверждать прежний угол. */
    for (int index = 0; index < 17; ++index) {
        DirectionFrames(input, &random, index < 4 ? 8 : 0, 8);
        SoundBearing_t bearing = Acoustics_Locate(&direction, input, 160, sensitivity, false, &signal, &onset);
        assert(bearing == BEARING_UNKNOWN);
        assert(Acoustics_Focus(&focus, bearing, NO_NOISE, 2800 + index * 10) == BEARING_UNKNOWN);
    }
    assert(focus.blocks == 0);

    for (unsigned index = 0; index < 20; ++index) {
        DirectionFrames(input, &random, 0, 1500);
        assert(Acoustics_Locate(&direction, input, 160, sensitivity, true, &signal, &onset) == BEARING_UNKNOWN);
        assert(signal);
    }
    DirectionFrames(input, &random, 3500, 40);
    Acoustics_Locate(&direction, input, 160, sensitivity, true, &signal, &onset);
    assert(abs(onset + 50) <= 5);
}

/* Периодический звук остается заметным и не выдает неоднозначный угол. */
static void MusicPresence(void)
{
    enum { FRAMES = 160 };
    int16_t input[FRAMES * MIC_FRAME_WORDS] = {0};
    AcousticDirection_t direction = { .background = 38, .warmup = 25 };
    for (unsigned index = 0; index < FRAMES; ++index) {
        int16_t tone = (int16_t)(160 * sin(index * 1.5707963));
        input[index * MIC_FRAME_WORDS + MIC_FIRST_SLOT] = tone;
        input[index * MIC_FRAME_WORDS + MIC_SECOND_SLOT] = -tone;
    }
    bool signal;
    SoundBearing_t onset;
    for (unsigned index = 0; index < 120; ++index) {
        assert(Acoustics_Locate(&direction, input, FRAMES, 50, false, &signal, &onset) == BEARING_UNKNOWN);
        assert(signal);
    }

    /* Изолированный канал не открывает стереопорог. */
    for (unsigned index = 0; index < FRAMES; ++index)
        input[index * MIC_FRAME_WORDS + MIC_SECOND_SLOT] = 0;
    assert(Acoustics_Locate(&direction, input, FRAMES, 50, false, &signal, &onset) == BEARING_UNKNOWN);
    assert(!signal);
}

/* Отражение и шум снижают корреляцию, сохраняя различимый прямой пик. */
static void ReflectedDirection(void)
{
    enum { FRAMES = 160 };
    int16_t input[FRAMES * MIC_FRAME_WORDS] = {0}, source[FRAMES + 8];
    uint32_t random = 131;
    for (unsigned index = 0; index < FRAMES + 8; ++index)
        source[index] = (int16_t)Sample(&random, 100);
    for (unsigned index = 0; index < FRAMES; ++index) {
        input[index * MIC_FRAME_WORDS + MIC_FIRST_SLOT] = source[index + 8];
        input[index * MIC_FRAME_WORDS + MIC_SECOND_SLOT] =
            source[index + 7] + source[index + 1] * 85 / 100 + Sample(&random, 100) * 90 / 100;
    }
    AcousticDirection_t direction = { .background = 25, .warmup = 25 };
    bool signal;
    SoundBearing_t onset;
    SoundBearing_t bearing = BEARING_UNKNOWN;
    for (unsigned index = 0; index < 6; ++index)
        bearing = Acoustics_Locate(&direction, input, FRAMES, 50, false, &signal, &onset);
    assert(signal && abs(bearing + 50) <= 8);
}

/* Усреднение удерживает источник на фоне ВЧ помехи и после перехода к другой стороне. */
static void StableDirection(void)
{
    enum { FRAMES = 160 };
    int16_t input[FRAMES * MIC_FRAME_WORDS] = {0};
    uint32_t random = 413;
    AcousticDirection_t direction = { .background = 38, .warmup = 25 };
    bool signal;
    SoundBearing_t onset, bearing = BEARING_UNKNOWN;
    for (unsigned index = 0; index < 36; ++index) {
        DirectionFrames(input, &random, 100, 74);
        for (unsigned frame = 0; frame < FRAMES; ++frame) {
            int16_t *pair = &input[frame * MIC_FRAME_WORDS];
            int noise = frame % 2 ? 110 : -110;
            pair[MIC_FIRST_SLOT] += noise;
            pair[MIC_SECOND_SLOT] -= noise;
            if (index >= 24) {
                int16_t first = pair[MIC_FIRST_SLOT];
                pair[MIC_FIRST_SLOT] = pair[MIC_SECOND_SLOT];
                pair[MIC_SECOND_SLOT] = first;
            }
        }
        bearing = Acoustics_Locate(&direction, input, FRAMES, 50, false, &signal, &onset);
        assert(signal);
        if (index >= 8 && index < 24)
            assert(abs(bearing + 50) <= 10);
        if (index >= 33)
            assert(abs(bearing - 50) <= 10);
    }

    for (unsigned index = 0; index < ACOUSTIC_WINDOW; ++index) {
        DirectionFrames(input, &random, 0, 0);
        assert(Acoustics_Locate(&direction, input, FRAMES, 50, false, &signal, &onset) == BEARING_UNKNOWN);
        assert(!signal && onset == BEARING_UNKNOWN);
    }
    assert(!direction.correlation.count);
    float background = direction.background;
    Acoustics_DirectionReset(&direction);
    assert(!direction.correlation.count && direction.background == background);
    DirectionFrames(input, &random, 100, 8);
    assert(Acoustics_Locate(&direction, input, FRAMES, 50, true, &signal, &onset) == BEARING_UNKNOWN);
    assert(abs(onset + 50) <= 6); // Фронт доступен в первом блоке после паузы.
}

/* Равные независимые источники с противоположными задержками не задают устойчивый угол. */
static void CompetingSources(void)
{
    enum { FRAMES = 160 };
    int16_t input[FRAMES * MIC_FRAME_WORDS] = {0};
    uint32_t random = 731;
    AcousticDirection_t direction = { .background = 22, .warmup = 25 };
    bool signal;
    SoundBearing_t onset;
    for (unsigned block = 0; block < 60; ++block) {
        int first[FRAMES + 4], second[FRAMES + 4];
        for (unsigned frame = 0; frame < FRAMES + 4; ++frame) {
            first[frame] = Sample(&random, 100);
            second[frame] = Sample(&random, 100);
        }
        for (unsigned frame = 0; frame < FRAMES; ++frame) {
            input[frame * MIC_FRAME_WORDS + MIC_FIRST_SLOT] = first[frame + 2] + second[frame + 2];
            input[frame * MIC_FRAME_WORDS + MIC_SECOND_SLOT] = first[frame] + second[frame + 4];
        }
        assert(Acoustics_Locate(&direction, input, FRAMES, 50, false, &signal, &onset) == BEARING_UNKNOWN);
        assert(signal);
    }
}

/* Неизвестные блоки сохраняют голоса в окне, противоречащий угол начинает новое окно. */
static void IntermittentDirection(void)
{
    assert(Acoustics_SameBearing(-52, -47));
    assert(!Acoustics_SameBearing(-52, 50));
    assert(!Acoustics_SameBearing(BEARING_UNKNOWN, -100));
    AcousticFocus_t focus = {0};
    assert(Acoustics_Focus(&focus, -52, NO_NOISE, 100) == BEARING_UNKNOWN);
    assert(Acoustics_Focus(&focus, BEARING_UNKNOWN, NO_NOISE, 130) == BEARING_UNKNOWN);
    assert(Acoustics_Focus(&focus, -47, NO_NOISE, 165) == BEARING_UNKNOWN);
    assert(Acoustics_Focus(&focus, BEARING_UNKNOWN, NO_NOISE, 220) == BEARING_UNKNOWN);
    assert(abs(Acoustics_Focus(&focus, -50, NO_NOISE, 235) + 50) <= 4);

    focus = (AcousticFocus_t){0};
    assert(Acoustics_Focus(&focus, -50, NO_NOISE, 100) == BEARING_UNKNOWN);
    assert(Acoustics_Focus(&focus, -52, NO_NOISE, 130) == BEARING_UNKNOWN);
    assert(Acoustics_Focus(&focus, 50, NO_NOISE, 150) == BEARING_UNKNOWN);
    assert(Acoustics_Focus(&focus, -50, NO_NOISE, 190) == BEARING_UNKNOWN);
    assert(Acoustics_Focus(&focus, -50, NO_NOISE, 280) == BEARING_UNKNOWN);
    assert(Acoustics_Focus(&focus, -50, NO_NOISE, 335) == BEARING_UNKNOWN);
    assert(Acoustics_Focus(&focus, BEARING_UNKNOWN, NOISE_CLAP, 380) == BEARING_UNKNOWN);

    focus = (AcousticFocus_t){0};
    assert(Acoustics_Focus(&focus, 50, NO_NOISE, 100) == BEARING_UNKNOWN);
    assert(Acoustics_Focus(&focus, 54, NO_NOISE, 130) == BEARING_UNKNOWN);
    assert(Acoustics_Focus(&focus, BEARING_UNKNOWN, NOISE_LOUD, 190) > 0);
    assert(Acoustics_Focus(&focus, BEARING_UNKNOWN, NOISE_LOUD, 210) == BEARING_UNKNOWN);
}

/* Нажатие подавляет стук, сохраняя различимость сильного внешнего импульса */
static void NearPress(void)
{
    const AcousticBlock_t silence = {0};
    const AcousticBlock_t light = {1500, 13000, 1500, 35};
    const AcousticBlock_t strong = {3300, 20000, 3300, 35};
    AcousticState_t state = {0};
    for (int ms = 0; ms < 300; ms += 10)
        Acoustics_Update(&state, silence, 50, true, false, ms);
    AcousticState_t baseline = state;
    assert(Acoustics_Update(&state, light, 50, true, true, 300) == NO_NOISE);
    assert(Acoustics_Update(&state, silence, 50, true, true, 310) == NO_NOISE);
    assert(Acoustics_Update(&state, light, 50, true, false, 440) == NO_NOISE);
    assert(Acoustics_Update(&state, silence, 50, true, false, 450) == NOISE_CLAP);
    state = baseline;
    assert(Acoustics_Update(&state, strong, 50, true, true, 300) == NO_NOISE);
    assert(Acoustics_Update(&state, silence, 50, true, true, 310) == NOISE_CLAP);
    state = baseline;
    for (int block = 0; block < 7; ++block) {
        AcousticBlock_t loud = {3500, 6000, 130, 10};
        assert(Acoustics_Update(&state, loud, 50, true, true, 300 + block * 10) == NO_NOISE);
        Noise_t event = Acoustics_Update(&baseline, loud, 50, true, false, 300 + block * 10);
        assert(event == (block == 6 ? NOISE_LOUD : NO_NOISE));
    }
}

/* Слабый резкий импульс пугает во сне, нажатие сохраняет защиту от собственного шума. */
static void SleepStartle(void)
{
    const AcousticBlock_t sound = {750, 4100, 440, 16};
    const AcousticBlock_t quiet = {30, 75, 35, 8};
    for (unsigned scenario = 0; scenario < 4; ++scenario) {
        AcousticState_t state = {0};
        for (int ms = 0; ms < 300; ms += 10)
            assert(Acoustics_Update(&state, quiet, 50, true, false, ms) == NO_NOISE);
        Acoustics_Sleep(&state, scenario != 0);
        unsigned sensitivity = scenario == 3 ? 0 : 50;
        bool near_press = scenario == 2;
        assert(Acoustics_Update(&state, sound, sensitivity, true, near_press, 300) == NO_NOISE);
        Noise_t follow = Acoustics_Update(&state, quiet, sensitivity, true, near_press, 310);
        assert(follow == (scenario == 1 ? NOISE_CLAP : NO_NOISE));
    }
}

/* Проверяет устойчивый фон, импульс, удержание уровня, речь и собственный звук */
int main(void)
{
    AcousticState_t state = {0};
    for (int ms = 0; ms < 300; ms += 10)
        assert(Acoustics_Update(&state, (AcousticBlock_t){100, 220, 100, 12}, 50, true, false, ms) == NO_NOISE);

    assert(Acoustics_Update(&state, (AcousticBlock_t){1500, 13000, 1500, 35}, 50, true, false, 300) == NO_NOISE);
    assert(Acoustics_Update(&state, (AcousticBlock_t){100, 200, 100, 15}, 50, true, false, 310) == NOISE_CLAP);
    assert(Acoustics_Update(&state, (AcousticBlock_t){3000, 13000, 3000, 35}, 50, true, false, 350) == NO_NOISE);
    assert(Acoustics_Update(&state, (AcousticBlock_t){100, 200, 100, 15}, 50, true, false, 1600) == NO_NOISE);

    for (int block = 0; block < 7; ++block) {
        Noise_t event = Acoustics_Update(&state, (AcousticBlock_t){4000, 15000, 4000, 20}, 50, true, false, 1610 + block * 10);
        assert(event == (block == 6 ? NOISE_LOUD : NO_NOISE));
    }
    for (int block = 0; block < 12; ++block) {
        Noise_t event = Acoustics_Update(&state, (AcousticBlock_t){1100, 1700, 1100, 7}, 50, true, false, 3000 + block * 10);
        assert(event == (block == 11 ? NOISE_VOICE : NO_NOISE));
    }
    for (int block = 0; block < 50; ++block)
        assert(Acoustics_Update(&state, (AcousticBlock_t){5000, 19000, 5000, 11}, 50, false, false, 5000 + block * 10) == NO_NOISE);
    QuietRoom();
    Bearings();
    WeakDirection();
    MusicPresence();
    ReflectedDirection();
    StableDirection();
    CompetingSources();
    IntermittentDirection();
    NearPress();
    SleepStartle();
    puts("acoustics: OK");
    return 0;
}
