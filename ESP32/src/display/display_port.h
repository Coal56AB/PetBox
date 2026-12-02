#pragma once

#include "esp_err.h"
#include "lvgl.h"

typedef void (*TouchSample_t)(bool down, int x, int y);

/* Подключает круглый дисплей и сенсор к LVGL */
esp_err_t Display_Init(TouchSample_t sample);
/* Первый переданный блок подтверждает работу дисплея. */
bool Display_HasTransfer(void);
/* Меняет подсветку в процентах. Нулевой уровень останавливает выдачу изображения. */
void Display_Brightness(unsigned percent);
