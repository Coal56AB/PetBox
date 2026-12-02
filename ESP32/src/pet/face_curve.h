#pragma once

#include "lvgl.h"

/* Неизменяемые точки заданы в процентах. Толщина в пикселях. */
void FaceCurve_Draw(lv_draw_ctx_t *context, const lv_area_t *box, const lv_point_t *anchors,
    unsigned count, lv_color_t color, unsigned stroke, bool fill, bool mirror);
