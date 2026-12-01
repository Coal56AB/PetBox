#include "gesture.h"

#include <math.h>
#include <stdlib.h>

/* Начало локальной фигуры сохраняет исходную точку всего контакта */
static void BeginFigure(TouchGesture_t *gesture, int x, int y, uint32_t now_ms)
{
    gesture->newest = 0;
    gesture->count = 1;
    gesture->points[0] = (TracePoint_t){ .x = x, .y = y, .time_ms = now_ms };
}

/* Средняя скорость относится ко всему распознанному ходу, включая промежутки между отсчетами */
static bool FastEnough(float distance, uint32_t elapsed_ms, unsigned pixels_per_second)
{
    return distance * 1000 >= elapsed_ms * (float)pixels_per_second;
}

/* Каждый суффикс заканчивается под пальцем. Предыдущий жест не входит в новую фигуру */
static TouchAction_t Figure(const TouchGesture_t *gesture, bool released)
{
    unsigned index = gesture->newest;
    TracePoint_t tip = gesture->points[index];
    int min_x = 0, max_x = 0, min_y = 0, max_y = 0, twice_area = 0;
    int x = 0, y = 0, reversals = 0, direction = 0;
    float length = 0, axis_x = 0, axis_y = 0, extreme = 0, min_cross = 0, max_cross = 0;
    float largest_step = 0;
    bool stroke = false;
    bool detailed = gesture->active == TOUCH_CIRCLE || gesture->active == TOUCH_SCRATCH;
    for (unsigned offset = 1; offset < gesture->count; ++offset) {
        largest_step = fmaxf(largest_step, gesture->points[index].step);
        length += gesture->points[index].step;
        index = index ? index - 1 : TRACE_POINTS - 1;
        int next_x = gesture->points[index].x - tip.x, next_y = gesture->points[index].y - tip.y;
        twice_area += x * next_y - y * next_x;
        x = next_x;
        y = next_y;
        if (x < min_x)
            min_x = x;
        if (x > max_x)
            max_x = x;
        if (y < min_y)
            min_y = y;
        if (y > max_y)
            max_y = y;
        int width = max_x - min_x, height = max_y - min_y;
        int shorter = width < height ? width : height;
        int closure = shorter / 3;
        uint32_t elapsed_ms = tip.time_ms - gesture->points[index].time_ms;
        if (shorter >= 42 && width <= 2 * height && height <= 2 * width &&
            x * x + y * y <= closure * closure && abs(twice_area) >= 1.15f * width * height &&
            length <= 2.2f * (width + height) && FastEnough(length, elapsed_ms, CIRCLE_PX_PER_S))
            return TOUCH_CIRCLE;

        /* Прямой ход после фигуры длиннее, пологая дуга круга сохраняет спираль */
        int span = abs(y);
        bool vertical = width <= span / 2;
        if (!vertical) {
            span = abs(x);
            bool menu_direction = x < 0 && !gesture->expressed && !released;
            if (height > span / 2 || menu_direction)
                span = 0;
        }
        if (offset >= 2 && span >= (detailed ? 90 : STROKE_PX) && largest_step <= span * 0.8f &&
            length <= span * 1.2f &&
            FastEnough(span, elapsed_ms, STROKE_PX_PER_S) && (!detailed || abs(twice_area) <= 4 * span))
            stroke = true;

        /* Щекотке соответствуют короткие ходы в узкой полосе под любым углом */
        if (width > 86 || height > 86)
            continue;
        if (!direction) {
            int distance_sq = x * x + y * y;
            if (distance_sq < 14 * 14)
                continue;
            extreme = sqrtf((float)distance_sq);
            axis_x = x / extreme;
            axis_y = y / extreme;
            direction = 1;
        }
        float cross = y * axis_x - x * axis_y;
        min_cross = fminf(min_cross, cross);
        max_cross = fmaxf(max_cross, cross);
        float position = x * axis_x + y * axis_y;
        float delta = (position - extreme) * direction;
        if (delta > 0)
            extreme = position;
        else if (delta <= -14) {
            ++reversals;
            direction = -direction;
            extreme = position;
        }
        if (length >= 78 && reversals >= 3 && max_cross - min_cross <= 18 &&
            FastEnough(length, elapsed_ms, SCRATCH_PX_PER_S))
            return TOUCH_SCRATCH;
    }
    return stroke ? TOUCH_STROKE : TOUCH_NONE;
}

void Gesture_Reset(TouchGesture_t *gesture, bool finger_down)
{
    gesture->down = false;
    gesture->blocked = finger_down;
    gesture->skip_click = true;
    gesture->tap_ms = 0;
}

/* Навигация использует прямой ход, мимика доступна только на лице */
TouchAction_t Gesture_Sample(TouchGesture_t *gesture, bool face, bool down, int x, int y, EyeHit_t eye, int64_t now_ms)
{
    if (gesture->blocked || (gesture->down && gesture->face != face)) {
        Gesture_Reset(gesture, down);
        return TOUCH_NONE;
    }
    if (down && !gesture->down) {
        gesture->down = true;
        gesture->face = face;
        gesture->skip_click = false;
        gesture->first_eye = eye;
        gesture->start_ms = now_ms;
        gesture->at_last_ms = (uint32_t)now_ms;
        gesture->active = TOUCH_NONE;
        gesture->origin_x = x;
        gesture->origin_y = y;
        gesture->cross_travel = 0;
        gesture->travel = 0;
        gesture->slow_travel = 0;
        gesture->shifted = false;
        gesture->expressed = false;
        BeginFigure(gesture, x, y, (uint32_t)now_ms);
    }
    if (!gesture->down)
        return TOUCH_NONE;

    TracePoint_t last = gesture->points[gesture->newest];
    int step_x = x - last.x, step_y = y - last.y;
    int step_sq = step_x * step_x + step_y * step_y;
    bool advanced = step_sq >= 36;
    if (step_sq <= 1)
        gesture->at_last_ms = (uint32_t)now_ms;
    if (advanced) {
        /* Неподвижная пауза перед новым взмахом не входит в его длительность */
        uint32_t departure_ms = last.time_ms;
        if ((uint32_t)now_ms - last.time_ms >= 220) {
            departure_ms = gesture->at_last_ms;
            BeginFigure(gesture, last.x, last.y, departure_ms);
        }
        float step = sqrtf((float)step_sq);
        uint32_t elapsed_ms = (uint32_t)now_ms - departure_ms;
        if (FastEnough(step, elapsed_ms, TRACK_PX_PER_S))
            gesture->slow_travel = 0;
        else
            gesture->slow_travel += step;
        gesture->at_last_ms = (uint32_t)now_ms;
        gesture->travel += step;
        gesture->newest = (gesture->newest + 1) % TRACE_POINTS;
        gesture->points[gesture->newest] = (TracePoint_t){ .x = x, .y = y, .time_ms = (uint32_t)now_ms, .step = step };
        if (gesture->count < TRACE_POINTS)
            ++gesture->count;
    }

    int dx = x - gesture->origin_x, dy = y - gesture->origin_y;
    if (dx * dx + dy * dy >= 36)
        gesture->shifted = true;
    if (abs(dy) > gesture->cross_travel)
        gesture->cross_travel = abs(dy);
    if (abs(dx) > 12 || gesture->cross_travel > 12) {
        gesture->skip_click = true;
        gesture->tap_ms = 0;
    }
    gesture->down = down;
    bool held = now_ms - gesture->start_ms >= TOUCH_HOLD_MS;
    if (!down) {
        int forward = face ? dx : -dx;
        if (!gesture->expressed && gesture->count >= 3 && forward >= MENU_SWIPE_PX &&
            FastEnough(forward, (uint32_t)(now_ms - gesture->start_ms), NAV_PX_PER_S) &&
            gesture->cross_travel * 4 <= forward && gesture->travel <= 1.16f * forward)
            return TOUCH_SWIPE;
        if (!face || gesture->expressed || now_ms - gesture->start_ms >= TOUCH_SETTLE_MS)
            return TOUCH_NONE;
        if (gesture->shifted)
            return Figure(gesture, true) == TOUCH_STROKE && (uint32_t)now_ms - gesture->points[gesture->newest].time_ms < 100 ?
                TOUCH_STROKE : TOUCH_NONE;
    }
    else {
        if (!face)
            return TOUCH_NONE;
        TouchAction_t action = advanced ? Figure(gesture, false) : TOUCH_NONE;
        if (action == TOUCH_CIRCLE || action == TOUCH_SCRATCH)
            BeginFigure(gesture, x, y, (uint32_t)now_ms);
        if (held && !gesture->shifted && !gesture->expressed)
            action = TOUCH_HOLD;
        /* Спокойный ход после явного жеста возвращает слежение за тем же пальцем */
        if (advanced && gesture->slow_travel >= 24 && gesture->active != TOUCH_TRACK && action == TOUCH_NONE) {
            gesture->active = TOUCH_TRACK;
            BeginFigure(gesture, x, y, (uint32_t)now_ms);
            return TOUCH_TRACK;
        }
        if (action == TOUCH_NONE || action == gesture->active)
            return TOUCH_NONE;
        gesture->expressed = true;
        gesture->active = action;
        gesture->tap_ms = 0;
        return action;
    }
    if (gesture->first_eye != EYE_OUTSIDE) {
        gesture->tap_ms = 0;
        return gesture->first_eye == EYE_LEFT ? TOUCH_WINK_LEFT : TOUCH_WINK_RIGHT;
    }
    if (gesture->tap_ms && now_ms - gesture->tap_ms < 350 &&
        abs(x - gesture->tap_x) <= 22 && abs(y - gesture->tap_y) <= 22) {
        gesture->tap_ms = 0;
        return TOUCH_DOUBLE;
    }
    gesture->tap_ms = now_ms;
    gesture->tap_x = x;
    gesture->tap_y = y;
    return TOUCH_TAP;
}
