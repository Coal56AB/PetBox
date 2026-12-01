#pragma once

typedef enum { BAT_UNKNOWN, BAT_USB_ONLY, BAT_CONNECTED } BatteryMode_t;

typedef struct {
    BatteryMode_t mode;       // Устойчивое состояние цепи BAT_OUT
    BatteryMode_t candidate;  // Состояние очередного измерения
    int filtered_mv;          // Сглаженное напряжение подключенной батареи, мВ
    int filter_q8;            // Напряжение фильтра, мВ в формате Q8
    int previous_mv, older_mv; // Предыдущие два отсчета BAT_OUT, мВ
    int empty_mv, full_mv;    // Последние границы расчета, мВ
    int percent;              // Оценка заряда, 0-100, при отсутствии данных -1
} Battery_t;

/* Обновляет оценку по калиброванному BAT_OUT, мВ, при ошибке АЦП значение -1 */
void Battery_Update(Battery_t *battery, int mv, int empty_mv, int full_mv);
