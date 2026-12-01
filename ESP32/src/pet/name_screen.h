#pragma once

#include "lvgl.h"

/* Добавляет клавиатуру имени. Сохранение и навигация принадлежат приложению. */
void PetNameScreen_Build(lv_obj_t *root, bool (*input_allowed)(void), bool (*save)(const char *name));
/* Начинает редактирование с сохраненного имени. */
void PetNameScreen_Open(const char *current);
