#include "mp3_source.h"

#include "esp_audio_simple_dec.h"
#include "esp_heap_caps.h"
#include "esp_mp3_dec.h"
#include "src16.h"

/* Кодек принимает короткие блоки независимо от границ кадров MP3. */
enum { INPUT_BYTES = 173, PCM_SAMPLES = 2304, DECODE_CALLS = 8, READ_CALLS = 8 };

typedef struct {
    int16_t pcm[PCM_SAMPLES];       // PCM на выровненном адресе выделенного блока, затем моно
    uint8_t input[INPUT_BYTES + 1];  // Сжатые данные и один байт просмотра вперед
} Mp3Buffers_t;

struct Mp3Source {
    Mp3InputRead_t read;                   // Чтение сжатого потока
    void *context;                        // Контекст источника аудиозадачи
    esp_audio_simple_dec_handle_t decoder; // Потоковый декодер
    Mp3Buffers_t *buffers;                 // Рабочие массивы в PSRAM
    Src16_t resampler;                     // Состояние преобразования в 16 кГц
    unsigned rate;                         // Частота PCM декодера, Гц, ноль до первого кадра
    unsigned channels;                     // Число каналов PCM декодера
    unsigned inputPos;                     // Позиция декодера в сжатом блоке, байты
    unsigned inputCount;                   // Сжатый блок без просмотра вперед, байты
    unsigned stagedBytes;                 // Накопленные байты с просмотром вперед
    unsigned pcmPos;                       // Позиция в монофоническом блоке, отсчеты
    unsigned pcmCount;                     // Число готовых монофонических отсчетов
    bool inputEnded;                       // Подтвержденный конец входного потока
    bool finished;                         // Последние отсчеты SRC уже получены
    bool failed;                           // Неустранимая ошибка файла или декодера
};

/* Матрица поддерживаемых кодеков не зависит от настроек остальных модулей. */
static bool mp3Registered;

/* Открытие сохраняет источник и выделяет рабочие массивы для одного потока. */
Mp3Source_t *Mp3Source_OpenInput(Mp3InputRead_t read, void *context)
{
    if (!read)
        return NULL;
    if (!mp3Registered) {
        if (esp_mp3_dec_register() != ESP_AUDIO_ERR_OK)
            return NULL;
        mp3Registered = true;
    }

    Mp3Source_t *source = heap_caps_calloc(1, sizeof(*source), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (!source)
        return NULL;
    source->read = read;
    source->context = context;
    source->buffers = heap_caps_malloc(sizeof(*source->buffers), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    esp_audio_simple_dec_cfg_t cfg = {
        .dec_type = ESP_AUDIO_SIMPLE_DEC_TYPE_MP3,
        .use_frame_dec = false,
    };
    if (!source->buffers || esp_audio_simple_dec_open(&cfg, &source->decoder) != ESP_AUDIO_ERR_OK) {
        Mp3Source_Close(source);
        return NULL;
    }
    return source;
}

/* Файловый ввод использует тот же буфер, что и потоковый. */
static size_t ReadFile(void *context, uint8_t *dst, size_t capacity, bool *ended, bool *error)
{
    FILE *file = context;
    size_t count = fread(dst, 1, capacity, file);
    *ended = feof(file) != 0;
    *error = ferror(file) != 0;
    return count;
}

Mp3Source_t *Mp3Source_Open(FILE *file)
{
    return file ? Mp3Source_OpenInput(ReadFile, file) : NULL;
}

/* Закрытие источника освобождает его память без операций с файлом. */
void Mp3Source_Close(Mp3Source_t *source)
{
    if (!source)
        return;
    if (source->decoder)
        esp_audio_simple_dec_close(source->decoder);
    heap_caps_free(source->buffers);
    heap_caps_free(source);
}

/* Блок готов после просмотра следующего байта или подтверждения конца потока. */
static bool FillInput(Mp3Source_t *source, unsigned *calls)
{
    uint8_t *input = source->buffers->input;
    if (source->inputCount) {
        source->stagedBytes -= source->inputCount;
        if (source->stagedBytes)
            input[0] = input[INPUT_BYTES];
        source->inputPos = 0;
        source->inputCount = 0;
    }

    while (!source->inputEnded && source->stagedBytes < INPUT_BYTES + 1 && *calls < READ_CALLS) {
        size_t limit = INPUT_BYTES + 1 - source->stagedBytes;
        bool ended = false, error = false;
        ++*calls;
        size_t count = source->read(source->context, input + source->stagedBytes, limit, &ended, &error);
        if (error || count > limit) {
            source->failed = true;
            return false;
        }
        source->stagedBytes += count;
        source->inputEnded = ended;
        if (!count && !ended)
            return false;
    }
    if (!source->inputEnded && source->stagedBytes < INPUT_BYTES + 1)
        return false;

    source->inputCount = source->stagedBytes > INPUT_BYTES ? INPUT_BYTES : source->stagedBytes;
    return true;
}

/* Усреднение каналов в расширенной разрядности готовит кадр для SRC на месте. */
static bool PreparePcm(Mp3Source_t *source, unsigned bytes)
{
    esp_audio_simple_dec_info_t info = {0};
    if (esp_audio_simple_dec_get_info(source->decoder, &info) != ESP_AUDIO_ERR_OK ||
        info.bits_per_sample != 16 || (info.channel != 1 && info.channel != 2) ||
        bytes % (info.channel * sizeof(int16_t)))
        return false;
    if (!source->rate) {
        if (!Src16_Init(&source->resampler, info.sample_rate))
            return false;
        source->rate = info.sample_rate;
        source->channels = info.channel;
    }
    if (source->rate != info.sample_rate || source->channels != info.channel)
        return false;

    source->pcmPos = 0;
    source->pcmCount = bytes / (info.channel * sizeof(int16_t));
    if (info.channel == 2)
        Src16_MixStereo(source->buffers->pcm, source->pcmCount);
    return true;
}

/* Декодер получает прежние байты, пока не сообщит об их потреблении. */
static void Decode(Mp3Source_t *source)
{
    esp_audio_simple_dec_raw_t raw = {
        .buffer = source->buffers->input + source->inputPos,
        .len = source->inputCount - source->inputPos,
        .eos = source->inputEnded && source->stagedBytes == source->inputCount,
    };
    esp_audio_simple_dec_out_t out = {
        .buffer = (uint8_t *)source->buffers->pcm,
        .len = sizeof(source->buffers->pcm),
    };
    esp_audio_err_t status = esp_audio_simple_dec_process(source->decoder, &raw, &out);
    if (status == ESP_AUDIO_ERR_DATA_LACK && raw.eos && source->rate && !out.decoded_size) {
        // Полные кадры уже готовы, остаток последнего кадра отсутствует.
        source->inputPos = source->inputCount;
        return;
    }
    if (status != ESP_AUDIO_ERR_OK || raw.consumed > raw.len || out.decoded_size > out.len ||
        (!raw.consumed && !out.decoded_size)) {
        source->failed = true;
        return;
    }
    source->inputPos += raw.consumed;
    if (out.decoded_size)
        source->failed = !PreparePcm(source, out.decoded_size);
}

/* Ограничение числа вызовов декодера оставляет аудиозадаче время на команды. */
unsigned Mp3Source_Read(Mp3Source_t *source, int16_t *mono, unsigned capacity, bool *ended, bool *error)
{
    unsigned written = 0;
    unsigned decodeCalls = 0, readCalls = 0;
    while (written < capacity && !source->failed) {
        int16_t *pcm = source->buffers->pcm;
        if (source->pcmPos < source->pcmCount) {
            if (source->finished) {
                mono[written++] = pcm[source->pcmPos++];
            } else {
                size_t produced;
                size_t consumed = Src16_Process(&source->resampler, pcm + source->pcmPos,
                    source->pcmCount - source->pcmPos, mono + written, capacity - written, &produced);
                source->pcmPos += consumed;
                written += produced;
                source->failed = !consumed && !produced;
            }
        } else if (source->finished) {
            break;
        } else {
            if (decodeCalls == DECODE_CALLS)
                break;
            if (source->inputPos == source->inputCount && !FillInput(source, &readCalls))
                break;
            if (source->inputCount) {
                ++decodeCalls;
                Decode(source);
            } else {
                /* Конец подтвержден входом, пустой вызов декодера не нужен. */
                source->failed = !source->rate;
                source->finished = !source->failed;
                source->pcmPos = 0;
                source->pcmCount = source->finished ? Src16_Finish(&source->resampler, pcm) : 0;
            }
        }
    }

    *ended = source->finished && source->pcmPos == source->pcmCount;
    *error = source->failed;
    return written;
}
