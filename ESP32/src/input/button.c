#include "button.h"

enum { DEBOUNCE_MS = 25, LONG_PRESS_MS = 750 };

/* После включения кнопка готова только после устойчивого отпускания */
void Button_Init(ButtonState_t *button, bool pressed, uint32_t now_ms)
{
    *button = (ButtonState_t){ .raw = pressed, .down = pressed, .edge_ms = now_ms };
}

/* Метки фронтов сохраняют длительность жеста при дребезге отпускания */
ButtonEvent_t Button_Update(ButtonState_t *button, bool pressed, uint32_t now_ms)
{
    if (pressed != button->raw) {
        button->raw = pressed;
        button->edge_ms = now_ms;
    }

    bool settled = now_ms - button->edge_ms >= DEBOUNCE_MS;
    if (!button->armed) {
        if (settled && !pressed) {
            button->armed = true;
            button->down = false;
        }
        return BUTTON_NONE;
    }

    if (settled && pressed != button->down) {
        button->down = pressed;
        if (pressed) {
            button->press_ms = button->edge_ms;
            button->held = false;
        }
        else if (!button->held) {
            /* Редкий опрос на границе удержания сохраняет длительное событие */
            if (button->edge_ms - button->press_ms >= LONG_PRESS_MS)
                return BUTTON_LONG;

            return BUTTON_SHORT;
        }
    }

    /* Длительное нажатие дает одно событие до отпускания */
    if (pressed && button->down && !button->held && now_ms - button->press_ms >= LONG_PRESS_MS) {
        button->held = true;
        return BUTTON_LONG;
    }

    return BUTTON_NONE;
}
