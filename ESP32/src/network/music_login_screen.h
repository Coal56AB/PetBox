#pragma once

#include "lvgl.h"

void MusicLoginScreen_Build(lv_obj_t *screen);
/* Callback присутствует при выборе сервисов во время знакомства. */
void MusicLoginScreen_SetWelcome(void (*finish)(void));
void MusicLoginScreen_Refresh(void);
void MusicLoginScreen_Leave(void);
bool MusicLoginScreen_Back(void);
