#pragma once

#include <stdbool.h>
#include <stdint.h>

typedef struct {
    int64_t elapsed_ms; // Накопленное время до последнего пуска, мс
    int64_t started_ms; // Монотонная отметка последнего пуска, мс
    bool running;      // Секундомер отсчитывает время
} Stopwatch_t;

/* Добавляет текущий отрезок к накопленному времени */
int64_t Stopwatch_Elapsed(const Stopwatch_t *stopwatch, int64_t now_ms);
/* Запускает отсчет или сохраняет пройденное время */
void Stopwatch_Toggle(Stopwatch_t *stopwatch, int64_t now_ms);
/* Останавливает отсчет и обнуляет показания */
void Stopwatch_Reset(Stopwatch_t *stopwatch);
