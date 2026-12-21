#pragma once

#include "lvgl.h"
#include "network/network.h"

typedef enum { WELCOME_START, WELCOME_NETWORK, WELCOME_PET, WELCOME_SERVICES,
    WELCOME_PRACTICE, WELCOME_DONE } WelcomeStep_t;
typedef enum { WELCOME_OPEN, WELCOME_NEXT, WELCOME_SKIP } WelcomeAction_t;

/* Экран ведет от подключения телефона к короткой практике. */
void WelcomeScreen_BuildGreeting(lv_obj_t *face, void (*choose)(WelcomeAction_t action));
void WelcomeScreen_ShowGreeting(bool visible);
void WelcomeScreen_Build(lv_obj_t *screen, void (*choose)(WelcomeAction_t action));
void WelcomeScreen_Show(WelcomeStep_t step, const NetworkSetupInfo_t *info, bool starting, bool restart);
void WelcomeScreen_WifiQr(const NetworkSetupInfo_t *info);
void WelcomeScreen_CloseQr(void);
