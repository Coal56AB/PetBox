#include "gesture.h"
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
            160 + (int)(radius * sin(angle)), EYE_OUTSIDE, 1000 + sample * 12);
        assert(action != TOUCH_SCRATCH);
        if (sample < samples * 3 / 4)
            assert(action == TOUCH_NONE);
        if (action == TOUCH_CIRCLE)
            ++circles;
    }
    assert(circles == 1);
    assert(Gesture_Sample(&contact, true, false, 150 + radius, 160, EYE_OUTSIDE, 3000) == TOUCH_NONE);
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
    for (int face = 0; face < 2; ++face) {
        for (int y = 240; y >= 65; y -= 3)
            assert(Gesture_Sample(&contact, face != 0, true, 180, y, EYE_OUTSIDE, 3000) == TOUCH_NONE);
        assert(Gesture_Sample(&contact, face != 0, false, 180, 65, EYE_OUTSIDE, 3200) == TOUCH_SWIPE);
        assert(contact.skip_click);
    }
}

/* Малый шум не накапливается в поглаживание, удержание и двойное касание различимы */
static void Face(void)
{
    TouchGesture_t contact = {0};
    for (int sample = 0; sample < 100; ++sample)
        assert(Gesture_Sample(&contact, true, true, 180 + sample % 4, 200, EYE_OUTSIDE, sample * 10) == TOUCH_NONE);
    assert(Gesture_Sample(&contact, true, false, 180, 200, EYE_OUTSIDE, 1030) == TOUCH_HOLD);
    Gesture_Sample(&contact, true, true, 180, 200, EYE_OUTSIDE, 1100);
    assert(Gesture_Sample(&contact, true, false, 180, 200, EYE_OUTSIDE, 1120) == TOUCH_TAP);
    Gesture_Sample(&contact, true, true, 182, 198, EYE_OUTSIDE, 1200);
    assert(Gesture_Sample(&contact, true, false, 182, 198, EYE_OUTSIDE, 1250) == TOUCH_DOUBLE);
    Gesture_Sample(&contact, true, true, 170, 156, EYE_OUTSIDE, 1400);
    assert(Gesture_Sample(&contact, true, false, 240, 156, EYE_RIGHT, 1700) == TOUCH_STROKE);
    for (int angle = 0; angle <= 90; angle += 15) {
        Gesture_Reset(&contact, false);
        unsigned scratches = 0;
        for (int step = 0; step < 120; ++step) {
            int distance = abs(step % 40 - 20) * 2;
            TouchAction_t action = Gesture_Sample(&contact, true, true, 100 + (int)(distance * cos(angle * 0.0174533)),
                100 + (int)(distance * sin(angle * 0.0174533)), EYE_OUTSIDE, step * 12);
            if (action == TOUCH_SCRATCH)
                ++scratches;
        }
        assert(scratches == 1);
    }
}

int main(void)
{
    Circle(27, 1, 16);
    Circle(64, -1, 90);
    Screens();
    Face();
    puts("screen input and gestures: OK");
    return 0;
}
