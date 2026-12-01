#pragma once

typedef enum { BAT_UNKNOWN, BAT_USB_ONLY, BAT_CONNECTED } BatteryMode_t;

typedef struct {
    BatteryMode_t mode;       // Устойчивое состояние цепи BAT_OUT
    BatteryMode_t candidate;  // Состояние очередного измерения
    int filtered_mv;          // Сглаженное напряжение подключенной батареи, мВ
    int percent;              // Оценка заряда, 0-100, при отсутствии данных -1
} Battery_t;

/* Обновляет оценку по калиброванному BAT_OUT, мВ, при ошибке АЦП значение -1 */
void Battery_Update(Battery_t *battery, int mv);
