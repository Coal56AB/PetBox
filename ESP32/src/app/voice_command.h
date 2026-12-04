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
    VOICE_COMMAND_DND_OFF
} VoiceCommand_t;

/* Сопоставляет целую строку UTF-8 длиной до 96 байт с одной известной командой. */
VoiceCommand_t VoiceCommand_Parse(const char *text);

typedef enum { VOICE_MUSIC_NONE, VOICE_MUSIC_SELECT, VOICE_MUSIC_ORDER } VoiceMusicKind_t;
typedef struct {
    VoiceMusicKind_t kind; // Вид команды плеера
    uint32_t generation; // Поколение списка для выбора
    unsigned index; // Индекс композиции от 0
    PlayOrder_t order; // Режим плеера
} VoiceMusicAction_t;

/* Разбирает точные команды каталога и режима от шлюза. */
VoiceMusicAction_t VoiceCommand_Music(const char *text);

enum { VOICE_PLAN_STEPS = 4 }; // Максимальное число действий в одной реплике
typedef struct {
    VoiceCommand_t command; // Обычное действие или отсутствие команды
    VoiceMusicAction_t music; // Действие с каталогом или режимом плеера
    unsigned value; // Минуты или проценты для команд с аргументом
} VoicePlanStep_t;

typedef struct {
    VoicePlanStep_t steps[VOICE_PLAN_STEPS]; // Действия в порядке исполнения
    unsigned count; // Число проверенных действий
} VoicePlan_t;

/* Проверяет весь план до первого действия. */
bool VoiceCommand_Plan(const char *text, bool music_only, VoicePlan_t *plan);

/* Возвращает начало видимого ответа после точного ASCII-префикса ANSWER и пробела. */
const char *VoiceCommand_Answer(const char *text);
