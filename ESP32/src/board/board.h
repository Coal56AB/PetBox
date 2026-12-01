#pragma once

#include <stdbool.h>
#include <time.h>
#include "driver/i2c_master.h"
#include "esp_err.h"

typedef struct {
    i2c_master_bus_handle_t bus;     // Общая шина штатных устройств
    i2c_master_dev_handle_t touch;   // Сенсор CST816
    i2c_master_dev_handle_t rtc;     // Часы PCF85063
} Board_t;

/* Готовит шину, сброс периферии и измерители */
esp_err_t Board_Init(Board_t *board);
/* Подключает файловую систему карты в /sd */
bool Board_MountCard(void);
/* Возвращает дату при достоверных показаниях RTC */
bool Board_ReadClock(const Board_t *board, struct tm *date);
/* Записывает согласованные дату, время и день недели */
bool Board_SetClock(const Board_t *board, struct tm date);
/* Возвращает месяц в днях с учетом високосного года */
int Board_MonthDays(int year, int month);
/* Возвращает напряжение BAT_OUT, мВ, при ошибке возвращает -1 */
int Board_BatteryMv(void);
/* Возвращает температуру кристалла в градусах C или NAN */
float Board_ChipTemperature(void);
