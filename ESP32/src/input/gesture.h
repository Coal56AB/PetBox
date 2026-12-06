#pragma once

#include <stdbool.h>
#include <stdint.h>

enum { TOUCH_SETTLE_MS = 550, TOUCH_HOLD_MS = 750, TOUCH_MOTION_IDLE_MS = 350,
    TOUCH_DOUBLE_MS = 350,
    TAP_BURST_COUNT = 3, TAP_BURST_INTERVAL_MS = 300,
    TAP_BURST_KEEP_MS = 420, STROKE_PX = 72,
    STROKE_PX_PER_S = 520, CIRCLE_PX_PER_S = 420, SCRATCH_PX_PER_S = 350, TRACK_PX_PER_S = 320, NAV_PX_PER_S = 210, MENU_SWIPE_PX = 150, TRACE_POINTS = 160 };
typedef struct {
    int16_t x, y;             // Положение пальца, пиксели
    uint32_t time_ms;         // Время отсчета, мс
    float step;               // Путь от предыдущего отсчета, пиксели
} TracePoint_t;

typedef enum { TOUCH_NONE, TOUCH_SWIPE_RIGHT, TOUCH_SWIPE_LEFT, TOUCH_TAP, TOUCH_DOUBLE, TOUCH_HOLD, TOUCH_STROKE,
    TOUCH_WINK_LEFT, TOUCH_WINK_RIGHT, TOUCH_CIRCLE, TOUCH_SCRATCH, TOUCH_TRACK, TOUCH_TAP_BURST } TouchAction_t;
typedef enum { EYE_OUTSIDE, EYE_LEFT, EYE_RIGHT } EyeHit_t;
typedef struct {
    TracePoint_t points[TRACE_POINTS]; // По циклическому индексу отсчета
    unsigned newest, count;   // Индекс последней точки и число доступных точек
    bool down, face;          // Активный контакт и его исходный экран
    bool blocked, skip_click; // Ожидание отпускания и подавление клика кнопки
    bool shifted, expressed;  // Палец вышел из зоны удержания, в контакте уже была эмоция
    float pace_travel;        // Путь в окне оценки темпа, пиксели
    uint32_t pace_ms;         // Время движения в этом окне, мс
    TouchAction_t active;     // Последняя реакция текущего контакта
    int origin_x, origin_y;   // Начало всего контакта, пиксели
    int cross_travel;         // Наибольшее вертикальное отклонение от начала, пиксели
    uint32_t travel_ms;       // Суммарная длительность хода без длительных неподвижных пауз, мс
    unsigned steps;           // Число принятых шагов за контакт
    float travel;             // Полный путь пальца, пиксели
    uint32_t at_last_ms;      // Последний отсчет на месте последней принятой точки, мс
    EyeHit_t first_eye;       // Глаз под пальцем при первом отсчете
    int64_t start_ms;         // Время касания, мс
    int64_t tap_ms;           // Время первого короткого касания в текущей области, мс
    unsigned burst_count;     // Число быстрых касаний подряд до порога смеха
    int64_t burst_ms;         // Время последнего отпускания в серии, мс
    int tap_x, tap_y;         // Место первого касания, пиксели
} TouchGesture_t;

/* Новый экран принимает ввод со свежего контакта */
void Gesture_Reset(TouchGesture_t *gesture, bool finger_down);
/* Кнопки страниц и лицо используют общий контакт с одним владельцем */
TouchAction_t Gesture_Sample(TouchGesture_t *gesture, bool face, bool down, int x, int y, EyeHit_t eye, int64_t now_ms);
/* Диалог отдает горизонтальное движение мимике. */
TouchAction_t Gesture_SampleDialogue(TouchGesture_t *gesture, bool down, int x, int y, EyeHit_t eye, int64_t now_ms);

/* Средняя путевая скорость замера, пиксели/с. Короткий или неподвижный контакт дает 0 */
uint16_t Gesture_MeasuredSpeed(const TouchGesture_t *gesture);
/* Скорость по вертикали перед отпусканием, пиксели/с. Пауза даёт ноль. */
int Gesture_ReleaseSpeedY(const TouchGesture_t *gesture, uint32_t now_ms, uint32_t window_ms);
