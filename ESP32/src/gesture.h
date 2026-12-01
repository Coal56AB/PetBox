#pragma once

#include <stdbool.h>
#include <stdint.h>

typedef enum { TRACE_NONE, TRACE_CIRCLE, TRACE_SCRATCH } TraceKind_t;
typedef struct {
    int start_x, start_y;  // Начало контакта, пиксели
    int last_x, last_y;    // Последняя принятая точка, пиксели
    int min_x, max_x;      // Горизонтальные границы, пиксели
    int min_y, max_y;      // Вертикальные границы, пиксели
    float length;          // Длина траектории, пиксели
    float twice_area;      // Удвоенная ориентированная площадь, квадратные пиксели
    float axis_x, axis_y;  // Единичное направление первого хода
    int extreme;           // Край хода вдоль оси, пиксели
    int direction;         // Направление движения по оси
    unsigned reversals;    // Число ходов с переменой направления
    int cross_min, cross_max; // Границы поперечного ухода, пиксели
    TraceKind_t kind;      // Единственное событие текущего контакта
} Trace_t;

typedef enum { TOUCH_NONE, TOUCH_SWIPE, TOUCH_TAP, TOUCH_DOUBLE, TOUCH_HOLD, TOUCH_STROKE,
    TOUCH_WINK_LEFT, TOUCH_WINK_RIGHT, TOUCH_CIRCLE, TOUCH_SCRATCH } TouchAction_t;
typedef enum { EYE_OUTSIDE, EYE_LEFT, EYE_RIGHT } EyeHit_t;
typedef struct {
    Trace_t path;             // Геометрия текущего контакта
    bool down, face;          // Активный контакт и его исходный экран
    bool blocked, skip_click; // Ожидание отпускания и подавление клика кнопки
    EyeHit_t first_eye;       // Глаз под пальцем при первом отсчете
    int64_t start_ms;         // Время касания, мс
    int64_t tap_ms;           // Время первого короткого касания вне глаз, мс
    int tap_x, tap_y;         // Место первого касания, пиксели
} TouchGesture_t;

/* Новый экран принимает ввод со свежего контакта */
void Gesture_Reset(TouchGesture_t *gesture, bool finger_down);
/* Кнопки страниц и лицо используют общий контакт с одним владельцем */
TouchAction_t Gesture_Sample(TouchGesture_t *gesture, bool face, bool down, int x, int y, EyeHit_t eye, int64_t now_ms);
