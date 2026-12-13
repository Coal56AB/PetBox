#include "pet_voice.h"
#include <stddef.h>

enum { ATTACK = MIC_RATE_HZ / 50, RELEASE = MIC_RATE_HZ * 23 / 100,
    LAUGH_RELEASE = MIC_RATE_HZ * 45 / 100, QUICK_RELEASE = MIC_RATE_HZ / 100 }; // Отсчеты огибающей

typedef enum {
    CLIP_NONE,
#define VOICE_CLIP(name, offset, frames) CLIP_##name,
#include "pet_voice_data.inc"
#undef VOICE_CLIP
} Clip_t;

typedef struct {
    unsigned offset; // Смещение во Flash в отсчетах
    unsigned frames; // Длина клипа в отсчетах
} ClipInfo_t;

static const ClipInfo_t clips[] = {
    [CLIP_NONE] = {0, 0},
#define VOICE_CLIP(name, offset, frames) [CLIP_##name] = {offset, frames},
#include "pet_voice_data.inc"
#undef VOICE_CLIP
};

static const Clip_t sounds[] = {
    [SOUND_HELLO] = CLIP_HELLO, [SOUND_WAKE] = CLIP_WAKE, [SOUND_JOY] = CLIP_JOY,
    [SOUND_SURPRISE] = CLIP_SURPRISE, [SOUND_PURR] = CLIP_PURR, [SOUND_SLEEP] = CLIP_SLEEP,
    [SOUND_STARTLE] = CLIP_STARTLE, [SOUND_WINK] = CLIP_WINK, [SOUND_CURIOSITY] = CLIP_CURIOSITY,
    [SOUND_SHY] = CLIP_SHY, [SOUND_GIGGLE] = CLIP_GIGGLE, [SOUND_DIZZY] = CLIP_DIZZY,
    [SOUND_DROWSY] = CLIP_DROWSY,
};

static const Clip_t loops[] = {
    [SOUND_GIGGLE] = CLIP_GIGGLE_LONG, [SOUND_PURR] = CLIP_PURR_LOOP, [SOUND_DIZZY] = CLIP_DIZZY_LOOP,
};

extern const uint8_t pet_voice_pcm[] asm("_binary_pet_voice_pcm_start");
extern const uint8_t action_voice_pcm[] asm("_binary_action_voice_pcm_start");

static const ClipInfo_t action_clips[ACTION_VOICE_COUNT] = {
#define ACTION_CLIP(name, offset, frames) [ACTION_VOICE_##name] = {offset, frames},
#include "action_voice_data.inc"
#undef ACTION_CLIP
};

/* Голосовое подтверждение использует готовый клип из Flash. */
void PetVoice_StartAction(PetVoice_t *voice, AudioActionVoice_t action)
{
    if (action <= ACTION_VOICE_NONE || action >= ACTION_VOICE_COUNT)
        return;
    ClipInfo_t clip = action_clips[action];
    *voice = (PetVoice_t){ .pcm = action_voice_pcm + 2 * clip.offset,
        .frames = clip.frames, .gain = 100, .attack = ATTACK };
}

/* Долгая реакция использует отдельный источник с подготовленным стыком */
bool PetVoice_Start(PetVoice_t *voice, Sound_t sound, bool held, unsigned gain)
{
    const Clip_t *table = held ? loops : sounds;
    unsigned count = held ? sizeof(loops) / sizeof(*loops) : sizeof(sounds) / sizeof(*sounds);
    if ((unsigned)sound >= count || table[sound] == CLIP_NONE)
        return false;
    ClipInfo_t clip = clips[table[sound]];
    *voice = (PetVoice_t){ .pcm = pet_voice_pcm + 2 * clip.offset, .frames = clip.frames,
        .gain = gain, .loop = held, .attack = held ? 0 : ATTACK,
        .release_total = sound == SOUND_GIGGLE ? LAUGH_RELEASE : RELEASE };
    return true;
}

void PetVoice_End(PetVoice_t *voice, bool quick)
{
    if (voice->pcm && !voice->ending) {
        voice->ending = true;
        if (quick)
            voice->release_total = QUICK_RELEASE;
        voice->release = voice->release_total;
    }
    else if (voice->pcm && quick && voice->release > QUICK_RELEASE) {
        /* Ускоренное завершение начинается с уже достигнутой громкости */
        voice->gain = voice->gain * voice->release / voice->release_total;
        voice->release = voice->release_total = QUICK_RELEASE;
    }
}

unsigned PetVoice_Read(PetVoice_t *voice, int16_t *output, unsigned count)
{
    unsigned index = 0;
    while (index < count && voice->pcm) {
        const uint8_t *pcm = voice->pcm + 2 * voice->position++;
        int32_t sample = (int16_t)(pcm[0] | (pcm[1] << 8));
        if (voice->attack < ATTACK) {
            sample = sample * (int32_t)voice->attack / ATTACK;
            if (!voice->ending)
                ++voice->attack;
        }
        if (voice->ending)
            sample = sample * (int32_t)--voice->release / (int32_t)voice->release_total;
        output[index++] = sample * (int32_t)voice->gain / 100;
        if (voice->position == voice->frames && voice->loop)
            voice->position = 0;
        if (voice->position == voice->frames || (voice->ending && !voice->release))
            voice->pcm = NULL;
    }
    return index;
}
