#pragma once

#include <stdbool.h>
#include <time.h>
#include "lvgl.h"

/* Циферблат показывает часы и минуты крупными цифрами, секунды отмечены на ободе */
void ClockFace_Build(lv_obj_t *screen);
/* Возвращает признак показа крупной погоды с малым временем. */
bool ClockFace_Update(lv_obj_t *screen, const struct tm *date, bool valid, bool text_font, bool show_weather,
    bool weather_focus);
