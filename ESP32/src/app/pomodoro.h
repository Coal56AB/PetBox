#pragma once

#include <stdbool.h>
#include <stdint.h>

enum { POMODORO_MIN_MINUTES = 1, POMODORO_MAX_MINUTES = 180, POMODORO_WORK_COUNT = 4 };

typedef enum {
    POMODORO_WORK, POMODORO_SHORT_BREAK, POMODORO_LONG_BREAK, POMODORO_PHASE_COUNT
} PomodoroPhase_t;

typedef enum { POMODORO_READY, POMODORO_RUNNING, POMODORO_PAUSED } PomodoroState_t;

typedef struct {
    unsigned minutes[POMODORO_PHASE_COUNT]; // Длительность по типу интервала, мин
    PomodoroPhase_t phase;                   // Текущий тип интервала
    PomodoroState_t state;                   // Готовность, отсчет или пауза
    unsigned work_done;                      // Завершенные рабочие интервалы в серии
    int64_t deadline_ms;                      // Монотонный срок окончания, мс
    int64_t left_ms;                          // Остаток на паузе, мс
} Pomodoro_t;

/* Устанавливает длительности по умолчанию и начинает новую серию */
void Pomodoro_Init(Pomodoro_t *pomodoro);
/* Меняет длительность выбранного типа перед пуском */
bool Pomodoro_SetDuration(Pomodoro_t *pomodoro, PomodoroPhase_t phase, unsigned minutes);
/* Возвращает остаток текущего интервала, мс */
int64_t Pomodoro_Remaining(const Pomodoro_t *pomodoro, int64_t now_ms);
/* Запускает, приостанавливает или продолжает отсчет. Возвращает признак завершения */
bool Pomodoro_Toggle(Pomodoro_t *pomodoro, int64_t now_ms);
/* Завершает интервал один раз и готовит следующий */
bool Pomodoro_Update(Pomodoro_t *pomodoro, int64_t now_ms);
/* Останавливает отсчет и начинает новую серию с прежними длительностями */
void Pomodoro_Reset(Pomodoro_t *pomodoro);
