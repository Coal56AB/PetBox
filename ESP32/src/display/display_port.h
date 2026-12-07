#pragma once

#include "esp_err.h"
#include "lvgl.h"

typedef void (*TouchSample_t)(bool down, int x, int y);

/* Подключает круглый дисплей и сенсор к LVGL */
esp_err_t Display_Init(TouchSample_t sample);
/* Первый переданный блок подтверждает работу дисплея. */
bool Display_HasTransfer(void);
/* Меняет подсветку в процентах. Нулевой уровень останавливает выдачу изображения. */
void Display_Brightness(unsigned percent);

#ifdef PETBOX_AUDIO_DIAG
/* Ставит один контакт в очередь драйвера LVGL. Ноль означает отказ. */
unsigned Display_ProbeGesture(int x, int y, int end_x, int end_y, unsigned duration_ms);
/* Номер последнего контакта, полностью переданного обработчикам ввода. */
unsigned Display_ProbeGestureDone(void);
/* Задача графики видит состояние синтетического контакта на стыке экранов. */
bool Display_ProbeTouchDown(void);
#endif
