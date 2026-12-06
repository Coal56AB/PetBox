#pragma once

#include "lvgl.h"

enum { PLAYER_BACKDROP_REPEAT = 4 }; // Период узора растра по горизонтали, пикс.

void PlayerBackdrop_Set(lv_obj_t *screen, bool enabled, const uint16_t *pixels, unsigned width, unsigned height);
/* Растр активного фона. Первые четыре пикселя строки повторяются по всей ширине. */
const lv_img_dsc_t *PlayerBackdrop_RasterSource(lv_obj_t *screen);
