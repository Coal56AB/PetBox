#pragma once

#include "app/app.h"
#include "lvgl.h"

/* Добавляет просмотр и управление сохраненными записями */
void RecordingsScreen_Build(lv_obj_t *screen, App_t *app);
/* Обновляет открытый экран по снимку аудиозадачи */
void RecordingsScreen_Refresh(void);
/* Снимает подтверждение удаления при уходе с экрана */
void RecordingsScreen_Leave(void);
