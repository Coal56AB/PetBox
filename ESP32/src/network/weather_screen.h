#pragma once

#include "lvgl.h"

/* Добавляет экран прогноза и вложенный редактор места */
void WeatherScreen_Build(lv_obj_t *screen);
/* Обновляет открытый экран по согласованному снимку */
void WeatherScreen_Refresh(void);
/* Закрывает редактор без сохранения и возвращает признак обработки */
bool WeatherScreen_Back(void);
/* Сбрасывает черновик перед уходом с экрана */
void WeatherScreen_Leave(void);
