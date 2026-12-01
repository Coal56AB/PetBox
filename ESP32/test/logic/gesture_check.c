#include "gesture.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>

/* Оба направления, разные радиусы и неравномерная частота отсчетов */
static void Circle(int radius, int direction, int samples)
{
    Trace_t trace;
    Trace_Begin(&trace, 150 + radius, 160);
    int circles = 0;
    for (int sample = 1; sample <= samples; ++sample) {
        double angle = direction * 6.2831853 * sample / samples;
        TraceKind_t kind = Trace_Move(&trace, 150 + (int)(radius * cos(angle)), 160 + (int)(radius * sin(angle)));
        assert(kind != TRACE_SCRATCH);
        if (sample < samples * 3 / 4)
            assert(kind == TRACE_NONE);
        if (kind == TRACE_CIRCLE)
            ++circles;
    }
    assert(circles == 1);
}

int main(void)
{
    Circle(27, 1, 16);
    Circle(64, -1, 90);
    Trace_t trace;
    for (int angle = 0; angle <= 90; angle += 15) {
        Trace_Begin(&trace, 100, 100);
        for (int step = 0; step < 100; ++step) {
            int distance = abs(step % 40 - 20) * 2;
            Trace_Move(&trace, 100 + (int)(distance * cos(angle * 0.0174533)),
                100 + (int)(distance * sin(angle * 0.0174533)));
        }
        assert(trace.kind == TRACE_SCRATCH);
    }
    Trace_Begin(&trace, 180, 240);
    for (int y = 240; y >= 65; y -= 3)
        assert(Trace_Move(&trace, 180 + y % 3, y) == TRACE_NONE);
    Trace_Begin(&trace, 130, 120);
    for (int sample = 0; sample < 200; ++sample)
        assert(Trace_Move(&trace, 130 + sample % 3, 120 - sample % 3) == TRACE_NONE);
    puts("gestures: OK");
    return 0;
}
