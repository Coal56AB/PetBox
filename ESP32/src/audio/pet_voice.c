#include "pet_voice.h"
#include <stddef.h>
#include <stdatomic.h>
#include "esp_heap_caps.h"
#include "miniz.h"

static atomic_int voice_style; // Мужской, нейтральный или женский тембр

void PetVoice_SetStyle(int style)
{
    atomic_store(&voice_style, style);
}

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
extern const uint8_t action_voice_zlib[] asm("_binary_action_voice_zlib_start");
extern const uint8_t action_voice_zlib_end[] asm("_binary_action_voice_zlib_end");

typedef struct {
    unsigned offset; // Смещение сжатого клипа во Flash, байты
    unsigned bytes;  // Размер сжатого клипа, байты
    unsigned frames; // Длина исходного клипа, отсчеты PCM16
} ActionClipInfo_t;

static const ActionClipInfo_t action_clips[ACTION_VOICE_COUNT] = {
#define ACTION_CLIP(name, offset, bytes, frames) [ACTION_VOICE_##name] = {offset, bytes, frames},
#include "action_voice_zlib_data.inc"
#undef ACTION_CLIP
};

static uint8_t *action_pcm;    // Один распакованный клип в PSRAM, владелец — аудиозадача
static size_t action_pcm_size; // Емкость буфера, байты

/* Голосовое подтверждение восстанавливает исходные отсчеты одного клипа. */
void PetVoice_StartAction(PetVoice_t *voice, AudioActionVoice_t action)
{
    if (action <= ACTION_VOICE_NONE || action >= ACTION_VOICE_COUNT)
        return;
    ActionClipInfo_t clip = action_clips[action];
    size_t available = (size_t)(action_voice_zlib_end - action_voice_zlib);
    if (!clip.bytes || !clip.frames || clip.offset > available || clip.bytes > available - clip.offset ||
        clip.frames > SIZE_MAX / 2)
        return;
    *voice = (PetVoice_t){0};
    size_t length = 2 * (size_t)clip.frames;
    if (action_pcm_size < length) {
        uint8_t *buffer = heap_caps_realloc(action_pcm, length, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!buffer)
            return;
        action_pcm = buffer;
        action_pcm_size = length;
    }

    // Временные плоскости дельт и таблицы декодера не занимают стек аудиозадачи.
    uint8_t *planes = heap_caps_malloc(length, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    tinfl_decompressor *decoder = heap_caps_malloc(sizeof(*decoder), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    size_t input = clip.bytes; // Принятые байты сжатого клипа
    size_t output = length;   // Число распакованных байтов
    tinfl_status status = TINFL_STATUS_FAILED;
    if (planes && decoder) {
        tinfl_init(decoder);
        status = tinfl_decompress(decoder, action_voice_zlib + clip.offset, &input,
            planes, planes, &output, TINFL_FLAG_PARSE_ZLIB_HEADER | TINFL_FLAG_USING_NON_WRAPPING_OUTPUT_BUF);
    }
    heap_caps_free(decoder);
    if (status != TINFL_STATUS_DONE || input != clip.bytes || output != length) {
        heap_caps_free(planes);
        return;
    }

    // Суммирование по модулю 65536 возвращает исходный знаковый PCM16.
    uint16_t sample = 0;
    for (unsigned index = 0; index < clip.frames; ++index) {
        sample += (uint16_t)(planes[index] | (planes[clip.frames + index] << 8));
        action_pcm[2 * index] = (uint8_t)sample;
        action_pcm[2 * index + 1] = (uint8_t)(sample >> 8);
    }
    heap_caps_free(planes);
    *voice = (PetVoice_t){ .pcm = action_pcm,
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
    /* Удерживаемое мурчание сохраняет естественный ритм исходной записи. */
    unsigned rate = held && sound == SOUND_PURR ? 100 : 100 + 10 * atomic_load(&voice_style);
    *voice = (PetVoice_t){ .pcm = pet_voice_pcm + 2 * clip.offset, .frames = clip.frames,
        .gain = gain, .rate = rate, .loop = held, .attack = held ? 0 : ATTACK,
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
        const uint8_t *pcm = voice->pcm + 2 * voice->position;
        int32_t sample = (int16_t)(pcm[0] | (pcm[1] << 8));
        if (voice->fraction) {
            unsigned next = voice->position + 1;
            if (next == voice->frames)
                next = voice->loop ? 0 : voice->position;
            const uint8_t *following = voice->pcm + 2 * next;
            int32_t value = (int16_t)(following[0] | (following[1] << 8));
            sample += (value - sample) * (int32_t)voice->fraction / 100;
        }
        unsigned phase = voice->fraction + (voice->rate ? voice->rate : 100);
        voice->position += phase / 100;
        voice->fraction = phase % 100;
        if (voice->attack < ATTACK) {
            sample = sample * (int32_t)voice->attack / ATTACK;
            if (!voice->ending)
                ++voice->attack;
        }
        if (voice->ending)
            sample = sample * (int32_t)--voice->release / (int32_t)voice->release_total;
        output[index++] = sample * (int32_t)voice->gain / 100;
        if (voice->position >= voice->frames && voice->loop)
            voice->position %= voice->frames;
        if (voice->position >= voice->frames || (voice->ending && !voice->release))
            voice->pcm = NULL;
    }
    return index;
}
