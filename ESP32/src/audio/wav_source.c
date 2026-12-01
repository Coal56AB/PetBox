#include "wav_source.h"

#include <stdlib.h>
#include <string.h>

#include "src16.h"
#include "wav.h"

/* Кадры входного буфера укладываются в один блок вывода при 48 кГц */
enum { PCM_BLOCK_FRAMES = 480 };

struct WavSource {
    int16_t pcm[2 * PCM_BLOCK_FRAMES]; // Вход по отсчету и каналу, затем моно и выходной хвост
    FILE *file;                      // Прежний файл аудиозадачи
    Src16_t resampler;                // Фаза и фильтры преобразования
    unsigned channels;               // Число каналов в кадре
    uint32_t remaining;               // Еще не прочитанные кадры секции данных
    unsigned pcm_pos;                // Позиция в отложенном буфере, отсчеты
    unsigned pcm_count;              // Число отсчетов в отложенном буфере
    bool finished;                   // Фильтр завершен, возможен выходной хвост
    bool failed;                     // Чтение или преобразование прервано ошибкой
};

WavSource_t *WavSource_Open(FILE *file)
{
    WavPcmInfo_t info;
    if (!Wav_OpenMusic(file, &info))
        return NULL;
    WavSource_t *source = calloc(1, sizeof(*source));
    if (!source)
        return NULL;
    if (!Src16_Init(&source->resampler, info.rate)) {
        free(source);
        return NULL;
    }
    source->file = file;
    source->channels = info.channels;
    source->remaining = info.frames;
    return source;
}

void WavSource_Close(WavSource_t *source)
{
    free(source);
}

/* Штатный little endian PCM16 помещается в выровненный буфер кадров */
static void ReadBlock(WavSource_t *source)
{
    unsigned count = source->remaining < PCM_BLOCK_FRAMES ? source->remaining : PCM_BLOCK_FRAMES;
    size_t read = fread(source->pcm, source->channels * sizeof(*source->pcm), count, source->file);
    if (read != count || ferror(source->file)) {
        source->failed = true;
        return;
    }
    if (source->channels == 2)
        Src16_MixStereo(source->pcm, count);
    source->remaining -= count;
    source->pcm_pos = 0;
    source->pcm_count = count;
}

unsigned WavSource_Read(WavSource_t *source, int16_t *mono, unsigned capacity, bool *ended, bool *error)
{
    unsigned written = 0;
    while (!source->failed) {
        if (source->pcm_pos == source->pcm_count) {
            if (source->finished)
                break;
            if (!source->remaining) {
                /* Хвост остается доступным при точно заполненном выходном буфере */
                source->pcm_pos = 0;
                source->pcm_count = Src16_Finish(&source->resampler, source->pcm);
                source->finished = true;
            }
            else if (written == capacity)
                break;
            else
                ReadBlock(source);
            continue;
        }
        if (written == capacity)
            break;
        unsigned count = source->pcm_count - source->pcm_pos;
        if (source->finished) {
            unsigned available = capacity - written;
            if (count > available)
                count = available;
            memcpy(mono + written, source->pcm + source->pcm_pos, count * sizeof(*mono));
            source->pcm_pos += count;
            written += count;
        }
        else {
            size_t produced;
            size_t consumed = Src16_Process(&source->resampler, source->pcm + source->pcm_pos,
                count, mono + written, capacity - written, &produced);
            source->pcm_pos += consumed;
            written += produced;
            source->failed = !consumed && !produced;
        }
    }
    *error = source->failed;
    *ended = source->finished && source->pcm_pos == source->pcm_count;
    return written;
}
