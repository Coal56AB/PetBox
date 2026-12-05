#pragma once

#include "lvgl.h"

typedef enum {
    WELCOME_START, WELCOME_NAME, WELCOME_WIFI, WELCOME_CLOCK, WELCOME_VOICE,
    WELCOME_MUSIC, WELCOME_MESSAGES, WELCOME_DONE
} WelcomeStep_t;

typedef enum { WELCOME_OPEN, WELCOME_NEXT, WELCOME_SKIP } WelcomeAction_t;

/* Добавляет шаг настройки с отдельными действиями продолжения и пропуска. */
void WelcomeScreen_Build(lv_obj_t *screen, void (*choose)(WelcomeAction_t action));
/* Показывает текущий шаг и состояние уже сохраненных данных. */
void WelcomeScreen_Show(WelcomeStep_t step, bool ready, bool can_open);
/* Открывает адрес веб-плеера для сканирования телефоном. */
void WelcomeScreen_MusicQr(const char *url);
