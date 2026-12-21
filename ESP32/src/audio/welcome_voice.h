#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum {
    WELCOME_VOICE_NONE,
#define WELCOME_LINE(id, text, addition) WELCOME_VOICE_##id,
#include "welcome_voice_lines.inc"
#undef WELCOME_LINE
    WELCOME_VOICE_COUNT,
} WelcomeVoice_t;

/* Возвращает экранную часть реплики или её продолжение. */
const char *WelcomeVoice_Text(WelcomeVoice_t line);
const char *WelcomeVoice_Addition(WelcomeVoice_t line);
/* Возвращает вариант клипа и его байтовый диапазон в общем MP3. */
bool WelcomeVoice_Clip(WelcomeVoice_t line, bool male, const uint8_t **data, size_t *size);
