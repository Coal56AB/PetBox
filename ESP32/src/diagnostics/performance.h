#pragma once

#include <stdbool.h>
#include "lvgl.h"

/* Начинает или завершает окно измерений */
void Performance_Enable(bool enabled);
/* Отмечает начало обработки непустого обновления */
void Performance_Start(lv_disp_drv_t *display);
/* Начинает передачу полосы, последний признак относится ко всему обновлению */
void Performance_Flush(bool last);
/* Завершает учет постановки транзакций текущей полосы */
void Performance_Queued(void);
/* Отмечает ожидание занятого буфера */
void Performance_Wait(bool begin);
/* Учитывает завершение передачи в прерывании */
void Performance_Done(void);
/* Исключает неуспешную передачу из статистики кадров */
void Performance_Failed(void);
/* Публикует секундный срез в штатный монитор порта */
void Performance_Report(void);
