#pragma once

#include <stdbool.h>
#include <stdint.h>

typedef enum {
    BUTTON_NONE, BUTTON_SHORT, BUTTON_DOUBLE, BUTTON_LONG
} ButtonEvent_t;

typedef struct {
    uint32_t edge_ms;       // Начало последнего сырого уровня, мс
    uint32_t press_ms;      // Начало устойчивого нажатия, мс
    uint32_t release_ms;    // Момент первого отпускания, мс
    bool raw;               // Последний отсчет, true при нажатии
    bool down;              // Устойчивый уровень после фильтра
    bool armed;             // После старта уже было устойчивое отпускание
    bool pending;           // Первое короткое нажатие ожидает второго
    bool second;            // Текущее нажатие попало в двойной жест
    bool held;              // Длительное событие уже выдано
} ButtonState_t;

/* Начинает наблюдение с фактического уровня входа */
void Button_Init(ButtonState_t *button, bool pressed, uint32_t now_ms);
/* Возвращает очередное событие по одному отсчету уровня */
ButtonEvent_t Button_Update(ButtonState_t *button, bool pressed, uint32_t now_ms);
