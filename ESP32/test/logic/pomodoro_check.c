#include "app/pomodoro.h"

#include <assert.h>
#include <stdio.h>

/* Завершенный интервал уведомляет один раз и оставляет следующий готовым */
static void Finish(Pomodoro_t *pomodoro, int64_t *now_ms, unsigned minutes)
{
    assert(pomodoro->state == POMODORO_READY);
    assert(!Pomodoro_Toggle(pomodoro, *now_ms));
    assert(Pomodoro_Remaining(pomodoro, *now_ms) == minutes * 60000LL);
    *now_ms += minutes * 60000LL;
    assert(!Pomodoro_Update(pomodoro, *now_ms - 1));
    assert(Pomodoro_Update(pomodoro, *now_ms));
    assert(pomodoro->state == POMODORO_READY);
    *now_ms += 600000;
    assert(!Pomodoro_Update(pomodoro, *now_ms));
}

static void TestIntervals(void)
{
    Pomodoro_t pomodoro;
    Pomodoro_Init(&pomodoro);
    assert(pomodoro.phase == POMODORO_WORK && pomodoro.work_done == 0);
    assert(Pomodoro_Remaining(&pomodoro, 0) == 25 * 60000);
    assert(pomodoro.minutes[POMODORO_SHORT_BREAK] == 5 && pomodoro.minutes[POMODORO_LONG_BREAK] == 15);
    assert(Pomodoro_SetDuration(&pomodoro, POMODORO_WORK, 1));
    assert(Pomodoro_SetDuration(&pomodoro, POMODORO_SHORT_BREAK, 2));
    assert(Pomodoro_SetDuration(&pomodoro, POMODORO_LONG_BREAK, 3));
    assert(!Pomodoro_SetDuration(&pomodoro, POMODORO_WORK, 0));
    assert(!Pomodoro_SetDuration(&pomodoro, POMODORO_WORK, POMODORO_MAX_MINUTES + 1));
    assert(!Pomodoro_SetDuration(&pomodoro, POMODORO_PHASE_COUNT, 1));

    int64_t now_ms = 0;
    for (unsigned work = 1; work <= POMODORO_WORK_COUNT; ++work) {
        assert(pomodoro.phase == POMODORO_WORK);
        Finish(&pomodoro, &now_ms, 1);
        assert(pomodoro.work_done == work);
        if (work < POMODORO_WORK_COUNT) {
            assert(pomodoro.phase == POMODORO_SHORT_BREAK);
            Finish(&pomodoro, &now_ms, 2);
            assert(pomodoro.work_done == work);
        }
    }
    assert(pomodoro.phase == POMODORO_LONG_BREAK);
    Finish(&pomodoro, &now_ms, 3);
    assert(pomodoro.phase == POMODORO_WORK && pomodoro.work_done == 0);
    assert(Pomodoro_Remaining(&pomodoro, now_ms) == 60000);
}

static void TestControls(void)
{
    Pomodoro_t pomodoro;
    Pomodoro_Init(&pomodoro);
    assert(Pomodoro_SetDuration(&pomodoro, POMODORO_WORK, 1));
    assert(!Pomodoro_Toggle(&pomodoro, 0));
    assert(!Pomodoro_SetDuration(&pomodoro, POMODORO_WORK, 2));
    assert(!Pomodoro_Toggle(&pomodoro, 12345));
    assert(pomodoro.state == POMODORO_PAUSED);
    assert(!Pomodoro_SetDuration(&pomodoro, POMODORO_SHORT_BREAK, 2));
    assert(!Pomodoro_Update(&pomodoro, 120000));
    assert(Pomodoro_Remaining(&pomodoro, 120000) == 47655);
    assert(!Pomodoro_Toggle(&pomodoro, 120000));
    assert(Pomodoro_Remaining(&pomodoro, 167654) == 1);
    assert(Pomodoro_Remaining(&pomodoro, 167655) == 0);

    /* Поздняя пауза завершает работу, перерыв остается готовым к пуску */
    assert(Pomodoro_Toggle(&pomodoro, 167655));
    assert(!Pomodoro_Update(&pomodoro, 999999));
    assert(pomodoro.phase == POMODORO_SHORT_BREAK && pomodoro.state == POMODORO_READY);
    assert(Pomodoro_Remaining(&pomodoro, 999999) == 5 * 60000);
    assert(!Pomodoro_Toggle(&pomodoro, 999999));
    Pomodoro_Reset(&pomodoro);
    assert(!Pomodoro_Update(&pomodoro, 2000000));
    assert(pomodoro.phase == POMODORO_WORK && pomodoro.work_done == 0);
    assert(Pomodoro_Remaining(&pomodoro, 2000000) == 60000);
}

int main(void)
{
    TestIntervals();
    TestControls();
    puts("pomodoro: OK");
    return 0;
}
