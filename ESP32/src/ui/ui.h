#pragma once

#include "app/app.h"

/* Готовит страницы и выводит персонажа */
void Ui_Init(App_t *app);
/* Начальный экран открыт и неподвижен */
bool Ui_FaceVisible(void);
/* Часы сна занимают открытый главный экран. */
bool Ui_SleepClockVisible(void);
/* Яркость для дисплея учитывает текущее положение ползунка до сохранения. */
unsigned Ui_BacklightLevel(void);
/* Принимает отсчеты сенсора в задаче LVGL */
void Ui_Touch(bool down, int x, int y);
/* Применяет отложенную навигацию и обновляет измененные значения */
void Ui_Update(void);
