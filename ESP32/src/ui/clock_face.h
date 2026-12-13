#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <time.h>
#include "lvgl.h"

typedef enum {
    CLOCK_ANIMATION_MORPH, // Перемещение и изменение размера
    CLOCK_ANIMATION_FADE,  // Затухание со сменой раскладки
    CLOCK_ANIMATION_CUT,   // Мгновенная смена
} ClockAnimation_t;

/* Вид циферблата выбирает размер времени, подробный вид добавляет обод секунд. */
void ClockFace_Build(lv_obj_t *screen);
/* Экран сна показывает местное время и краткую погоду из снимка сервиса. */
void ClockFace_BuildSleep(lv_obj_t *screen);
void ClockFace_ShowSleep(bool visible, const struct tm *date, bool valid);
/* Повторный вход сразу показывает часы. */
void ClockFace_ResetTransition(void);
/* Пока виды сменяются, графическая задача рисует чаще. */
bool ClockFace_Animating(void);
/* Общая непрозрачность содержимого в текущем кадре. */
lv_opa_t ClockFace_Opacity(void);
/* Возвращает признак показа крупной погоды с малым временем. */
bool ClockFace_Update(lv_obj_t *screen, const struct tm *date, bool valid, bool text_font, bool show_weather,
    bool weather_focus, bool force_weather, ClockAnimation_t animation, int64_t now_ms);
