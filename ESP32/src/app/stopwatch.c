#include "stopwatch.h"

int64_t Stopwatch_Elapsed(const Stopwatch_t *stopwatch, int64_t now_ms)
{
    return stopwatch->elapsed_ms + (stopwatch->running ? now_ms - stopwatch->started_ms : 0);
}

void Stopwatch_Toggle(Stopwatch_t *stopwatch, int64_t now_ms)
{
    if (stopwatch->running)
        stopwatch->elapsed_ms = Stopwatch_Elapsed(stopwatch, now_ms);
    else
        stopwatch->started_ms = now_ms;
    stopwatch->running = !stopwatch->running;
}

void Stopwatch_Reset(Stopwatch_t *stopwatch)
{
    *stopwatch = (Stopwatch_t){0};
}
