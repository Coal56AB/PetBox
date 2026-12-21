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

/* Для активной эмоции порог возврата вдвое ниже входного. Разворот сам по себе ее не гасит */
static bool SlowMotion(TouchGesture_t *gesture, float step, uint32_t elapsed_ms)
{
    unsigned onset = 0;
    if (gesture->active == TOUCH_STROKE)
        onset = STROKE_PX_PER_S;
    else if (gesture->active == TOUCH_SCRATCH)
        onset = SCRATCH_PX_PER_S;
    else if (gesture->active == TOUCH_CIRCLE)
        onset = CIRCLE_PX_PER_S;

    if (!onset) {
        if (FastEnough(step, elapsed_ms, TRACK_PX_PER_S))
            gesture->pace_travel = 0;
        else
            gesture->pace_travel += step;
        return gesture->pace_travel >= 24;
    }

    gesture->pace_travel += step;
    gesture->pace_ms += elapsed_ms;
    /* В середине плавного разворота скорость на короткое время падает почти до нуля. */
    unsigned window_ms = gesture->active == TOUCH_STROKE ? 600 : 320;
    if (gesture->pace_ms < window_ms || gesture->pace_travel < 30)
        return false;

    bool slow = !FastEnough(gesture->pace_travel, gesture->pace_ms, onset / 2);
    gesture->pace_travel = 0;
    gesture->pace_ms = 0;
    return slow;
}

/* Главная ось недавних точек сглаживает боковой разброс пальца на развороте */
static void ScratchAxis(const TouchGesture_t *gesture, float *axis_x, float *axis_y)
{
    unsigned index = gesture->newest;
    TracePoint_t tip = gesture->points[index];
    int sum_x = 0, sum_y = 0, sum_xx = 0, sum_xy = 0, sum_yy = 0;
    int count = 1;
    float length = 0;
    while ((unsigned)count < gesture->count && length < 120) {
        length += gesture->points[index].step;
        index = index ? index - 1 : TRACE_POINTS - 1;
        int x = gesture->points[index].x - tip.x;
        int y = gesture->points[index].y - tip.y;
        sum_x += x;
        sum_y += y;
        sum_xx += x * x;
        sum_xy += x * y;
        sum_yy += y * y;
        ++count;
    }

    /* Собственный вектор матрицы разброса задает продольную ось в любых координатах */
    float difference = count * (sum_xx - sum_yy) - sum_x * sum_x + sum_y * sum_y;
    float cross = 2 * (count * sum_xy - sum_x * sum_y);
    float radius = sqrtf(difference * difference + cross * cross);
    float x = difference >= 0 ? radius + difference : cross;
    float y = difference >= 0 ? cross : radius - difference;
    float norm = sqrtf(x * x + y * y);
    *axis_x = norm > 0 ? x / norm : 0;
    *axis_y = norm > 0 ? y / norm : 0;
}

/* Каждый суффикс заканчивается под пальцем. Предыдущий жест не входит в новую фигуру */
static TouchAction_t Figure(const TouchGesture_t *gesture, bool reserve_swipe)
{
    unsigned index = gesture->newest;
    TracePoint_t tip = gesture->points[index];
    int min_x = 0, max_x = 0, min_y = 0, max_y = 0, twice_area = 0;
    int x = 0, y = 0, reversals = 0, direction = 0;
    float length = 0, axis_x = 0, axis_y = 0, extreme = 0, min_cross = 0, max_cross = 0;
    float largest_step = 0, min_position = 0, max_position = 0;
    uint32_t first_turn_ms = 0;
    bool stroke = false;
    bool detailed = gesture->active == TOUCH_CIRCLE || gesture->active == TOUCH_SCRATCH;
    int horizontal = abs(tip.x - gesture->origin_x);
    bool navigation = reserve_swipe && !gesture->expressed && gesture->cross_travel * 2 <= horizontal &&
        gesture->travel <= horizontal * 1.16f + 6;
    ScratchAxis(gesture, &axis_x, &axis_y);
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
        bool menu_direction = navigation && height * 2 <= abs(x);
        int distance_sq = x * x + y * y;
        int threshold = detailed ? 90 : STROKE_PX;
        // Медленное поглаживание не вытесняет уже распознанный круг или щекотку.
        unsigned stroke_speed = detailed ? STROKE_CHANGE_PX_PER_S : STROKE_PX_PER_S;
        if (!menu_direction && offset >= 2 && distance_sq >= threshold * threshold) {
            float span = sqrtf((float)distance_sq);
            bool left_tickle = gesture->active != TOUCH_SCRATCH || elapsed_ms >= 180 || span >= 185;
            if (left_tickle && largest_step <= span * 0.8f && length <= span * 1.2f &&
                FastEnough(span, elapsed_ms, stroke_speed) && (!detailed || abs(twice_area) <= 4 * span))
                stroke = true;
        }

        /* Щекотке соответствуют короткие ходы в узкой полосе под любым углом */
        float cross = y * axis_x - x * axis_y;
        min_cross = fminf(min_cross, cross);
        max_cross = fmaxf(max_cross, cross);
        float position = x * axis_x + y * axis_y;
        min_position = fminf(min_position, position);
        max_position = fmaxf(max_position, position);
        float excursion = max_position - min_position;
        if (excursion > 180)
            continue;
        if (!direction) {
            if (fabsf(position) < 14)
                continue;
            direction = position > 0 ? 1 : -1;
            extreme = position;
        }
        float delta = (position - extreme) * direction;
        if (delta > 0)
            extreme = position;
        else if (delta <= -14) {
            if (!reversals)
                first_turn_ms = gesture->points[index].time_ms;
            ++reversals;
            direction = -direction;
            extreme = position;
        }
        if (length >= 78 && reversals >= 3 && FastEnough(length, elapsed_ms, SCRATCH_PX_PER_S)) {
            float drift = max_cross - min_cross;
            bool compact = excursion <= 92 && drift <= 18;
            /* При размашистой щекотке решает ритм трех соседних разворотов */
            bool rhythmic = first_turn_ms - gesture->points[index].time_ms <= 270 && drift <= 32;
            if (compact || rhythmic)
                return TOUCH_SCRATCH;
        }
    }
    return stroke ? TOUCH_STROKE : TOUCH_NONE;
}

void Gesture_Reset(TouchGesture_t *gesture, bool finger_down)
{
    gesture->burst_count = 0;
    gesture->down = false;
    gesture->blocked = finger_down;
    gesture->skip_click = true;
    gesture->tap_ms = 0;
}

/* Навигация использует прямой ход, мимика доступна только на лице */
TouchAction_t Gesture_Sample(TouchGesture_t *gesture, bool face,
    bool down, int x, int y, EyeHit_t eye, int64_t now_ms)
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
        gesture->travel_ms = 0;
        gesture->steps = 0;
        gesture->pace_travel = 0;
        gesture->pace_ms = 0;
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
    bool slowed = false;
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
        if (face && down)
            slowed = SlowMotion(gesture, step, elapsed_ms);
        gesture->at_last_ms = (uint32_t)now_ms;
        gesture->travel += step;
        gesture->travel_ms += elapsed_ms;
        ++gesture->steps;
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
        if (!face || gesture->shifted || now_ms - gesture->start_ms >= TAP_BURST_INTERVAL_MS)
            gesture->burst_count = 0;

        int forward = abs(dx);
        if (!gesture->expressed && gesture->count >= 3 && forward >= MENU_SWIPE_PX &&
            FastEnough(forward, (uint32_t)(now_ms - gesture->start_ms), NAV_PX_PER_S) &&
            gesture->cross_travel * 4 <= forward && gesture->travel <= 1.16f * forward)
            return dx > 0 ? TOUCH_SWIPE_RIGHT : TOUCH_SWIPE_LEFT;
        if (!face || gesture->expressed || now_ms - gesture->start_ms >= TOUCH_SETTLE_MS)
            return TOUCH_NONE;
        if (gesture->shifted)
            return Figure(gesture, false) == TOUCH_STROKE && (uint32_t)now_ms - gesture->points[gesture->newest].time_ms < 100 ?
                TOUCH_STROKE : TOUCH_NONE;
    }
    else {
        if (!face)
            return TOUCH_NONE;
        TouchAction_t action = advanced ? Figure(gesture, true) : TOUCH_NONE;
        if (action == TOUCH_CIRCLE || action == TOUCH_SCRATCH)
            BeginFigure(gesture, x, y, (uint32_t)now_ms);
        if (held && !gesture->shifted && !gesture->expressed)
            action = TOUCH_HOLD;
        /* Долгая остановка завершает эмоцию, при поглаживании палец успевает развернуться. */
        uint32_t idle_ms = (uint32_t)now_ms - last.time_ms;
        bool paused = !advanced && ((gesture->active == TOUCH_SCRATCH && idle_ms >= TOUCH_MOTION_IDLE_MS) ||
            (gesture->active == TOUCH_STROKE && idle_ms >= TOUCH_STROKE_IDLE_MS));
        if ((slowed || paused) && gesture->active != TOUCH_TRACK && action == TOUCH_NONE) {
            gesture->active = TOUCH_TRACK;
            BeginFigure(gesture, x, y, (uint32_t)now_ms);
            return TOUCH_TRACK;
        }
        if (action == TOUCH_NONE || action == gesture->active)
            return TOUCH_NONE;
        gesture->expressed = true;
        gesture->active = action;
        gesture->pace_travel = 0;
        gesture->pace_ms = 0;
        gesture->tap_ms = 0;
        return action;
    }
    /* Серия объединяет отдельные короткие касания в разных местах лица, включая глаза */
    if (now_ms - gesture->start_ms < TAP_BURST_INTERVAL_MS) {
        int gap_ms = gesture->burst_count == TAP_BURST_COUNT ? TAP_BURST_KEEP_MS : TAP_BURST_INTERVAL_MS;
        if (now_ms - gesture->burst_ms > gap_ms)
            gesture->burst_count = 0;
        gesture->burst_ms = now_ms;
        if (gesture->burst_count < TAP_BURST_COUNT)
            ++gesture->burst_count;
        if (gesture->burst_count == TAP_BURST_COUNT) {
            gesture->tap_ms = 0;
            return TOUCH_TAP_BURST;
        }
    }

    if (gesture->first_eye != EYE_OUTSIDE) {
        gesture->tap_ms = 0;
        return gesture->first_eye == EYE_LEFT ? TOUCH_WINK_LEFT : TOUCH_WINK_RIGHT;
    }
    if (gesture->tap_ms && now_ms - gesture->tap_ms < TOUCH_DOUBLE_MS &&
        abs(x - gesture->tap_x) <= 22 && abs(y - gesture->tap_y) <= 22) {
        gesture->tap_ms = 0;
        return TOUCH_DOUBLE;
    }
    gesture->tap_ms = now_ms;
    gesture->tap_x = x;
    gesture->tap_y = y;
    return TOUCH_TAP;
}

int Gesture_ReleaseSpeedY(const TouchGesture_t *gesture, uint32_t now_ms, uint32_t window_ms)
{
    TracePoint_t last = gesture->points[gesture->newest];
    if (now_ms - last.time_ms >= window_ms)
        return 0;
    for (unsigned offset = 1; offset < gesture->count; ++offset) {
        unsigned index = (gesture->newest + TRACE_POINTS - offset) % TRACE_POINTS;
        TracePoint_t earlier = gesture->points[index];
        uint32_t elapsed = last.time_ms - earlier.time_ms;
        if (elapsed < window_ms / 2 && offset + 1 < gesture->count)
            continue;
        return elapsed && elapsed <= 2 * window_ms ? (last.y - earlier.y) * 1000 / (int)elapsed : 0;
    }
    return 0;
}

uint16_t Gesture_MeasuredSpeed(const TouchGesture_t *gesture)
{
    if (gesture->steps < 3 || gesture->travel < 36 || gesture->travel_ms < 60)
        return 0;
    float speed = 1000.0f * gesture->travel / gesture->travel_ms;
    return (uint16_t)fminf(speed + 0.5f, UINT16_MAX);
}
