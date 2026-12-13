#pragma once

#include "lvgl.h"

/* Добавляет экран прогноза и вложенный редактор места */
void WeatherScreen_Build(lv_obj_t *screen);
/* Краткий вид оставляет текущую температуру, состояние и действия. */
void WeatherScreen_SetCompact(bool compact);
/* Погодный значок в масштабе от полного размера, проценты. */
const char *WeatherScreen_Condition(unsigned code);

void WeatherScreen_DrawIcon(lv_draw_ctx_t *context, lv_point_t center, unsigned code, int scale);
/* Цвета значка сохраняют контраст на черном фоне сна. */
void WeatherScreen_DrawIconOnBlack(lv_draw_ctx_t *context, lv_point_t center, unsigned code, int scale);
/* Обновляет открытый экран по согласованному снимку */
void WeatherScreen_Refresh(void);
/* Возвращает состояние вложенного редактора координат. */
bool WeatherScreen_Editing(void);
/* Закрывает редактор без сохранения и возвращает признак обработки */
bool WeatherScreen_Back(void);
/* Сбрасывает черновик перед уходом с экрана */
void WeatherScreen_Leave(void);
