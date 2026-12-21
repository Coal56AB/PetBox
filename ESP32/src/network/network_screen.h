#pragma once

#include "lvgl.h"

typedef enum { CONNECTION_WIFI, CONNECTION_SETUP, CONNECTION_MESSAGES } ConnectionLink_t;

/* Переключатель подсветки на время подключения. */
void NetworkScreen_AnimationEnabled(bool enabled);
/* Оформление пункта на экране связи. */
void NetworkScreen_StyleLink(lv_obj_t *label, ConnectionLink_t link);
/* Добавляет элементы экрана Wi-Fi */
void NetworkScreen_Build(lv_obj_t *screen);
/* Обновляет только открытый экран по согласованному снимку */
void NetworkScreen_Refresh(void);
/* Сбрасывает подтверждение удаления при выходе с экрана Wi-Fi */
void NetworkScreen_Leave(void);
/* Экран временного сеанса настройки */
void NetworkSetupScreen_Build(lv_obj_t *screen);
void NetworkSetupScreen_Refresh(void);
void NetworkSetupScreen_Leave(void);
/* Повторяет непереданную отмену независимо от текущего экрана */
void NetworkSetupScreen_Update(void);
/* Доступ к настройкам колонки из интернета. */
void RemoteAccessScreen_Build(lv_obj_t *screen);
void RemoteAccessScreen_Refresh(void);
void RemoteAccessScreen_SetWelcome(void (*finish)(void));
void RemoteAccessScreen_Leave(void);
