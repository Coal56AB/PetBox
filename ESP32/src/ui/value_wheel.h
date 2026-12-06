#pragma once

#include <lvgl.h>
#include <stdbool.h>
#include <stdint.h>

enum { VALUE_WHEEL_WIDTH = 78, VALUE_WHEEL_HEIGHT = 116 };

/* Координаты центра в родительском экране. Индекс LVGL отсчитывается от minimum. */
lv_obj_t *ValueWheel_Create(lv_obj_t *parent, uint16_t minimum, uint16_t count,
                           lv_coord_t x, lv_coord_t y, bool infinite);

/* Обработчик вызывается при проходе нового значения через центр во время жеста. */
void ValueWheel_SetTickCallback(void (*tick)(void));
