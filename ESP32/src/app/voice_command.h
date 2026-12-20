#pragma once

#include <stdbool.h>
#include "audio/track_page.h"

typedef enum {
    VOICE_COMMAND_NONE,
    VOICE_COMMAND_VOLUME_UP,
    VOICE_COMMAND_VOLUME_DOWN,
    VOICE_COMMAND_MUSIC_PLAY,
    VOICE_COMMAND_MUSIC_PAUSE,
    VOICE_COMMAND_TIMER_START,
    VOICE_COMMAND_TIMER_PAUSE,
    VOICE_COMMAND_MUSIC_STOP,
    VOICE_COMMAND_MUSIC_NEXT,
    VOICE_COMMAND_MUSIC_PREVIOUS,
    VOICE_COMMAND_TIMER_RESET,
    VOICE_COMMAND_TIMER_MINUTES,
    VOICE_COMMAND_VOLUME_SET,
    VOICE_COMMAND_BRIGHTNESS_SET,
    VOICE_COMMAND_DND_ON,
    VOICE_COMMAND_DND_OFF,
    VOICE_COMMAND_MUSIC_SEEK,
    VOICE_COMMAND_ALARM_TODAY,
    VOICE_COMMAND_ALARM_TOMORROW,
    VOICE_COMMAND_ALARM_NEXT,
    VOICE_COMMAND_ALARM_OFF,
    VOICE_COMMAND_ALARM_STOP,
    VOICE_COMMAND_ALARM_SNOOZE,
    VOICE_COMMAND_REMINDER_TODAY,
    VOICE_COMMAND_REMINDER_TOMORROW,
    VOICE_COMMAND_REMINDER_NEXT,
    VOICE_COMMAND_REMINDER_OFF,
    VOICE_COMMAND_REC_START,
    VOICE_COMMAND_REC_STOP,
    VOICE_COMMAND_REC_PLAY,
    VOICE_COMMAND_MESSAGE_PLAY,
    VOICE_COMMAND_MESSAGE_REPEAT,
    VOICE_COMMAND_MESSAGE_STOP,
    VOICE_COMMAND_MESSAGE_NEW,
    VOICE_COMMAND_MESSAGE_REPLY,
    VOICE_COMMAND_STOPWATCH_START,
    VOICE_COMMAND_STOPWATCH_PAUSE,
    VOICE_COMMAND_STOPWATCH_RESET,
    VOICE_COMMAND_POMODORO_START,
    VOICE_COMMAND_POMODORO_PAUSE,
    VOICE_COMMAND_POMODORO_RESET,
    VOICE_COMMAND_OPEN
} VoiceCommand_t;

typedef enum {
    VOICE_VIEW_NONE, VOICE_VIEW_CLOCK, VOICE_VIEW_TIMER, VOICE_VIEW_ALARMS,
    VOICE_VIEW_RECORDER, VOICE_VIEW_PLAYER, VOICE_VIEW_MESSAGES, VOICE_VIEW_SETTINGS,
    VOICE_VIEW_WEATHER
} VoiceView_t;

/* Сопоставляет целую строку UTF-8 длиной до 96 байт с одной известной командой. */
VoiceCommand_t VoiceCommand_Parse(const char *text);

typedef enum { VOICE_MUSIC_NONE, VOICE_MUSIC_SELECT, VOICE_MUSIC_ORDER, VOICE_MUSIC_START_SOURCE, VOICE_MUSIC_FIND } VoiceMusicKind_t;
typedef struct {
    VoiceMusicKind_t kind; // Вид команды плеера
    uint32_t generation; // Поколение списка для выбора
    unsigned index; // Индекс композиции от 0
    PlayOrder_t order; // Режим плеера
    MusicOrigin_t origin; // Источник пуска
    char ticket[MUSIC_TICKET_BYTES]; // Разрешение поиска по позиции байта
} VoiceMusicAction_t;

/* Разбирает точные команды каталога и режима от шлюза. */
VoiceMusicAction_t VoiceCommand_Music(const char *text);

enum { VOICE_PLAN_STEPS = 4 }; // Максимальное число действий в одной реплике
typedef struct {
    VoiceCommand_t command; // Обычное действие или отсутствие команды
    VoiceMusicAction_t music; // Действие с каталогом или режимом плеера
    int value; // Минуты, секунды, проценты, номер расписания или экран по типу команды
} VoicePlanStep_t;

typedef struct {
    VoicePlanStep_t steps[VOICE_PLAN_STEPS]; // Действия в порядке исполнения
    unsigned count; // Число проверенных действий
} VoicePlan_t;

/* Проверяет весь план до первого действия. */
bool VoiceCommand_Plan(const char *text, bool music_only, VoicePlan_t *plan);
/* Проверяет фоновый план и совместимые одиночные команды плеера. */
bool VoiceCommand_MusicPlan(const char *text, VoicePlan_t *plan);

/* Возвращает начало видимого ответа после точного ASCII-префикса ANSWER и пробела. */
const char *VoiceCommand_Answer(const char *text);
