#include "gesture.h"

#include <math.h>
#include <stdlib.h>

/* Начало нового контакта сбрасывает площадь и счетчики разворотов */
void Trace_Begin(Trace_t *trace, int x, int y)
{
    *trace = (Trace_t){ .start_x = x, .last_x = x, .min_x = x, .max_x = x,
        .start_y = y, .last_y = y, .min_y = y, .max_y = y };
}

/* Разворот учитывается только после хода не менее 14 пикселей */
static void Stroke(Trace_t *trace, int x, int y)
{
    if (!trace->direction) {
        float distance = sqrtf((float)(x * x + y * y));
        if (distance < 14)
            return;
        trace->axis_x = x / distance;
        trace->axis_y = y / distance;
        trace->extreme = (int)distance;
        trace->direction = 1;
        return;
    }
    int cross = (int)(y * trace->axis_x - x * trace->axis_y);
    if (cross < trace->cross_min)
        trace->cross_min = cross;
    if (cross > trace->cross_max)
        trace->cross_max = cross;

    int position = (int)(x * trace->axis_x + y * trace->axis_y);
    int delta = position - trace->extreme;
    if (delta * trace->direction > 0)
        trace->extreme = position;
    else if (abs(delta) >= 14) {
        ++trace->reversals;
        trace->direction = -trace->direction;
        trace->extreme = position;
    }
}

/* Площадь отличает петлю от возврата по той же линии в любую сторону */
TraceKind_t Trace_Move(Trace_t *trace, int x, int y)
{
    int dx = x - trace->last_x, dy = y - trace->last_y;
    int distance_sq = dx * dx + dy * dy;
    if (trace->kind != TRACE_NONE || distance_sq < 16)
        return TRACE_NONE;

    trace->length += sqrtf((float)distance_sq);
    trace->twice_area += (trace->last_x - trace->start_x) * dy - (trace->last_y - trace->start_y) * dx;
    trace->last_x = x;
    trace->last_y = y;
    if (x < trace->min_x)
        trace->min_x = x;
    if (x > trace->max_x)
        trace->max_x = x;
    if (y < trace->min_y)
        trace->min_y = y;
    if (y > trace->max_y)
        trace->max_y = y;
    Stroke(trace, x - trace->start_x, y - trace->start_y);

    int width = trace->max_x - trace->min_x, height = trace->max_y - trace->min_y;
    int gap_x = x - trace->start_x, gap_y = y - trace->start_y;
    int shorter = width < height ? width : height;
    int closure = shorter / 3;
    if (shorter >= 34 && width <= 2 * height && height <= 2 * width &&
        gap_x * gap_x + gap_y * gap_y <= closure * closure &&
        fabsf(trace->twice_area) >= 1.15f * width * height &&
        trace->length <= 2.2f * (width + height))
        trace->kind = TRACE_CIRCLE;
    else if (trace->reversals >= 3 && trace->cross_max - trace->cross_min <= 18)
        trace->kind = TRACE_SCRATCH;
    return trace->kind;
}
