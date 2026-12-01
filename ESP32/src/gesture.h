#pragma once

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

void Trace_Begin(Trace_t *trace, int x, int y);
TraceKind_t Trace_Move(Trace_t *trace, int x, int y);
