#pragma once

#include "app/app.h"
#include "input/gesture.h"
#include "lvgl.h"

/* Геометрия лица задает анимацию, палитру и попадание в видимый глаз */
void Face_Build(lv_obj_t *root, App_t *device);
void Face_Draw(void);
/* Управляет режимом запуска и навигационными подсказками после завершения. */
void Face_Startup(bool active);
/* Приветствие сохраняет мимику и скрывает обычные подсказки навигации. */
void Face_Greeting(bool active);
/* Отрисовывает лицо запуска. Время от начала запуска и реакции, мс. Угол головы дуги, градусы. */
void Face_StartupFrame(uint32_t elapsed_ms, uint32_t wake_ms, bool waking, unsigned ring_head_deg);
/* Доля вдоха, 0..1000. */
unsigned Face_StartupBreath(uint32_t elapsed_ms);
void Face_Palette(void);
void Face_VisibleColors(const uint32_t palette[PET_COLOR_COUNT], lv_color_t colors[PET_COLOR_COUNT]);
lv_color_t Face_PupilColor(lv_color_t eye);
/* Речевая поза действует на штатные детали, уровень выхода задан от 0 до 100. */
void Face_Speech(bool active, bool talking, bool wish, unsigned level);
/* Конверт открывает историю, кнопка «Стоп» завершает текущее воспроизведение. */
void Face_MessageControls(void (*open)(void), void (*stop)(void));
void Face_Messages(bool visible, unsigned unread, bool playing, const char *error);
bool Face_MessageControlAt(int x, int y);
void Face_Wink(bool right);
EyeHit_t Face_EyeAt(int x, int y);
