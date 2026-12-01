#pragma once

#include "board.h"
#include "button.h"
#include "battery.h"

typedef enum { SET_LIGHT, SET_VOLUME, SET_SOUNDS, SET_SENSE, SET_SLEEP, SET_COUNT } Setting_t;
typedef struct {
    uint8_t version;            // Версия формата NVS
    uint8_t values[SET_COUNT];  // Значение параметра по номеру Setting_t
} Settings_t;

typedef struct {
    struct tm date;         // Последняя достоверная дата RTC
    bool clock_valid;       // Достоверность даты
    Battery_t battery;      // Состояние питания и оценка заряда
    int battery_mv;         // Напряжение BAT_OUT, мВ, при ошибке -1
    float chip_c;           // Температура кристалла, градусы C
    int clock_result;       // Результат записи RTC, 0 до первого запроса
    bool storage_error;     // Ошибка сохранения параметров
} Sensors_t;

/* Восстанавливает сохраненные настройки до старта рабочих задач */
void Services_LoadSettings(Settings_t *settings);
/* Готовит опрос кнопки и периферии */
bool Services_Init(Board_t *board);
/* Возвращает очередной распознанный жест BOOT */
ButtonEvent_t Services_Button(void);
/* Передает завершающее значение всей группы параметров в NVS */
void Services_Save(const Settings_t *settings);
/* Передает календарь задаче шины */
bool Services_SetClock(struct tm date);
/* Выдает снимок измерений без обращения к I2C */
void Services_Read(Sensors_t *sensors);
/* Готовит последний отсчет сенсора для задачи графики */
bool Services_Touch(int *x, int *y);
/* Возвращает верхнюю границу параметра */
unsigned Setting_Max(Setting_t setting);
/* Возвращает нижнюю границу параметра */
unsigned Setting_Min(Setting_t setting);
