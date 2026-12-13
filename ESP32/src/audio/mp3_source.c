#include "mp3_source.h"

#include <limits.h>
#include "esp_audio_simple_dec.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_mp3_dec.h"
#include "mp3_index.h"
#include "src16.h"

/* Кодек принимает короткие блоки независимо от границ кадров MP3. */
enum { INPUT_BYTES = 173, PCM_SAMPLES = 2304, DECODE_CALLS = 8, READ_CALLS = 8 };
enum { SEEK_INPUT_BYTES = 2048, SEEK_PCM = 320, PREROLL_FRAMES = 8, OUTPUT_RATE = 16000 };
enum { STREAM_BAD_FRAMES = 3 }; // Допустимое число подряд отброшенных кадров после начала потока
typedef enum { SEEK_IDLE, SEEK_SCAN, SEEK_DISCARD } SeekStage_t;

typedef struct {
    FILE *file;               // Локальный файл аудиозадачи
    Mp3Index_t *index;         // Опоры от обычного чтения файла
    Mp3IndexScan_t *scan;      // Поиск границы для текущей перемотки
    Mp3IndexPlan_t plan;       // Координаты опоры и начала прогрева
    SeekStage_t stage;        // Операция перед выдачей PCM
    uint32_t file_offset;     // Позиция чтения, байты
    uint32_t recent_offset;   // Смещение последней дальней опоры, байты
    uint32_t recent_frame;    // Номер последней дальней опоры
    uint64_t target;          // Запрошенная позиция, выходные отсчеты 16 кГц
    uint64_t discard;         // Остаток прогрева, выходные отсчеты 16 кГц
    uint16_t phase;           // Сдвиг SRC, 1/160 входного отсчета
    uint8_t input[SEEK_INPUT_BYTES]; // Порция поиска заголовков в PSRAM
} LocalSeek_t;

typedef struct {
    int16_t pcm[PCM_SAMPLES];       // PCM на выровненном адресе выделенного блока, затем моно
    uint8_t input[INPUT_BYTES + 1];  // Сжатые данные и один байт просмотра вперед
} Mp3Buffers_t;

struct Mp3Source {
    Mp3InputRead_t read;                   // Чтение сжатого потока
    void *context;                        // Контекст источника аудиозадачи
    esp_audio_simple_dec_handle_t decoder; // Потоковый декодер
    Mp3Buffers_t *buffers;                 // Рабочие массивы в PSRAM
    LocalSeek_t *seek;                       // Индекс и перемотка локального файла
    Src16_t resampler;                     // Состояние преобразования в 16 кГц
    uint64_t position;                     // Текущая позиция, выходные отсчеты 16 кГц
    unsigned rate;                         // Частота PCM декодера, Гц, ноль до первого кадра
    unsigned channels;                     // Число каналов PCM декодера
    unsigned inputPos;                     // Позиция декодера в сжатом блоке, байты
    unsigned inputCount;                   // Сжатый блок без просмотра вперед, байты
    uint64_t inputBytes;                   // Принятая позиция входа, байты
    unsigned stagedBytes;                 // Накопленные байты с просмотром вперед
    unsigned pcmPos;                       // Позиция в монофоническом блоке, отсчеты
    unsigned pcmCount;                     // Число готовых монофонических отсчетов
    unsigned badFrames;                    // Число пропущенных подряд кадров сетевого потока
    bool inputEnded;                       // Подтвержденный конец входного потока
    bool finished;                         // Последние отсчеты SRC уже получены
    bool failed;                           // Неустранимая ошибка файла или декодера
};

/* Матрица поддерживаемых кодеков не зависит от настроек остальных модулей. */
static bool mp3Registered;

static bool OpenCodec(Mp3Source_t *source)
{
    esp_audio_simple_dec_cfg_t cfg = {
        .dec_type = ESP_AUDIO_SIMPLE_DEC_TYPE_MP3,
        .use_frame_dec = false,
    };
    return esp_audio_simple_dec_open(&cfg, &source->decoder) == ESP_AUDIO_ERR_OK;
}

static bool SeekFile(FILE *file, uint32_t offset)
{
#if LONG_MAX < UINT32_MAX
    if (offset > LONG_MAX)
        return false;
#endif
    return fseek(file, (long)offset, SEEK_SET) == 0;
}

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
    if (!source->buffers || !OpenCodec(source)) {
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
    Mp3Source_t *source = file ? Mp3Source_OpenInput(ReadFile, file) : NULL;
    if (source && ftell(file) == 0) {
        LocalSeek_t *seek = heap_caps_calloc(1, sizeof(*seek), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (seek) {
            seek->index = Mp3Index_Open();
            if (seek->index) {
                seek->file = file;
                source->seek = seek;
            } else {
                heap_caps_free(seek);
            }
        }
    }
    return source;
}

/* Закрытие источника освобождает его память без операций с файлом. */
void Mp3Source_Close(Mp3Source_t *source)
{
    if (!source)
        return;
    if (source->decoder)
        esp_audio_simple_dec_close(source->decoder);
    if (source->seek) {
        Mp3IndexScan_Close(source->seek->scan);
        Mp3Index_Close(source->seek->index);
        heap_caps_free(source->seek);
    }
    heap_caps_free(source->buffers);
    heap_caps_free(source);
}

bool Mp3Source_CanSeek(const Mp3Source_t *source)
{
    Mp3IndexPlan_t info;
    return source && source->seek && Mp3Index_Plan(source->seek->index, 0, 0, &info);
}

bool Mp3Source_Seeking(const Mp3Source_t *source)
{
    return source && source->seek && source->seek->stage != SEEK_IDLE;
}

/* Выбирает опору и оставляет чтение и прогрев следующим блокам аудиозадачи. */
bool Mp3Source_Seek(Mp3Source_t *source, int seconds)
{
    if (!source || !source->seek || !seconds)
        return false;
    LocalSeek_t *seek = source->seek;
    Mp3IndexPlan_t plan;
    if (!Mp3Index_Plan(seek->index, 0, 0, &plan))
        return false;
    uint64_t position = Mp3Source_Position(source);
    int64_t change = (int64_t)position + (int64_t)seconds * OUTPUT_RATE;
    uint64_t target = change < 0 ? 0 : (uint64_t)change;
    uint64_t frame = target * plan.sample_rate / (OUTPUT_RATE * plan.samples_per_frame) + plan.audio_first_frame;
    if (frame >= UINT32_MAX || !Mp3Index_Plan(seek->index, (uint32_t)frame, PREROLL_FRAMES, &plan)) {
        if (!source->inputEnded || seconds < 0)
            return false;
        source->pcmPos = source->pcmCount = 0;
        source->finished = true;
        Mp3IndexScan_Close(seek->scan);
        seek->scan = NULL;
        seek->stage = SEEK_IDLE;
        return true;
    }
    if (seek->recent_frame > plan.frame && seek->recent_frame <= plan.start_frame) {
        plan.frame = seek->recent_frame;
        plan.offset = seek->recent_offset;
    }
    Mp3IndexScan_t *scan = plan.start_frame ? Mp3IndexScan_Open(&plan) : NULL;
    if (plan.start_frame && !scan)
        return false;
    long old = ftell(seek->file);
    uint32_t offset = plan.start_frame ? plan.offset : 0;
    if (!SeekFile(seek->file, offset)) {
        if (old >= 0)
            fseek(seek->file, old, SEEK_SET);
        Mp3IndexScan_Close(scan);
        return false;
    }
    Mp3IndexScan_Close(seek->scan);
    seek->scan = scan;
    seek->plan = plan;
    seek->target = target;
    seek->file_offset = offset;
    seek->stage = SEEK_SCAN;
    return true;
}

/* Обычное чтение пополняет индекс, а повторно прочитанный префикс пропускается. */
static void FeedIndex(LocalSeek_t *seek, const uint8_t *bytes, size_t count, bool ended)
{
    if (!seek || count > UINT32_MAX - seek->file_offset)
        return;
    uint32_t offset = seek->file_offset;
    seek->file_offset += count;
    uint32_t next = Mp3Index_NextOffset(seek->index);
    if (next >= offset && next <= seek->file_offset) {
        size_t skip = next - offset;
        Mp3Index_Feed(seek->index, next, bytes + skip, count - skip, ended);
    }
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
        FeedIndex(source->seek, input + source->stagedBytes, count, ended);
        source->stagedBytes += count;
        source->inputBytes += count;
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
        if (source->seek)
            source->resampler.phase += source->seek->phase;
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
        ESP_LOGW("mp3_source", "Decode failed: status=%d bytes=%llu input=%u consumed=%u pcm=%u eos=%u",
            status, (unsigned long long)source->inputBytes, (unsigned)raw.len, (unsigned)raw.consumed, (unsigned)out.decoded_size, raw.eos);
        source->failed = true;
        return;
    }
    source->inputPos += raw.consumed;
    if (out.decoded_size) {
        if (PreparePcm(source, out.decoded_size)) {
            source->badFrames = 0;
        } else if (source->read != ReadFile && source->rate && source->badFrames < STREAM_BAD_FRAMES) {
            // После неудачного кадра парсер уже перешел к следующему участку MP3.
            if (!source->badFrames)
                ESP_LOGW("mp3_source", "Skipping invalid PCM frame at byte %llu", (unsigned long long)source->inputBytes);
            ++source->badFrames;
        } else {
            ESP_LOGW("mp3_source", "Unsupported decoded PCM format at byte %llu", (unsigned long long)source->inputBytes);
            source->failed = true;
        }
    }
}

/* Ограничение числа вызовов декодера оставляет аудиозадаче время на команды. */
static unsigned ReadPcm(Mp3Source_t *source, int16_t *mono, unsigned capacity, bool *ended, bool *error)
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

/* Новая цепочка декодирования начинается перед искомой точкой. */
static void RestartAt(Mp3Source_t *source, uint32_t offset)
{
    LocalSeek_t *seek = source->seek;
    Mp3IndexScan_Close(seek->scan);
    seek->scan = NULL;
    if (!SeekFile(seek->file, offset)) {
        source->failed = true;
        return;
    }
    esp_audio_simple_dec_close(source->decoder);
    source->decoder = NULL;
    if (!OpenCodec(source)) {
        source->failed = true;
        return;
    }
    source->inputCount = source->inputPos = source->stagedBytes = 0;
    source->inputBytes = offset;
    source->pcmCount = source->pcmPos = 0;
    source->rate = source->channels = 0;
    source->inputEnded = source->finished = source->failed = false;
    seek->file_offset = offset;
    seek->phase = 0;
    seek->discard = seek->target;
    if (seek->plan.start_frame && seek->plan.start_frame >= seek->plan.audio_first_frame) {
        uint64_t first = (uint64_t)(seek->plan.start_frame - seek->plan.audio_first_frame) * seek->plan.samples_per_frame;
        uint64_t scaled = first * OUTPUT_RATE;
        unsigned rate = seek->plan.sample_rate;
        uint64_t grid = (scaled + rate - 1) / rate;
        seek->phase = (uint16_t)((grid * rate - scaled) * SRC16_SOURCE_STEP / OUTPUT_RATE);
        seek->discard = seek->target > grid ? seek->target - grid : 0;
        if (seek->plan.start_frame > seek->recent_frame) {
            seek->recent_frame = seek->plan.start_frame;
            seek->recent_offset = offset;
        }
    }
    seek->stage = SEEK_DISCARD;
}

/* Один блок тракта читает одну порцию заголовков или выдает один шаг прогрева. */
static void ReadSeek(Mp3Source_t *source, bool *ended, bool *error)
{
    LocalSeek_t *seek = source->seek;
    if (seek->stage == SEEK_SCAN) {
        if (!seek->scan) {
            RestartAt(source, 0);
        } else {
            size_t count = fread(seek->input, 1, sizeof(seek->input), seek->file);
            uint32_t found;
            Mp3IndexResult_t result = ferror(seek->file) ? MP3_INDEX_INVALID :
                Mp3IndexScan_Feed(seek->scan, seek->file_offset, seek->input, count, feof(seek->file), &found);
            seek->file_offset += count;
            if (result == MP3_INDEX_FOUND)
                RestartAt(source, found);
            else if (result == MP3_INDEX_END) {
                source->pcmPos = source->pcmCount = 0;
                source->finished = true;
                *ended = true;
            }
            else if (result == MP3_INDEX_INVALID)
                source->failed = true;
        }
    } else {
        int16_t discard[SEEK_PCM];
        unsigned count = seek->discard < SEEK_PCM ? (unsigned)seek->discard : SEEK_PCM;
        seek->discard -= ReadPcm(source, discard, count, ended, error);
        if (!seek->discard) {
            source->position = seek->target;
            seek->stage = SEEK_IDLE;
        }
    }
    *error = source->failed;
    if (*ended || *error)
        seek->stage = SEEK_IDLE;
}

uint64_t Mp3Source_Duration(const Mp3Source_t *source)
{
    return source->seek ? Mp3Index_Duration(source->seek->index) : 0;
}

uint64_t Mp3Source_Position(const Mp3Source_t *source)
{
    return Mp3Source_Seeking(source) ? source->seek->target : source->position;
}

unsigned Mp3Source_Read(Mp3Source_t *source, int16_t *mono, unsigned capacity, bool *ended, bool *error)
{
    if (Mp3Source_Seeking(source)) {
        *ended = false;
        *error = false;
        if (capacity)
            ReadSeek(source, ended, error);
        return 0;
    }
    unsigned count = ReadPcm(source, mono, capacity, ended, error);
    source->position += count;
    return count;
}
