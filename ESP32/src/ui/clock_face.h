#pragma once

#include <stdbool.h>
#include <time.h>
#include "lvgl.h"

/* Вид циферблата выбирает размер времени, подробный вид добавляет обод секунд. */
void ClockFace_Build(lv_obj_t *screen);
/* Возвращает признак показа крупной погоды с малым временем. */
bool ClockFace_Update(lv_obj_t *screen, const struct tm *date, bool valid, bool text_font, bool show_weather,
    bool weather_focus);
