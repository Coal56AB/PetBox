#pragma once

#include "lvgl.h"

/* Длительность перехода экрана и короткого отклика, мс. */
enum { UI_MOTION_PAGE_MS = 300, UI_MOTION_FEEDBACK_MS = 180 };

/* Одна плавная кривая для анимаций LVGL и собственных таймеров. */
static inline int32_t UiMotion_Value(int32_t from, int32_t to, unsigned elapsed, unsigned duration)
{
    if (!duration)
        return to;
    lv_anim_t motion = {.start_value = from, .end_value = to,
        .time = duration, .act_time = LV_MIN(elapsed, duration)};
    return lv_anim_path_ease_in_out(&motion);
}
