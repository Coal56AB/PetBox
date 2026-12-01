#include <assert.h>
#include <stdio.h>
#include "input/button.h"

typedef struct {
    ButtonState_t key;       // Состояние фильтра
    uint32_t now;            // Время очередного отсчета, мс
    unsigned events[4];      // Число событий по номеру ButtonEvent_t
} Trace_t;

/* Подает серию отсчетов с тем же периодом, что аппаратный таймер */
static void Level(Trace_t *trace, bool down, unsigned ms)
{
    for (unsigned elapsed = 0; elapsed < ms; elapsed += 5) {
        ButtonEvent_t event = Button_Update(&trace->key, down, trace->now);
        ++trace->events[event];
        trace->now += 5;
    }
}

/* Проверяет порядок событий, в том числе через переполнение счетчика */
static void Buttons(uint32_t start)
{
    Trace_t trace = { .now = start };
    Button_Init(&trace.key, true, start);
    Level(&trace, true, 2000);
    Level(&trace, false, 10);
    Level(&trace, true, 5);
    Level(&trace, false, 100);
    assert(!trace.events[BUTTON_LONG] && !trace.events[BUTTON_SHORT]);

    /* Импульс короче фильтра и дребезг обоих фронтов */
    Level(&trace, true, 20);
    Level(&trace, false, 400);
    Level(&trace, true, 5);
    Level(&trace, false, 10);
    Level(&trace, true, 65);
    Level(&trace, false, 10);
    Level(&trace, true, 5);
    Level(&trace, false, 300);
    assert(!trace.events[BUTTON_SHORT]);
    Level(&trace, false, 15);
    assert(trace.events[BUTTON_SHORT] == 1);

    /* Второй фронт на самой границе окна сохраняет двойное нажатие */
    Level(&trace, true, 40);
    Level(&trace, false, 300);
    Level(&trace, true, 50);
    Level(&trace, false, 500);
    assert(trace.events[BUTTON_DOUBLE] == 1 && trace.events[BUTTON_SHORT] == 1);

    /* Долгое нажатие выдается один раз до отпускания */
    Level(&trace, true, 750);
    assert(!trace.events[BUTTON_LONG]);
    Level(&trace, true, 1300);
    assert(trace.events[BUTTON_LONG] == 1);
    Level(&trace, false, 400);

    /* Долгое второе нажатие поглощает ожидающее короткое */
    Level(&trace, true, 60);
    Level(&trace, false, 85);
    Level(&trace, true, 850);
    Level(&trace, false, 800);
    assert(trace.events[BUTTON_LONG] == 2 && trace.events[BUTTON_SHORT] == 1);

    /* Два раздельных нажатия после истечения окна */
    Level(&trace, true, 40);
    Level(&trace, false, 305);
    Level(&trace, true, 40);
    Level(&trace, false, 350);
    assert(trace.events[BUTTON_SHORT] == 3 && trace.events[BUTTON_DOUBLE] == 1);
}

/* Выполняет обе временные последовательности */
int main(void)
{
    Buttons(0);
    Buttons(UINT32_MAX - 2600);
    puts("button: OK");
    return 0;
}
