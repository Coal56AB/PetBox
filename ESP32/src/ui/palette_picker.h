#pragma once

#include "lvgl.h"

/* Добавляет элементы палитры на экран, касания передает владелец навигации. */
void PalettePicker_Build(lv_obj_t *root);

/* Загружает исходный RGB888 и положение отметок выбранной детали. */
void PalettePicker_Color(uint32_t rgb);

/* Принимает касание с началом в палитре и возвращает точный рабочий RGB888. */
bool PalettePicker_Drag(int origin_x, int origin_y, int x, int y, uint32_t *rgb);
