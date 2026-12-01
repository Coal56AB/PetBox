#pragma once

#include "lvgl.h"

/* Добавляет редактор ночного интервала с сохранением через приложение. */
void NightScreen_Build(lv_obj_t *root, bool (*input_allowed)(void), void (*save)(unsigned start, unsigned end));
/* Открывает черновик с границами в минутах суток. */
void NightScreen_Open(unsigned start, unsigned end);
