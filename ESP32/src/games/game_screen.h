#pragma once

#include "input/gesture.h"
#include "lvgl.h"

/* Список выбирает игру и передает запрос запуска владельцу экранов */
void GameList_Build(lv_obj_t *root);
bool GameList_Touch(const TouchGesture_t *touch, bool started, bool released, int x, int y);

/* Игровой экран получает время, состояние видимости и первое касание */
void GameScreen_Build(lv_obj_t *root);
void GameScreen_Start(int64_t now_ms);
void GameScreen_Ready(int64_t now_ms);
void GameScreen_Update(int64_t now_ms);
void GameScreen_Touch(int x, int y, int64_t now_ms);
