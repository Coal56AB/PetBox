#pragma once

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
    VOICE_COMMAND_MUSIC_PREVIOUS
} VoiceCommand_t;

/* Сопоставляет целую строку UTF-8 длиной до 96 байт с одной известной командой. */
VoiceCommand_t VoiceCommand_Parse(const char *text);

/* Возвращает начало видимого ответа после точного ASCII-префикса ANSWER и пробела. */
const char *VoiceCommand_Answer(const char *text);
