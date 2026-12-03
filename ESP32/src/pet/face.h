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
/* Речевая поза действует на штатные детали, уровень выхода задан от 0 до 100. */
void Face_Speech(bool active, bool talking, bool wish, unsigned level);
/* Действия над сообщениями доступны поверх штатного лица. */
void Face_MessageControls(void (*open)(void), void (*repeat)(void), void (*stop)(void), void (*reply)(void));
void Face_Messages(bool visible, unsigned unread, bool wish, bool playing, bool repeat, bool reply, bool error);
bool Face_MessageControlAt(int x, int y);
void Face_Wink(bool right);
EyeHit_t Face_EyeAt(int x, int y);
#ifdef PETBOX_FACE_GIFT
void Face_Welcome(bool visible);
#endif
