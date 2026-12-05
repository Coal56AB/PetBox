#include "wav_source.h"

#include <limits.h>
#include <stdlib.h>
#include <string.h>

#include "src16.h"
#include "wav.h"

/* Кадры входного буфера укладываются в один блок вывода при 48 кГц */
enum { PCM_BLOCK_FRAMES = 480, OUTPUT_RATE = 16000 };

struct WavSource {
    int16_t pcm[2 * PCM_BLOCK_FRAMES]; // Вход по отсчету и каналу, затем моно и выходной хвост
    FILE *file;                      // Прежний файл аудиозадачи
    Src16_t resampler;                // Фаза и фильтры преобразования
    long data_start;                  // Начало секции данных, байты от начала файла
    uint64_t output_count;            // Длительность в выходных отсчетах на 16 кГц
    uint64_t output_pos;              // Позиция после последнего выдаваемого отсчета на 16 кГц
    uint32_t frames;                  // Общая длина секции данных, входные кадры
    unsigned rate;                   // Частота PCM файла, Гц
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
    long data_start = ftell(file);
    if (data_start < 0)
        return NULL;
    WavSource_t *source = calloc(1, sizeof(*source));
    if (!source)
        return NULL;
    if (!Src16_Init(&source->resampler, info.rate)) {
        free(source);
        return NULL;
    }
    source->file = file;
    source->data_start = data_start;
    source->output_count = ((uint64_t)info.frames * OUTPUT_RATE + info.rate - 1) / info.rate;
    source->frames = info.frames;
    source->rate = info.rate;
    source->channels = info.channels;
    source->remaining = info.frames;
    return source;
}

void WavSource_Close(WavSource_t *source)
{
    free(source);
}

uint64_t WavSource_Position(const WavSource_t *source)
{
    return source->output_pos;
}

uint64_t WavSource_Duration(const WavSource_t *source)
{
    return source->output_count;
}

bool WavSource_Seek(WavSource_t *source, int seconds)
{
    int64_t requested = (int64_t)source->output_pos + (int64_t)seconds * OUTPUT_RATE;
    uint64_t target = requested < 0 ? 0 : (uint64_t)requested;
    if (target > source->output_count)
        target = source->output_count;
    if (target == source->output_pos && !source->failed)
        return true;

    uint64_t scaled = target * source->rate;
    bool at_end = target == source->output_count;
    uint32_t frame = at_end ? source->frames : (uint32_t)(scaled / OUTPUT_RATE);
    uint64_t offset = (uint64_t)source->data_start + (uint64_t)frame * source->channels * sizeof(*source->pcm);
    if (offset > LONG_MAX)
        return false;

    Src16_t reset;
    if (!Src16_Init(&reset, source->rate) || fseek(source->file, (long)offset, SEEK_SET) != 0)
        return false;
    /* Дробная часть кадра возвращает выход на исходную сетку 16 кГц */
    reset.phase += (scaled % OUTPUT_RATE) * SRC16_SOURCE_STEP / OUTPUT_RATE;
    clearerr(source->file);
    source->resampler = reset;
    source->output_pos = target;
    source->remaining = source->frames - frame;
    source->pcm_pos = 0;
    source->pcm_count = 0;
    source->finished = at_end;
    source->failed = false;
    return true;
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
    source->output_pos += written;
    *error = source->failed;
    *ended = source->finished && source->pcm_pos == source->pcm_count;
    return written;
}
