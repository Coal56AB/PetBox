#pragma once

#include "lvgl.h"
#include "network/network.h"

typedef enum { WELCOME_START, WELCOME_NETWORK, WELCOME_PET, WELCOME_SERVICES,
    WELCOME_PRACTICE, WELCOME_DONE,
    WELCOME_NAME, WELCOME_GENDER, WELCOME_CHARACTER, WELCOME_VOICE, WELCOME_PALETTE,
    WELCOME_REMOTE, WELCOME_INTRO, WELCOME_PET_TOUCH, WELCOME_CLOCK, WELCOME_CLOCK_HOLD,
    WELCOME_CLOCK_BACK, WELCOME_MUSIC, WELCOME_MUSIC_PLAY, WELCOME_MUSIC_PAUSE,
    WELCOME_MUSIC_HOLD, WELCOME_MUSIC_BACK, WELCOME_SETTINGS, WELCOME_FACE_BACK,
    WELCOME_MESSAGE, WELCOME_MESSAGE_READ, WELCOME_MESSAGE_BACK, WELCOME_CALL, WELCOME_TALK, WELCOME_CITY, WELCOME_NAMED, WELCOME_REMOTE_DONE, WELCOME_PALETTE_DONE, WELCOME_CITY_DONE, WELCOME_PET_LAUGH } WelcomeStep_t;
typedef enum { WELCOME_OPEN, WELCOME_NEXT, WELCOME_SKIP } WelcomeAction_t;

/* Экран ведет от подключения телефона к короткой практике. */
void WelcomeScreen_BuildGreeting(lv_obj_t *face, void (*choose)(WelcomeAction_t action));
void WelcomeScreen_ShowGreeting(bool visible);
void WelcomeScreen_Greeting(const char *text, unsigned symbols, const char *open, const char *next, const char *skip);
void WelcomeScreen_GreetingVoice(bool primary, bool listening);
bool WelcomeScreen_ControlAt(lv_obj_t *screen, int x, int y);
void WelcomeScreen_Practice(lv_obj_t *screen, const char *text, unsigned symbols, const char *skip);
void WelcomeScreen_PracticeTextPosition(bool bottom);
typedef enum { WELCOME_DEMO_NONE, WELCOME_DEMO_SWIPE, WELCOME_DEMO_HOLD,
    WELCOME_DEMO_TAP } WelcomeDemo_t;
void WelcomeScreen_Demo(lv_obj_t *screen, WelcomeDemo_t demo, int x1, int y1, int x2, int y2, int64_t now_ms);
void WelcomeScreen_Build(lv_obj_t *screen, void (*choose)(WelcomeAction_t action));
void WelcomeScreen_ShowNetwork(const NetworkSetupInfo_t *info, bool starting, bool home_online);
void WelcomeScreen_WifiQr(const NetworkSetupInfo_t *info);
void WelcomeScreen_CloseQr(void);
