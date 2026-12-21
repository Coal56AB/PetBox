#include "input/gesture.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>

/* Оба направления, разные радиусы и неравномерная частота отсчетов */
static void Circle(int radius, int direction, int samples)
{
    TouchGesture_t contact = {0};
    Gesture_Sample(&contact, true, true, 150 + radius, 160, EYE_OUTSIDE, 1000);
    int circles = 0;
    for (int sample = 1; sample <= samples; ++sample) {
        double angle = direction * 6.2831853 * sample / samples;
        TouchAction_t action = Gesture_Sample(&contact, true, true, 150 + (int)(radius * cos(angle)),
            160 + (int)(radius * sin(angle)), EYE_OUTSIDE, 1000 + sample * 7);
        assert(action != TOUCH_SCRATCH);
        if (sample < samples * 3 / 4)
            assert(action == TOUCH_NONE || action == TOUCH_STROKE);
        if (action == TOUCH_CIRCLE)
            ++circles;
    }
    assert(circles == 1);
    assert(Gesture_Sample(&contact, true, false, 150 + radius, 160, EYE_OUTSIDE, 3000) == TOUCH_NONE);
}

/* Последующие обороты большого круга сохраняют выражение без повторных звуков */
static void RepeatedCircle(void)
{
    TouchGesture_t contact = {0};
    bool recognized = false;
    for (int step = 0; step <= 360; ++step) {
        double angle = step * 6.2831853 / 120;
        TouchAction_t action = Gesture_Sample(&contact, true, true, 180 + (int)(101 * cos(angle)),
            180 + (int)(101 * sin(angle)), EYE_OUTSIDE, 100 + step * 10);
        if (recognized)
            assert(action == TOUCH_NONE);
        if (action == TOUCH_CIRCLE)
            recognized = true;
    }
    assert(recognized);
}

/* Одни точки на разных экранах дают разные события */
static void Screens(void)
{
    TouchGesture_t contact = {0};
    Gesture_Sample(&contact, false, true, 115, 156, EYE_LEFT, 100);
    assert(Gesture_Sample(&contact, false, false, 115, 156, EYE_LEFT, 190) == TOUCH_NONE);
    assert(!contact.skip_click);
    for (int step = 0; step < 100; ++step) {
        int x = 138 + abs(step % 40 - 20) * 2;
        assert(Gesture_Sample(&contact, false, true, x, 180, EYE_OUTSIDE, 200 + step * 12) == TOUCH_NONE);
    }
    assert(Gesture_Sample(&contact, false, false, 170, 180, EYE_OUTSIDE, 1900) == TOUCH_NONE);
    assert(contact.skip_click);

    Gesture_Sample(&contact, false, true, 100, 100, EYE_OUTSIDE, 2000);
    assert(Gesture_Sample(&contact, true, true, 115, 156, EYE_LEFT, 2020) == TOUCH_NONE);
    assert(Gesture_Sample(&contact, true, false, 115, 156, EYE_LEFT, 2100) == TOUCH_NONE);
    assert(contact.skip_click && !contact.down);
    Gesture_Reset(&contact, true);
    assert(Gesture_Sample(&contact, true, true, 243, 156, EYE_RIGHT, 2300) == TOUCH_NONE);
    assert(Gesture_Sample(&contact, true, false, 243, 156, EYE_RIGHT, 2400) == TOUCH_NONE);
    Gesture_Sample(&contact, true, true, 243, 156, EYE_RIGHT, 2500);
    assert(Gesture_Sample(&contact, true, false, 244, 157, EYE_OUTSIDE, 2600) == TOUCH_WINK_RIGHT);
    Gesture_Sample(&contact, true, true, 116, 156, EYE_LEFT, 2700);
    assert(Gesture_Sample(&contact, true, false, 116, 156, EYE_LEFT, 2800) == TOUCH_WINK_LEFT);

}

/* Малый шум не накапливается в поглаживание, удержание и двойное касание различимы */
static void Face(void)
{
    TouchGesture_t contact = {0};
    for (int sample = 0; sample < 100; ++sample) {
        TouchAction_t action = Gesture_Sample(&contact, true, true, 180 + sample % 4, 200, EYE_OUTSIDE, sample * 10);
        assert(action == (sample == 75 ? TOUCH_HOLD : TOUCH_NONE));
    }
    assert(Gesture_Sample(&contact, true, false, 180, 200, EYE_OUTSIDE, 1030) == TOUCH_NONE);
    Gesture_Sample(&contact, true, true, 180, 200, EYE_OUTSIDE, 1100);
    assert(Gesture_Sample(&contact, true, false, 180, 200, EYE_OUTSIDE, 1120) == TOUCH_TAP);
    Gesture_Sample(&contact, true, true, 182, 198, EYE_OUTSIDE, 1200);
    assert(Gesture_Sample(&contact, true, false, 182, 198, EYE_OUTSIDE, 1250) == TOUCH_DOUBLE);
    Gesture_Sample(&contact, true, true, 170, 156, EYE_OUTSIDE, 1400);
    Gesture_Sample(&contact, true, true, 213, 156, EYE_RIGHT, 1450);
    assert(Gesture_Sample(&contact, true, false, 251, 156, EYE_RIGHT, 1510) == TOUCH_STROKE);
    for (int angle = 0; angle <= 90; angle += 15) {
        Gesture_Reset(&contact, false);
        unsigned scratches = 0;
        for (int step = 0; step < 120; ++step) {
            int distance = abs(step % 40 - 20) * 2;
            TouchAction_t action = Gesture_Sample(&contact, true, true, 100 + (int)(distance * cos(angle * 0.0174533)),
                100 + (int)(distance * sin(angle * 0.0174533)), EYE_OUTSIDE, step * 4);
            if (action == TOUCH_SCRATCH)
                ++scratches;
        }
        assert(scratches == 1);
    }
}

/* Долгое касание допускает смену жеста без паузы и без повторного старта при отпускании */
static void Continuous(void)
{
    TouchGesture_t contact = {0};
    Gesture_Sample(&contact, true, true, 170, 100, EYE_OUTSIDE, 0);
    assert(Gesture_Sample(&contact, true, true, 170, 100, EYE_OUTSIDE, 750) == TOUCH_HOLD);
    assert(Gesture_Sample(&contact, true, true, 170, 110, EYE_OUTSIDE, 760) == TOUCH_NONE);
    assert(Gesture_Sample(&contact, true, true, 170, 142, EYE_OUTSIDE, 786) == TOUCH_NONE);
    assert(Gesture_Sample(&contact, true, true, 170, 184, EYE_OUTSIDE, 820) == TOUCH_STROKE);
    assert(Gesture_Sample(&contact, true, true, 170, 205, EYE_OUTSIDE, 850) == TOUCH_NONE);
    for (int index = 0; index < 60; ++index) {
        int x = 170 + abs(index % 20 - 10) * 4;
        Gesture_Sample(&contact, true, true, x, 205, EYE_OUTSIDE, 860 + index * 7);
    }
    assert(contact.active == TOUCH_SCRATCH);
    for (int index = 0; index <= 40; ++index) {
        double angle = index * 6.2831853 / 40;
        Gesture_Sample(&contact, true, true, 180 + (int)(28 * cos(angle)),
            205 + (int)(28 * sin(angle)), EYE_OUTSIDE, 1300 + index * 7);
    }
    assert(contact.active == TOUCH_CIRCLE);
    for (int y = 205; y > 95; y -= 3)
        Gesture_Sample(&contact, true, true, 208, y, EYE_OUTSIDE, 1610 + (205 - y));
    assert(contact.active == TOUCH_STROKE);
    assert(Gesture_Sample(&contact, true, true, 208, 95, EYE_OUTSIDE, 6100) == TOUCH_TRACK);
    assert(Gesture_Sample(&contact, true, false, 208, 95, EYE_OUTSIDE, 6200) == TOUCH_NONE);
}

/* Направление, прямота и длина навигации проверяются на границе с поглаживанием */
static void Navigation(void)
{
    for (int face = 0; face < 2; ++face) {
        int sign = face ? 1 : -1;
        for (int length = MENU_SWIPE_PX - 1; length <= MENU_SWIPE_PX; ++length) {
            TouchGesture_t contact = {0};
            int start = face ? 80 : 280;
            for (int x = 0; x <= length; ++x)
                assert(Gesture_Sample(&contact, face != 0, true, start + sign * x, 170 + x / 10,
                    EYE_OUTSIDE, 100 + x * 2) == TOUCH_NONE);
            TouchAction_t release = Gesture_Sample(&contact, face != 0, false, start + sign * length,
                170 + length / 10, EYE_OUTSIDE, 470);
            assert((release == (sign > 0 ? TOUCH_SWIPE_RIGHT : TOUCH_SWIPE_LEFT)) == (length == MENU_SWIPE_PX));
            assert(contact.skip_click);
        }
        for (int direction = -1; direction <= 1; direction += 2) {
            TouchGesture_t contact = {0};
            unsigned strokes = 0;
            for (int travel = 0; travel <= 440; ++travel) {
                int y = 180 + direction * (110 - abs(travel % 220 - 110));
                TouchAction_t action = Gesture_Sample(&contact, face != 0, true, 180, y, EYE_OUTSIDE, 1200 + travel * 9 / 5);
                assert(action == TOUCH_NONE || action == TOUCH_STROKE);
                if (action == TOUCH_STROKE)
                    ++strokes;
            }
            assert(strokes == (unsigned)face);
            assert(Gesture_Sample(&contact, face != 0, false, 180, 180, EYE_OUTSIDE, 2200) == TOUCH_NONE);
        }
    }

    /* Сильный свайп влево открывает игры, короткий ход остается поглаживанием */
    for (int length = MENU_SWIPE_PX - 1; length <= MENU_SWIPE_PX; ++length) {
        TouchGesture_t contact = {0};
        for (int i = 0; i <= length; ++i)
            assert(Gesture_Sample(&contact, true, true, 280 - i, 160, EYE_OUTSIDE, 100 + i) == TOUCH_NONE);
        assert(Gesture_Sample(&contact, true, false, 280 - length, 160, EYE_OUTSIDE, 101 + length) ==
            (length == MENU_SWIPE_PX ? TOUCH_SWIPE_LEFT : TOUCH_STROKE));
    }

    /* Обратный, диагональный и ломаный ход с большим итоговым смещением */
    for (int variant = 0; variant < 3; ++variant) {
        TouchGesture_t contact = {0};
        int start = variant == 0 ? 260 : 65;
        int end = variant == 0 ? 65 : 260;
        Gesture_Sample(&contact, true, true, start, 160, EYE_OUTSIDE, 1000);
        if (variant == 2) {
            Gesture_Sample(&contact, true, true, 180, 160, EYE_OUTSIDE, 1030);
            Gesture_Sample(&contact, true, true, 105, 160, EYE_OUTSIDE, 1060);
        }
        assert(Gesture_Sample(&contact, true, false, end, variant == 1 ? 250 : 160,
            EYE_OUTSIDE, 1150) != TOUCH_SWIPE_RIGHT);
    }
}

/* Одна траектория в двух темпах. Медленное движение сохраняет только взгляд */
static void Pace(void)
{
    for (int shape = 0; shape < 3; ++shape) {
        for (int slow = 0; slow < 3; ++slow) {
            TouchGesture_t contact = {0};
            int x = 0, y = 0, ms = 100;
            for (int step = 0; step <= 120; ++step) {
                if (shape == 0) {
                    x = 170;
                    y = 100 + step;
                }
                else if (shape == 1) {
                    x = 150 + (int)(38 * cos(step * 6.2831853 / 120));
                    y = 180 + (int)(38 * sin(step * 6.2831853 / 120));
                }
                else {
                    x = 150 + abs(step % 40 - 20) * 2;
                    y = 180;
                }
                ms = 100 + step * (slow == 2 ? 28 : slow == 1 ? 5 : 1);
                TouchAction_t action = Gesture_Sample(&contact, true, true, x, y, EYE_OUTSIDE, ms);
                if (slow && !(shape == 2 && slow == 1))
                    assert(action == TOUCH_NONE || action == TOUCH_TRACK);
            }
            TouchAction_t wanted[] = { TOUCH_STROKE, TOUCH_CIRCLE, TOUCH_SCRATCH };
            if (slow && !(shape == 2 && slow == 1))
                assert(!contact.expressed);
            else
                assert(contact.active == wanted[shape]);
            assert(Gesture_Sample(&contact, true, false, x, y, EYE_OUTSIDE, ms + 20) == TOUCH_NONE);
        }
    }

    /* Долгий медленный ход вправо остается на лице. Быстрый ход и последующее замедление различимы */
    TouchGesture_t contact = {0};
    for (int x = 70; x <= 270; ++x) {
        TouchAction_t action = Gesture_Sample(&contact, true, true, x, 180, EYE_OUTSIDE, x * 14);
        assert(action == TOUCH_NONE || action == TOUCH_TRACK);
    }
    assert(Gesture_Sample(&contact, true, false, 270, 180, EYE_OUTSIDE, 3800) == TOUCH_NONE);
    Gesture_Sample(&contact, true, true, 150, 100, EYE_OUTSIDE, 4000);
    Gesture_Sample(&contact, true, true, 150, 140, EYE_OUTSIDE, 4060);
    assert(Gesture_Sample(&contact, true, true, 150, 175, EYE_OUTSIDE, 4120) == TOUCH_STROKE);
    unsigned tracking = 0;
    for (int x = 151; x <= 240; ++x) {
        TouchAction_t action = Gesture_Sample(&contact, true, true, x, 175, EYE_OUTSIDE, 4180 + (x - 150) * 18);
        assert(action == TOUCH_NONE || action == TOUCH_TRACK);
        if (action == TOUCH_TRACK)
            ++tracking;
    }
    assert(tracking == 1 && contact.active == TOUCH_TRACK);
    Gesture_Sample(&contact, true, true, 240, 175, EYE_OUTSIDE, 5700);
    Gesture_Sample(&contact, true, true, 240, 136, EYE_OUTSIDE, 5750);
    assert(Gesture_Sample(&contact, true, true, 240, 94, EYE_OUTSIDE, 5800) == TOUCH_STROKE);
    Gesture_Reset(&contact, false);
    Gesture_Sample(&contact, true, true, 150, 100, EYE_OUTSIDE, 5900);
    assert(Gesture_Sample(&contact, true, false, 150, 212, EYE_OUTSIDE, 5940) == TOUCH_NONE);
    Gesture_Sample(&contact, true, true, 150, 100, EYE_OUTSIDE, 6000);
    assert(Gesture_Sample(&contact, true, false, 150, 163, EYE_OUTSIDE, 6470) == TOUCH_NONE);
}

/* Плавные широкие возвраты сохраняют мурлыканье, быстрые короткие возвраты вызывают смех. */
static void GentleStroke(void)
{
    TouchGesture_t contact = {0};
    unsigned strokes = 0;
    for (unsigned ms = 0; ms <= 3600; ms += 20) {
        unsigned leg = ms / 600;
        int offset = (int)(170 * (ms % 600) / 600);
        int y = leg % 2 ? 270 - offset : 100 + offset;
        int x = 180 + (int)(ms / 20 % 5) - 2;
        TouchAction_t action = Gesture_Sample(&contact, true, true, x, y, EYE_OUTSIDE, 100 + ms);
        assert(action == TOUCH_NONE || action == TOUCH_TRACK || action == TOUCH_STROKE);
        if (action == TOUCH_STROKE)
            ++strokes;
    }
    assert(strokes && contact.active == TOUCH_STROKE);
    assert(Gesture_Sample(&contact, true, false, 180, 100, EYE_OUTSIDE, 3720) == TOUCH_NONE);
}

/* Плавный ход замедляется в обоих концах. Короткая пауза на развороте сохраняет мурчание. */
static void StrokeTurnaround(void)
{
    for (unsigned pause = 0; pause <= 400; pause += 80) {
        TouchGesture_t contact = {0};
        unsigned strokes = 0;
        unsigned leg_ms = 800 + pause;
        for (unsigned ms = 0; ms <= 6 * leg_ms; ms += 20) {
            unsigned phase = ms % leg_ms;
            if (phase > 800)
                phase = 800;
            int offset = (int)lround(85 * cos(3.14159265358979 * phase / 800));
            int y = ms / leg_ms % 2 ? 180 + offset : 180 - offset;
            TouchAction_t action = Gesture_Sample(&contact, true, true, 180, y, EYE_OUTSIDE, 100 + ms);
            if (action == TOUCH_STROKE)
                ++strokes;
            if (strokes)
                assert(contact.active == TOUCH_STROKE);
        }
        assert(strokes == 1);
        TracePoint_t last = contact.points[contact.newest];
        uint32_t stopped = last.time_ms + TOUCH_STROKE_IDLE_MS;
        assert(Gesture_Sample(&contact, true, true, last.x, last.y, EYE_OUTSIDE, stopped - 1) == TOUCH_NONE);
        assert(Gesture_Sample(&contact, true, true, last.x, last.y, EYE_OUTSIDE, stopped) == TOUCH_TRACK);
        assert(Gesture_Sample(&contact, true, false, last.x, last.y, EYE_OUTSIDE, stopped + 1) == TOUCH_NONE);
    }
}
/* Один быстрый ход дает сердечки, затем умеренная щекотка той же ширины вызывает смех */
static void StrokeToTickle(void)
{
    TouchGesture_t contact = {0};
    unsigned strokes = 0, laughs = 0;
    for (int travel = 0; travel <= 6 * 78; ++travel) {
        int y = 130 + 78 - abs(travel % 156 - 78);
        int ms = travel <= 78 ? travel : 78 + (travel - 78) * 8 / 3;
        TouchAction_t action = Gesture_Sample(&contact, true, true, 180, y, EYE_OUTSIDE, 100 + ms);
        if (action == TOUCH_STROKE)
            ++strokes;
        if (action == TOUCH_SCRATCH)
            ++laughs;
        if (travel > 4 * 78)
            assert(contact.active == TOUCH_SCRATCH);
    }
    assert(strokes == 1 && laughs == 1);
    assert(Gesture_Sample(&contact, true, false, 180, 130, EYE_OUTSIDE, 2000) == TOUCH_NONE);
}

/* Обе диагонали и оба направления первого хода при одинаковом боковом разбросе */
static void Diagonals(void)
{
    for (int slope = -1; slope <= 1; slope += 2) {
        for (int start = -1; start <= 1; start += 2) {
            for (int slow = 0; slow <= 1; ++slow) {
                TouchGesture_t contact = {0};
                for (int step = 0; step < 15; ++step) {
                    int offset = start * step * 7;
                    Gesture_Sample(&contact, true, true, 180 + offset, 180 + slope * offset,
                        EYE_OUTSIDE, 100 + step * (slow ? 50 : 12));
                }
                assert(contact.active == (slow ? TOUCH_TRACK : TOUCH_STROKE));
            }
            for (unsigned seed = 1; seed <= 64; ++seed) {
                TouchGesture_t contact = {0};
                uint32_t random = seed;
                for (int step = 0; step < 42; ++step) {
                    int travel = abs(step * 8 % 144 - 72);
                    random = random * 1664525u + 1013904223u;
                    double jitter = ((int)(random % 201) - 100) * 0.06;
                    int x = (int)lround((travel + jitter) * 0.7071);
                    int y = (int)lround((travel - jitter) * 0.7071);
                    Gesture_Sample(&contact, true, true, 180 + start * x, 180 + slope * start * y,
                        EYE_OUTSIDE, 100 + step * 16);
                }
                assert(contact.active == TOUCH_SCRATCH);
            }
        }
    }
}

/* После уверенного начала умеренный ход и короткие замедления сохраняют эмоцию */
static void Hysteresis(void)
{
    TouchAction_t moods[] = { TOUCH_STROKE, TOUCH_CIRCLE, TOUCH_SCRATCH };
    for (unsigned index = 0; index < sizeof(moods) / sizeof(*moods); ++index) {
        TouchGesture_t contact = {0};
        int ms = 100, x = 170, y = 110;
        for (int step = 0; step <= 60; ++step) {
            if (moods[index] == TOUCH_STROKE)
                y = 110 + step * 2;
            else if (moods[index] == TOUCH_CIRCLE) {
                double angle = step * 6.2831853 / 60;
                x = 145 + (int)(26 * cos(angle));
                y = 180 + (int)(26 * sin(angle));
            }
            else
                y = 145 + abs(step * 4 % 80 - 40);
            Gesture_Sample(&contact, true, true, x, y, EYE_OUTSIDE, ms);
            ms += 3;
        }
        assert(contact.active == moods[index]);
        for (int step = 0; step < 13; ++step) {
            x += 8;
            ms += step % 4 == 0 ? 50 : 23;
            Gesture_Sample(&contact, true, true, x, y, EYE_OUTSIDE, ms);
            assert(contact.active == moods[index]);
        }
        ms += 600;
        Gesture_Sample(&contact, true, true, x, y, EYE_OUTSIDE, ms);
        assert(contact.active == (moods[index] == TOUCH_SCRATCH ? TOUCH_TRACK : moods[index]));
        for (int step = 0; step < 12; ++step) {
            x -= 6;
            ms += 75;
            Gesture_Sample(&contact, true, true, x, y, EYE_OUTSIDE, ms);
        }
        assert(contact.active == TOUCH_TRACK);
        assert(Gesture_Sample(&contact, true, false, x, y, EYE_OUTSIDE, ms + 20) == TOUCH_NONE);
    }
}

/* Размашистые быстрые возвраты рук владельца на обеих диагоналях сохраняют смех */
static void WideTickle(void)
{
    for (int slope = -1; slope <= 1; slope += 2) {
        TouchGesture_t contact = {0};
        unsigned laughs = 0;
        for (int step = 0; step < 100; ++step) {
            int offset = abs(step % 20 - 10) * 11;
            int x = 120 + offset;
            int y = 180 + slope * (offset * 2 / 3);
            TouchAction_t action = Gesture_Sample(&contact, true, true, x, y, EYE_OUTSIDE, 100 + step * 12);
            if (action == TOUCH_SCRATCH)
                ++laughs;
            if (laughs)
                assert(contact.active == TOUCH_SCRATCH);
        }
        assert(laughs == 1);
        TracePoint_t last = contact.points[contact.newest];
        int64_t pause = last.time_ms + TOUCH_MOTION_IDLE_MS;
        assert(Gesture_Sample(&contact, true, true, last.x, last.y, EYE_OUTSIDE, pause - 1) == TOUCH_NONE);
        assert(Gesture_Sample(&contact, true, true, last.x, last.y, EYE_OUTSIDE, pause) == TOUCH_TRACK);
        assert(Gesture_Sample(&contact, true, false, last.x, last.y, EYE_OUTSIDE, pause + 1) == TOUCH_NONE);
    }
}

/* Серия с переходами между глазами, прерыванием движением и выходом с лица */
static void TapBurst(void)
{
    TouchGesture_t same = {0};
    const TouchAction_t expected_same[] = { TOUCH_TAP, TOUCH_DOUBLE, TOUCH_TAP_BURST, TOUCH_TAP_BURST };
    int64_t start = 100;
    for (unsigned tap = 0; tap < sizeof(expected_same) / sizeof(*expected_same); ++tap) {
        assert(Gesture_Sample(&same, true, true, 180, 170, EYE_OUTSIDE, start) == TOUCH_NONE);
        assert(Gesture_Sample(&same, true, false, 180, 170, EYE_OUTSIDE, start + 35) == expected_same[tap]);
        start += tap == 2 ? TAP_BURST_KEEP_MS - 1 : 100;
    }
    start += TAP_BURST_KEEP_MS;
    Gesture_Sample(&same, true, true, 180, 170, EYE_OUTSIDE, start);
    assert(Gesture_Sample(&same, true, false, 180, 170, EYE_OUTSIDE, start + 35) == TOUCH_TAP);

    TouchGesture_t contact = {0};
    int ms = 100;
    for (int group = 0; group < 5; ++group) {
        for (int tap = 0; tap < 8; ++tap) {
            EyeHit_t eye = tap % 2 ? EYE_OUTSIDE : EYE_LEFT;
            int x = tap % 2 ? 200 : 120;
            Gesture_Sample(&contact, true, true, x, 170, eye, ms);
            TouchAction_t action = Gesture_Sample(&contact, true, false, x, 170, eye, ms + 30);
            TouchAction_t expected = eye == EYE_LEFT ? TOUCH_WINK_LEFT : TOUCH_TAP;
            if (tap >= 2)
                expected = TOUCH_TAP_BURST;
            assert(action == expected);
            ms += 130;
        }
        if (group == 0)
            ms += TAP_BURST_INTERVAL_MS;
        else if (group == 1)
            Gesture_Reset(&contact, false);
        else {
            bool face = group != 2;
            Gesture_Sample(&contact, face, true, 180, 170, EYE_OUTSIDE, ms);
            int dx = group == 3 ? 10 : 0;
            ms += group == 4 ? TOUCH_HOLD_MS : 40;
            Gesture_Sample(&contact, face, false, 180 + dx, 170, EYE_OUTSIDE, ms);
            ms += 40;
        }
    }
}

static void DialogueSwipe(void)
{
    for (int direction = -1; direction <= 1; direction += 2) {
        TouchGesture_t face = {0}, answer = {0};
        int start = direction > 0 ? 80 : 280;
        for (int i = 0; i <= 20; ++i) {
            int x = start + direction * i * 10;
            int ms = 100 + i * 12;
            assert(Gesture_Sample(&face, true, true, x, 180, EYE_OUTSIDE, ms) == TOUCH_NONE);
            assert(Gesture_Sample(&answer, false, true, x, 180, EYE_OUTSIDE, ms) == TOUCH_NONE);
        }
        int end = start + direction * 200;
        assert(Gesture_Sample(&answer, false, false, end, 180, EYE_OUTSIDE, 350) ==
            (direction > 0 ? TOUCH_SWIPE_RIGHT : TOUCH_SWIPE_LEFT));
        assert(Gesture_Sample(&face, true, false, end, 180, EYE_OUTSIDE, 350) ==
            (direction > 0 ? TOUCH_SWIPE_RIGHT : TOUCH_SWIPE_LEFT));
    }
}

int main(void)
{
    Circle(27, 1, 16);
    Circle(64, -1, 90);
    RepeatedCircle();
    Screens();
    Face();
    TapBurst();
    Navigation();
    Continuous();
    Pace();
    GentleStroke();
    StrokeTurnaround();
    StrokeToTickle();
    Diagonals();
    Hysteresis();
    WideTickle();
    DialogueSwipe();
    puts("screen input and gestures: OK");
    return 0;
}
