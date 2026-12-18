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

#ifdef PETBOX_AUDIO_DIAG
typedef struct {
    unsigned frames;        // Число полностью переданных кадров
    unsigned elapsed_us;    // Между первым и последним кадром, мкс
    unsigned max_gap_us;    // Наибольший интервал окончания двух кадров, мкс
    unsigned motion_frames; // Число кадров непосредственно во время перехода
    unsigned motion_elapsed_us; // Интервал между первым и последним кадром перехода, мкс
    unsigned motion_max_gap_us; // Наибольший интервал кадров перехода, мкс
} PerformanceSpan_t;

/* Выделяет одну серию из потока штатного счётчика DMA. */
void Performance_ProbeBegin(void);
PerformanceSpan_t Performance_ProbeEnd(void);
/* Задача графики отмечает границы движения экрана. */
void Performance_ProbeMotion(bool active);
#endif
