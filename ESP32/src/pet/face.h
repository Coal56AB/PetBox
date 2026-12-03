#pragma once

#include "app/app.h"
#include "input/gesture.h"
#include "lvgl.h"

/* Геометрия лица задает анимацию, палитру и попадание в видимый глаз */
void Face_Build(lv_obj_t *root, App_t *device);
void Face_Draw(void);
void Face_Palette(void);
void Face_VisibleColors(const uint32_t palette[PET_COLOR_COUNT], lv_color_t colors[PET_COLOR_COUNT]);
lv_color_t Face_PupilColor(lv_color_t eye);
/* Рисует уменьшенное лицо для речевой сессии с раскрытием рта от уровня звука. */
void Face_DrawSpeech(lv_draw_ctx_t *context, const lv_area_t *box,
    const lv_color_t colors[PET_COLOR_COUNT], bool hearts, unsigned mouth);
void Face_Wink(bool right);
EyeHit_t Face_EyeAt(int x, int y);
#ifdef PETBOX_FACE_GIFT
void Face_Welcome(bool visible);
#endif
