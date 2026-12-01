#pragma once

#include "app/app.h"

/* Готовит страницы и выводит персонажа */
void Ui_Init(App_t *app);
/* Начальный экран открыт и неподвижен */
bool Ui_FaceVisible(void);
/* Принимает отсчеты сенсора в задаче LVGL */
void Ui_Touch(bool down, int x, int y);
/* Применяет отложенную навигацию и обновляет измененные значения */
void Ui_Update(void);
