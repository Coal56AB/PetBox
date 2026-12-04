#include "speech_interrupt.h"

#include "esp_aec.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_vad.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/queue.h"
#include "freertos/task.h"

#include <stdatomic.h>
#include <string.h>

enum {
    INTERRUPT_RATE = 16000,          // Частота PCM, Гц
    INTERRUPT_BLOCK_MS = 10,        // Длительность блока VAD, мс
    INTERRUPT_AEC_SAMPLES = 512,    // Отсчётов кадра SR_HIGH_PERF
    INTERRUPT_INPUT_BLOCKS = 12,    // Максимум блоков в очереди DSP
    INTERRUPT_HISTORY_BLOCKS = 24,  // Блоков очищенной предыстории
    INTERRUPT_OUTPUT_BLOCKS = 36,   // Предыстория и очередь продолжения, блоки
    INTERRUPT_STACK_BYTES = 8192,   // Стек задачи DSP в PSRAM, байт
    INTERRUPT_WARM_BLOCKS = 24,     // Блоки активного вывода для адаптации фильтра
    INTERRUPT_VOTE_BLOCKS = 20,     // Окно оценки речи, блоки
    INTERRUPT_VOTES_NEEDED = 5,     // Минимум речевых блоков в окне
    INTERRUPT_MIN_RMS = 95,          // Минимальная амплитуда очищенной речи, PCM16
    INTERRUPT_CLIP_LEVEL = 30000,   // Абсолютная амплитуда клиппинга входа, PCM16
    INTERRUPT_CLIPPED_MAX = 3,      // Допустимое число ограниченных отсчётов в блоке
    INTERRUPT_PLATEAU_LEVEL = 22000, // Амплитуда проверки плоской вершины, PCM16
    INTERRUPT_PLATEAU_DELTA = 40,   // Допустимое изменение отсчёта плоской вершины, PCM16
    INTERRUPT_CLIP_TAIL = 3,         // Защитное окно после блока с насыщением, блоки
    INTERRUPT_ACTIVE_REF_RMS = 120, // Среднеквадратичная амплитуда активного вывода, PCM16
    INTERRUPT_DECIMATION = 4,       // Шаг усреднения для оценки корреляции, отсчёты
    INTERRUPT_CORR_BLOCK = SPEECH_INTERRUPT_SAMPLES / INTERRUPT_DECIMATION,
    INTERRUPT_REF_HISTORY = 128,   // Кольцо опорных усреднённых отсчётов, 32 мс
    INTERRUPT_LEAD_BINS = 8,        // 2 мс микрофон опережает оценку времени опоры
    INTERRUPT_LAG_BINS = 80,        // 20 мс остаточного запаздывания эха
};

typedef struct {
    unsigned generation;                              // Номер непрерывной сессии
    int16_t mic[SPEECH_INTERRUPT_SAMPLES];              // Отсчёты микрофона по времени
    int16_t reference[SPEECH_INTERRUPT_SAMPLES];        // Отсчёты синхронного вывода
} InterruptInput_t;

typedef struct {
    unsigned generation;                              // Номер непрерывной сессии
    int16_t samples[SPEECH_INTERRUPT_SAMPLES];          // Очищенные отсчёты по времени
    bool speech;                                      // Речь в очищенном блоке
} InterruptOutput_t;

typedef struct {
    _Alignas(16) int16_t mic[INTERRUPT_AEC_SAMPLES];       // Микрофон, кадр AEC
    _Alignas(16) int16_t reference[INTERRUPT_AEC_SAMPLES]; // Опорный вывод, кадр AEC
    _Alignas(16) int16_t output[INTERRUPT_AEC_SAMPLES];    // Очищенный кадр AEC
    InterruptOutput_t history[INTERRUPT_HISTORY_BLOCKS];  // Кольцо по порядку времени
    InterruptOutput_t block;                            // Сборка блока VAD
    unsigned filled;                                    // Отсчёты текущего кадра AEC
    unsigned block_samples;                             // Отсчёты текущего блока VAD
    unsigned history_next;                              // Позиция следующего блока в кольце
    unsigned history_count;                             // Сохранённые блоки кольца
    uint64_t clean_power;                                // Сумма квадратов очищенных отсчётов
    uint64_t echo_power;                                 // Сумма квадратов удалённого компонента
    uint64_t reference_power;                            // Сумма квадратов отсчётов вывода
    float recent_echo_power;                             // Спадающий максимум энергии недавнего эха
    float residual_ratio;                                // Оценка отношения остатка AEC к удалённому эху
    int16_t near_short[INTERRUPT_CORR_BLOCK];              // Усреднённые отсчёты очищенного блока
    int16_t ref_short[INTERRUPT_REF_HISTORY];              // Кольцо усреднённых отсчётов вывода
    unsigned ref_next;                                   // Позиция записи в кольце опоры
    unsigned ref_count;                                  // Число действительных отсчётов в кольце опоры
    int mic_previous;                                    // Предыдущий отсчёт микрофона, PCM16
    int near_sum, ref_sum;                               // Суммы незавершённой группы усреднения
    unsigned clipped;                                    // Ограниченные отсчёты микрофона в блоке
    unsigned clip_tail;                                  // Оставшиеся защитные блоки после насыщения
    unsigned warm;                                       // Оставшиеся блоки адаптации
    unsigned votes;                                      // Речь по возрасту блока, младший бит новый
    bool triggered;                                      // История опубликована в этой сессии
#ifdef PETBOX_SPEECH_INTERRUPT_DIAG
    unsigned blocks, active, speech, coherent, clipped_blocks, low_margin, near_blocks; // Счётчики решения
    float max_corr, max_margin;                          // Пики корреляции в квадрате и отношения остатка к порогу
    unsigned last_clean, last_echo;                      // Средняя мощность последнего блока PCM16
#endif
} InterruptWorker_t;

static QueueHandle_t input_frames, output_frames;
static atomic_uint generation = 1;
static atomic_uint detected, broken;
static atomic_bool ready;
static unsigned reading;
static const unsigned caps = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;

static void ClearBlock(InterruptWorker_t *worker)
{
    worker->clean_power = 0;
    worker->echo_power = 0;
    worker->reference_power = 0;
    worker->near_sum = worker->ref_sum = 0;
    worker->clipped = 0;
    worker->block_samples = 0;
}

/* Состояние фильтра сохраняется, а пороги и фрагменты прошлого ответа сбрасываются. */
static void StartStream(InterruptWorker_t *worker, unsigned current)
{
    ClearBlock(worker);
    worker->block.generation = current;
    worker->filled = 0;
    worker->history_next = 0;
    worker->history_count = 0;
    worker->votes = 0;
    worker->mic_previous = 0;
    worker->clip_tail = 0;
    worker->ref_next = worker->ref_count = 0;
    worker->recent_echo_power = 0.0f;
    worker->residual_ratio = 0.01f;
    worker->warm = INTERRUPT_WARM_BLOCKS;
    worker->triggered = false;
#ifdef PETBOX_SPEECH_INTERRUPT_DIAG
    worker->blocks = worker->active = worker->speech = worker->coherent = worker->clipped_blocks = 0;
    worker->low_margin = worker->near_blocks = 0;
    worker->max_corr = worker->max_margin = 0.0f;
    worker->last_clean = worker->last_echo = 0;
#endif
}

static bool Send(InterruptOutput_t *block)
{
    if (block->generation != atomic_load(&generation))
        return false;
    if (xQueueSend(output_frames, block, 0) == pdTRUE)
        return true;
    atomic_store(&broken, block->generation);
    return false;
}

/* На каждой задержке сравнивается общая часть блока и фактически прошедшего вывода. */
static float PeakCorrelation(const InterruptWorker_t *worker)
{
    float peak = 0.0f;
    for (int lag = -INTERRUPT_LEAD_BINS; lag <= INTERRUPT_LAG_BINS; ++lag) {
        int first = lag < 0 ? -lag : 0;
        int last = INTERRUPT_CORR_BLOCK;
        if (INTERRUPT_CORR_BLOCK + lag > (int)worker->ref_count)
            first = INTERRUPT_CORR_BLOCK + lag - worker->ref_count;
        if (last - first < INTERRUPT_CORR_BLOCK - INTERRUPT_LEAD_BINS)
            continue;
        int64_t dot = 0;
        uint64_t clean = 0, reference = 0;
        for (int sample = first; sample < last; ++sample) {
            unsigned index = (worker->ref_next + INTERRUPT_REF_HISTORY - INTERRUPT_CORR_BLOCK +
                sample - lag) % INTERRUPT_REF_HISTORY;
            int near = worker->near_short[sample];
            int ref = worker->ref_short[index];
            dot += near * ref;
            clean += near * near;
            reference += ref * ref;
        }
        if (clean && reference >= (unsigned)(last - first) * INTERRUPT_ACTIVE_REF_RMS * INTERRUPT_ACTIVE_REF_RMS) {
            float cross = (float)dot;
            float ratio = cross * cross / ((float)clean * (float)reference);
            if (ratio > peak)
                peak = ratio;
        }
    }
    return peak;
}

#ifdef PETBOX_SPEECH_INTERRUPT_DIAG
static void Report(const InterruptWorker_t *worker, const char *event)
{
    ESP_LOGI("interrupt", "%s gen=%u blocks=%u ref=%u warm=%u vad=%u coherent=%u clip=%u low_margin=%u near=%u "
        "corr_x1000=%u margin_x100=%u ratio_x1000=%u clean_power=%u echo_power=%u",
        event, worker->block.generation, worker->blocks, worker->active, worker->warm, worker->speech,
        worker->coherent, worker->clipped_blocks, worker->low_margin, worker->near_blocks,
        (unsigned)(worker->max_corr * 1000), (unsigned)(worker->max_margin * 100),
        (unsigned)(worker->residual_ratio * 1000), worker->last_clean, worker->last_echo);
}
#endif

/* Голос должен выделяться над измеренным остатком динамика и не повторять его форму. */
static void CompleteBlock(InterruptWorker_t *worker, vad_handle_t vad)
{
    unsigned current = worker->block.generation;
    bool speech = vad_process(vad, worker->block.samples, INTERRUPT_RATE, INTERRUPT_BLOCK_MS) == VAD_SPEECH;
    if (worker->triggered) {
        worker->block.speech = speech && PeakCorrelation(worker) < 0.38f;
        Send(&worker->block);
        return;
    }

    bool reference_active = worker->reference_power >=
        SPEECH_INTERRUPT_SAMPLES * INTERRUPT_ACTIVE_REF_RMS * INTERRUPT_ACTIVE_REF_RMS;
    bool saturated = worker->clipped > INTERRUPT_CLIPPED_MAX;
    if (saturated)
        worker->clip_tail = INTERRUPT_CLIP_TAIL;
    else if (worker->clip_tail)
        --worker->clip_tail;
    float peak_corr = speech ? PeakCorrelation(worker) : 0.0f;
    bool coherent_echo = peak_corr >= 0.38f;
    float echo = (float)worker->echo_power;
    float residual = (float)worker->clean_power;
    float decayed = worker->recent_echo_power * 0.88f;
    worker->recent_echo_power = echo > decayed ? echo : decayed;
    bool warming = worker->warm != 0;
    if (reference_active && !saturated && echo >= SPEECH_INTERRUPT_SAMPLES * INTERRUPT_MIN_RMS * INTERRUPT_MIN_RMS &&
        (warming || coherent_echo || !speech)) {
        float sample = residual / echo;
        if (sample < 0.005f)
            sample = 0.005f;
        if (sample > 0.18f)
            sample = 0.18f;
        worker->residual_ratio += (sample - worker->residual_ratio) * 0.125f;
    }
    if (warming && reference_active && !saturated)
        --worker->warm;

    float echo_floor = worker->recent_echo_power * worker->residual_ratio * 3.5f;
    float minimum = SPEECH_INTERRUPT_SAMPLES * INTERRUPT_MIN_RMS * INTERRUPT_MIN_RMS;
    float threshold = echo_floor > minimum ? echo_floor : minimum;
    bool near_end = !warming && speech && !coherent_echo && !worker->clip_tail && residual > threshold;
    worker->block.speech = speech && !coherent_echo;
    worker->history[worker->history_next] = worker->block;
    worker->history_next = (worker->history_next + 1) % INTERRUPT_HISTORY_BLOCKS;
    if (worker->history_count < INTERRUPT_HISTORY_BLOCKS)
        ++worker->history_count;
#ifdef PETBOX_SPEECH_INTERRUPT_DIAG
    ++worker->blocks;
    worker->active += reference_active;
    worker->speech += speech;
    worker->coherent += coherent_echo;
    worker->clipped_blocks += saturated;
    worker->low_margin += speech && residual <= threshold;
    worker->near_blocks += near_end;
    if (peak_corr > worker->max_corr)
        worker->max_corr = peak_corr;
    if (residual / threshold > worker->max_margin)
        worker->max_margin = residual / threshold;
    worker->last_clean = worker->clean_power / SPEECH_INTERRUPT_SAMPLES;
    worker->last_echo = worker->echo_power / SPEECH_INTERRUPT_SAMPLES;
    if (worker->blocks % 30 == 0)
        Report(worker, "watch");
#endif
    if (saturated)
        worker->votes = 0;
    worker->votes = ((worker->votes << 1) | near_end) & ((1u << INTERRUPT_VOTE_BLOCKS) - 1);
    if (!near_end || __builtin_popcount(worker->votes) < INTERRUPT_VOTES_NEEDED)
        return;

    unsigned oldest = (worker->history_next + INTERRUPT_HISTORY_BLOCKS - worker->history_count) %
        INTERRUPT_HISTORY_BLOCKS;
    for (unsigned index = 0; index < worker->history_count; ++index) {
        if (!Send(&worker->history[(oldest + index) % INTERRUPT_HISTORY_BLOCKS]))
            return;
    }
    worker->triggered = true;
#ifdef PETBOX_SPEECH_INTERRUPT_DIAG
    Report(worker, "trigger");
#endif
    atomic_store(&detected, current);
}

static void CleanFrame(InterruptWorker_t *worker, aec_handle_t *aec, vad_handle_t vad)
{
    aec_process(aec, worker->mic, worker->reference, worker->output);
    for (unsigned i = 0; i < INTERRUPT_AEC_SAMPLES; ++i) {
        int clean = worker->output[i];
        int ref = worker->reference[i];
        int mic = worker->mic[i];
        int echo = mic - clean;
        unsigned position = worker->block_samples++;
        worker->block.samples[position] = clean;
        worker->clean_power += clean * clean;
        worker->reference_power += ref * ref;
        worker->echo_power += (int64_t)echo * echo;
        worker->near_sum += clean;
        worker->ref_sum += ref;
        if (worker->block_samples % INTERRUPT_DECIMATION == 0) {
            worker->near_short[position / INTERRUPT_DECIMATION] = worker->near_sum / INTERRUPT_DECIMATION;
            worker->ref_short[worker->ref_next] = worker->ref_sum / INTERRUPT_DECIMATION;
            worker->near_sum = worker->ref_sum = 0;
            worker->ref_next = (worker->ref_next + 1) % INTERRUPT_REF_HISTORY;
            if (worker->ref_count < INTERRUPT_REF_HISTORY)
                ++worker->ref_count;
        }
        int delta = mic - worker->mic_previous;
        bool plateau = (mic >= INTERRUPT_PLATEAU_LEVEL || mic <= -INTERRUPT_PLATEAU_LEVEL) &&
            delta >= -INTERRUPT_PLATEAU_DELTA && delta <= INTERRUPT_PLATEAU_DELTA;
        if (plateau || mic >= INTERRUPT_CLIP_LEVEL || mic <= -INTERRUPT_CLIP_LEVEL)
            ++worker->clipped;
        worker->mic_previous = mic;
        if (worker->block_samples == SPEECH_INTERRUPT_SAMPLES) {
            CompleteBlock(worker, vad);
            ClearBlock(worker);
        }
    }
}

static void ProcessInput(InterruptWorker_t *worker, const InterruptInput_t *input, aec_handle_t *aec, vad_handle_t vad)
{
    unsigned offset = 0;
    while (offset < SPEECH_INTERRUPT_SAMPLES) {
        unsigned count = SPEECH_INTERRUPT_SAMPLES - offset;
        unsigned space = INTERRUPT_AEC_SAMPLES - worker->filled;
        if (count > space)
            count = space;
        memcpy(worker->mic + worker->filled, input->mic + offset, count * sizeof(*input->mic));
        memcpy(worker->reference + worker->filled, input->reference + offset, count * sizeof(*input->reference));
        offset += count;
        worker->filled += count;
        if (worker->filled == INTERRUPT_AEC_SAMPLES) {
            CleanFrame(worker, aec, vad);
            worker->filled = 0;
        }
    }
}

static void InterruptTask(void *context)
{
    (void)context;
    InterruptWorker_t *worker = heap_caps_aligned_alloc(16, sizeof(*worker), caps);
    aec_config_t config = {
        .mic_num = 1, .ref_num = 1, .out_num = 1, .filter_length = 4, .sample_rate = INTERRUPT_RATE,
        .caps = caps, .mode = AEC_MODE_SR_HIGH_PERF, .nlp_level = AEC_NLP_LEVEL_NORMAL,
    };
    aec_handle_t *aec = worker ? aec_create_from_config(&config) : NULL;
    vad_handle_t vad = aec ? vad_create(VAD_MODE_3) : NULL;
    if (!vad || aec_get_chunksize(aec) != INTERRUPT_AEC_SAMPLES) {
        ESP_LOGW("interrupt", "Speech interruption DSP unavailable");
        if (vad)
            vad_destroy(vad);
        if (aec)
            aec_destroy(aec);
        heap_caps_free(worker);
        vTaskDeleteWithCaps(NULL);
        return;
    }
    StartStream(worker, 0);
    atomic_store(&ready, true);

    InterruptInput_t input;
    while (true) {
        if (xQueueReceive(input_frames, &input, portMAX_DELAY) != pdTRUE || input.generation != atomic_load(&generation))
            continue;
        if (input.generation != worker->block.generation)
            StartStream(worker, input.generation);
        ProcessInput(worker, &input, aec, vad);
    }
}

bool SpeechInterrupt_Init(void)
{
    if (input_frames)
        return true;
    input_frames = xQueueCreateWithCaps(INTERRUPT_INPUT_BLOCKS, sizeof(InterruptInput_t), caps);
    output_frames = xQueueCreateWithCaps(INTERRUPT_OUTPUT_BLOCKS, sizeof(InterruptOutput_t), caps);
    if (input_frames && output_frames &&
        xTaskCreateWithCaps(InterruptTask, "speech_interrupt", INTERRUPT_STACK_BYTES, NULL, 2, NULL, caps) == pdPASS)
        return true;
    if (input_frames)
        vQueueDeleteWithCaps(input_frames);
    if (output_frames)
        vQueueDeleteWithCaps(output_frames);
    input_frames = output_frames = NULL;
    return false;
}

void SpeechInterrupt_Reset(void)
{
    unsigned next = atomic_load(&generation) + 1;
    atomic_store(&generation, next ? next : 1);
    atomic_store(&detected, 0);
    atomic_store(&broken, 0);
    reading = 0;
    if (input_frames)
        xQueueReset(input_frames);
    if (output_frames)
        xQueueReset(output_frames);
}

bool SpeechInterrupt_Feed(const int16_t mic[SPEECH_INTERRUPT_SAMPLES],
    const int16_t reference[SPEECH_INTERRUPT_SAMPLES])
{
    if (!atomic_load(&ready))
        return false;
    InterruptInput_t input;
    input.generation = atomic_load(&generation);
    if (atomic_load(&broken) != input.generation) {
        memcpy(input.mic, mic, sizeof(input.mic));
        memcpy(input.reference, reference, sizeof(input.reference));
        if (xQueueSend(input_frames, &input, 0) == pdTRUE)
            return true;
    }
    SpeechInterrupt_Reset();
    return false;
}

bool SpeechInterrupt_Triggered(void)
{
    unsigned current = atomic_load(&generation);
    if (atomic_exchange(&detected, 0) != current || atomic_load(&broken) == current)
        return false;
    reading = current;
    return true;
}

bool SpeechInterrupt_Read(int16_t clean[SPEECH_INTERRUPT_SAMPLES], bool *speech)
{
    if (!reading || atomic_load(&broken) == reading)
        return false;
    InterruptOutput_t block;
    while (xQueueReceive(output_frames, &block, 0) == pdTRUE) {
        if (block.generation != reading)
            continue;
        memcpy(clean, block.samples, sizeof(block.samples));
        if (speech)
            *speech = block.speech;
        return true;
    }
    return false;
}
