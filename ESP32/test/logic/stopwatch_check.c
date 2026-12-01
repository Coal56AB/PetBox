#include "app/stopwatch.h"

#include <assert.h>
#include <stdio.h>

int main(void)
{
    Stopwatch_t stopwatch = {0};
    assert(!stopwatch.running && Stopwatch_Elapsed(&stopwatch, 400) == 0);

    /* Начальная отметка может совпасть с началом монотонной шкалы */
    Stopwatch_Toggle(&stopwatch, 0);
    assert(stopwatch.running && Stopwatch_Elapsed(&stopwatch, 1255) == 1255);
    Stopwatch_Toggle(&stopwatch, 1255);
    assert(!stopwatch.running && Stopwatch_Elapsed(&stopwatch, 4000) == 1255);

    /* Пауза не добавляет время, дробные части секунд складываются точно */
    Stopwatch_Toggle(&stopwatch, 4000);
    assert(stopwatch.running && Stopwatch_Elapsed(&stopwatch, 4800) == 2055);
    Stopwatch_Toggle(&stopwatch, 4800);
    assert(!stopwatch.running && Stopwatch_Elapsed(&stopwatch, 5000) == 2055);

    Stopwatch_Toggle(&stopwatch, 5000);
    assert(Stopwatch_Elapsed(&stopwatch, 36005000) == 36002055);
    Stopwatch_Reset(&stopwatch);
    assert(!stopwatch.running && Stopwatch_Elapsed(&stopwatch, 36005000) == 0);

    Stopwatch_Toggle(&stopwatch, 36005000);
    assert(stopwatch.running && Stopwatch_Elapsed(&stopwatch, 36005099) == 99);
    puts("stopwatch: OK");
    return 0;
}
