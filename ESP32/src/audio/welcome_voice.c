#include "welcome_voice.h"

typedef struct {
    uint32_t offset; // Смещение клипа в общем MP3, байты
    uint32_t size;   // Длина клипа, байты
} WelcomeClip_t;

extern const uint8_t welcome_voice_mp3[] asm("_binary_welcome_voice_mp3_start");
extern const uint8_t welcome_voice_mp3_end[] asm("_binary_welcome_voice_mp3_end");

static const char *const welcome_text[WELCOME_VOICE_COUNT] = {
    [WELCOME_VOICE_NONE] = "",
#define WELCOME_LINE(id, text, addition) [WELCOME_VOICE_##id] = text,
#include "welcome_voice_lines.inc"
#undef WELCOME_LINE
};

static const char *const welcome_addition[WELCOME_VOICE_COUNT] = {
    [WELCOME_VOICE_NONE] = "",
#define WELCOME_LINE(id, text, addition) [WELCOME_VOICE_##id] = addition,
#include "welcome_voice_lines.inc"
#undef WELCOME_LINE
};

static const WelcomeClip_t welcome_clips[WELCOME_VOICE_COUNT][2] = {
#define WELCOME_CLIP(id, gender, offset, size) [WELCOME_VOICE_##id][gender] = {offset, size},
#include "welcome_voice_data.inc"
#undef WELCOME_CLIP
};

const char *WelcomeVoice_Text(WelcomeVoice_t line)
{
    return (unsigned)line < WELCOME_VOICE_COUNT ? welcome_text[line] : "";
}

const char *WelcomeVoice_Addition(WelcomeVoice_t line)
{
    return (unsigned)line < WELCOME_VOICE_COUNT ? welcome_addition[line] : "";
}

bool WelcomeVoice_Clip(WelcomeVoice_t line, bool male, const uint8_t **data, size_t *size)
{
    if ((unsigned)line <= WELCOME_VOICE_NONE || (unsigned)line >= WELCOME_VOICE_COUNT || !data || !size)
        return false;
    WelcomeClip_t clip = welcome_clips[line][male ? 1 : 0];
    size_t available = (size_t)((uintptr_t)welcome_voice_mp3_end - (uintptr_t)welcome_voice_mp3);
    if (!clip.size || clip.offset > available || clip.size > available - clip.offset)
        return false;
    *data = welcome_voice_mp3 + clip.offset;
    *size = clip.size;
    return true;
}
