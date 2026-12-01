#pragma once

#include "lvgl.h"

/* Добавляет элементы экрана Wi-Fi */
void NetworkScreen_Build(lv_obj_t *screen, void (*weather)(void));
/* Обновляет только открытый экран по согласованному снимку */
void NetworkScreen_Refresh(void);
/* Закрывает настройку и очищает строки доступа до перехода с экрана */
void NetworkScreen_Leave(void);
/* Повторяет непереданную отмену независимо от текущего экрана */
void NetworkScreen_Update(void);
