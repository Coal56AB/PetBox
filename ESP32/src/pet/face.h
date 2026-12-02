#pragma once

#include "app/app.h"
#include "input/gesture.h"
#include "lvgl.h"

/* Геометрия лица задает анимацию, палитру и попадание в видимый глаз */
void Face_Build(lv_obj_t *root, App_t *device);
void Face_Draw(void);
void Face_Palette(void);
void Face_Wink(bool right);
EyeHit_t Face_EyeAt(int x, int y);
#ifdef PETBOX_FACE_GIFT
void Face_Welcome(bool visible);
#endif
