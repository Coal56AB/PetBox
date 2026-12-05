#pragma once

#include "board/board.h"
#include "input/button.h"
#include "battery.h"

#include "app/settings.h"

typedef struct {
    struct tm date;         // Последняя достоверная дата RTC
    bool clock_valid;       // Достоверность даты
    Battery_t battery;      // Состояние питания и оценка заряда
    int battery_mv;         // Напряжение BAT_OUT, мВ, при ошибке -1
    float chip_c;           // Температура кристалла, градусы C
    int clock_result;       // Результат записи RTC, 0 до первого запроса
    uint32_t settings_write; // Номер последней завершенной записи настроек
    bool storage_error;     // Ошибка сохранения параметров
    uint32_t restore_failed; // Номер последнего неудачного восстановления настроек
} Sensors_t;

/* Восстанавливает сохраненные настройки до старта рабочих задач */
bool Services_LoadSettings(Settings_t *settings);
/* Сообщает о первом знакомстве в подарочной сборке после чтения NVS. */
bool Services_WelcomePending(void);
/* Отмечает завершение или пропуск знакомства, запись выполняет задача периферии. */
void Services_FinishWelcome(bool restart);
/* Готовит опрос кнопки и периферии */
bool Services_Init(Board_t *board);
/* Возвращает очередной распознанный жест BOOT */
ButtonEvent_t Services_Button(void);
/* Передает завершающее значение всей группы параметров в NVS */
uint32_t Services_Save(const Settings_t *settings);
/* Передает подтвержденную копию для записи и перезапуска после успеха. */
bool Services_RestoreAndRestart(const Settings_t *settings, uint32_t request);
/* Передает календарь задаче шины */
bool Services_SetClock(struct tm date);
/* Выдает снимок измерений без обращения к I2C */
void Services_Read(Sensors_t *sensors);
/* Готовит последний отсчет сенсора для задачи графики */
bool Services_Touch(int *x, int *y, uint32_t *contact);
/* Сопоставляет монотонное время звукового блока с фронтом касания или BOOT */
bool Services_PressNear(uint32_t sample_ms);
