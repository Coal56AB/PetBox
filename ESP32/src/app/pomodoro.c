#include "pomodoro.h"

void Pomodoro_Init(Pomodoro_t *pomodoro)
{
    *pomodoro = (Pomodoro_t){
        .minutes = { [POMODORO_WORK] = 25, [POMODORO_SHORT_BREAK] = 5, [POMODORO_LONG_BREAK] = 15 }
    };
    Pomodoro_Reset(pomodoro);
}

bool Pomodoro_SetDuration(Pomodoro_t *pomodoro, PomodoroPhase_t phase, unsigned minutes)
{
    if (pomodoro->state != POMODORO_READY || (unsigned)phase >= POMODORO_PHASE_COUNT ||
        minutes < POMODORO_MIN_MINUTES || minutes > POMODORO_MAX_MINUTES)
        return false;
    pomodoro->minutes[phase] = minutes;
    return true;
}

int64_t Pomodoro_Remaining(const Pomodoro_t *pomodoro, int64_t now_ms)
{
    if (pomodoro->state == POMODORO_READY)
        return pomodoro->minutes[pomodoro->phase] * 60000LL;
    if (pomodoro->state == POMODORO_PAUSED)
        return pomodoro->left_ms;
    return now_ms < pomodoro->deadline_ms ? pomodoro->deadline_ms - now_ms : 0;
}

bool Pomodoro_Update(Pomodoro_t *pomodoro, int64_t now_ms)
{
    if (pomodoro->state != POMODORO_RUNNING || now_ms < pomodoro->deadline_ms)
        return false;

    /* После четвертого рабочего интервала готов длинный перерыв */
    if (pomodoro->phase == POMODORO_WORK) {
        ++pomodoro->work_done;
        pomodoro->phase = pomodoro->work_done == POMODORO_WORK_COUNT ? POMODORO_LONG_BREAK : POMODORO_SHORT_BREAK;
        pomodoro->state = POMODORO_READY;
    }
    else if (pomodoro->phase == POMODORO_LONG_BREAK)
        Pomodoro_Reset(pomodoro);
    else {
        pomodoro->phase = POMODORO_WORK;
        pomodoro->state = POMODORO_READY;
    }
    return true;
}

bool Pomodoro_Toggle(Pomodoro_t *pomodoro, int64_t now_ms)
{
    /* Нажатие на границе срока завершает текущий интервал один раз */
    if (Pomodoro_Update(pomodoro, now_ms))
        return true;
    if (pomodoro->state == POMODORO_RUNNING) {
        pomodoro->left_ms = Pomodoro_Remaining(pomodoro, now_ms);
        pomodoro->state = POMODORO_PAUSED;
    }
    else {
        pomodoro->deadline_ms = now_ms + Pomodoro_Remaining(pomodoro, now_ms);
        pomodoro->state = POMODORO_RUNNING;
    }
    return false;
}

void Pomodoro_Reset(Pomodoro_t *pomodoro)
{
    pomodoro->phase = POMODORO_WORK;
    pomodoro->state = POMODORO_READY;
    pomodoro->work_done = 0;
    pomodoro->deadline_ms = 0;
    pomodoro->left_ms = 0;
}
