#pragma once

#include "esp_err.h"
#include "lvgl.h"

typedef void (*TouchSample_t)(bool down, int x, int y);

/* Подключает круглый дисплей и сенсор к LVGL */
esp_err_t Display_Init(TouchSample_t sample);
/* Меняет скважность подсветки в процентах */
void Display_Brightness(unsigned percent);
