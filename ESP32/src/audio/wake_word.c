#include "audio/wake_word.h"
#include "audio/name_model/name_wake.h"

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_wn_models.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "model_path.h"

#include <stdatomic.h>
#include <string.h>

#ifdef PETBOX_AUDIO_DIAG
#include "esp_timer.h"
#include "mbedtls/base64.h"
#include <stdio.h>
#endif

enum {
    WAKE_FRAME_SAMPLES = 512,    /* Отсчётов PCM в блоке WakeNet10 */
    WAKE_QUEUE_FRAMES = 4,      /* Блоков WakeNet в очереди без ожидания */
    NAME_QUEUE_FRAMES = 16,     // Блоков с учётом обработки предыстории имени
    WAKE_PRIORITY = 2,
    NAME_PRIORITY = 4,
    WAKE_STACK_BYTES = 12288,   /* Стек задачи в PSRAM, байт */
};

typedef struct {
    unsigned generation;                 /* Номер непрерывного потока PCM */
    unsigned personal;                   // Редакция имени, ноль для штатной модели
    bool music;                          // Кадр прошёл музыкальное эхоподавление
    int near_blocks;                     // Признаки внешней речи в порции PCM, -1 без аналоговой опоры
    int16_t samples[WAKE_FRAME_SAMPLES]; /* Отсчёты по порядку поступления */
} WakeFrame;

extern const unsigned char PetBox_WakeModel[];

static const char name[] = "wn10_ru_privetesp";
static QueueHandle_t frames;
static WakeFrame *pending;
static size_t written;
static atomic_uint generation = 1;
static atomic_uint detected;
static atomic_bool ready;
static atomic_uint threshold_percent; // Запрошенный порог WakeNet, сотые доли
static portMUX_TYPE name_guard = portMUX_INITIALIZER_UNLOCKED;
static char configured_name[NAME_WAKE_TEXT_BYTES] = "esp"; // Имя из снимка настроек, UTF-8
static atomic_uint name_revision; // Ноль для штатного имени
static unsigned name_serial;      // Монотонная редакция под name_guard
static unsigned selected_name;    // Редакция имени, выбранная аудиозадачей
static bool selected_music;       // Акустический тракт выбранного имени

void WakeWord_SetName(const char *value)
{
    portENTER_CRITICAL(&name_guard);
    if (strcmp(configured_name, value)) {
        strlcpy(configured_name, value, sizeof(configured_name));
        if (++name_serial == 0)
            ++name_serial;
        atomic_store_explicit(&name_revision, NameWake_Default(configured_name) ? 0 : name_serial, memory_order_release);
    }
    portEXIT_CRITICAL(&name_guard);
}

void WakeWord_SelectPersonal(bool enabled, bool music)
{
    unsigned revision = enabled ? atomic_load_explicit(&name_revision, memory_order_acquire) : 0;
    if (selected_name != revision || (revision && selected_music != music)) {
        selected_name = revision;
        selected_music = music;
        WakeWord_Reset();
    }
}

void WakeWord_SetThreshold(unsigned percent)
{
    unsigned previous = atomic_load_explicit(&threshold_percent, memory_order_relaxed);
    if (previous != percent) {
        atomic_store_explicit(&threshold_percent, percent, memory_order_relaxed);
        // Порог WakeNet не прерывает предысторию имени. Смена модели сбрасывает поток отдельно.
        if (!selected_name)
            WakeWord_Reset();
    }
}

#ifdef PETBOX_AUDIO_DIAG
static atomic_uint reset_count, overflow_count; // Накопленные счётчики аудиозадачи

enum {
    WAKE_TRACE_FRAMES = 96,  // Блоки по 32 мс перед подтверждением обращения
    WAKE_TRACE_BYTES = 192,  // Исходные байты PCM в одной строке журнала
    WAKE_TRACE_STACK = 4096  // Стек фоновой выгрузки, байты
};

typedef struct {
    int16_t ring[WAKE_TRACE_FRAMES][WAKE_FRAME_SAMPLES]; // PCM по блоку и позиции отсчёта
    int16_t snapshot[WAKE_TRACE_FRAMES][WAKE_FRAME_SAMPLES]; // Копия по времени и позиции отсчёта
    TaskHandle_t writer;    // Задача вывода захваченного фрагмента
    atomic_bool occupied; // Снимок передан писателю и ещё недоступен для замены
    unsigned next;         // Индекс следующей порции кольца
    unsigned count;        // Число заполненных порций кольца
    unsigned generation;   // Поколение непрерывного потока
    bool music;           // Режим эхоподавления текущего кольца
    bool analog;          // Аналоговая опора текущего кольца
    unsigned id;           // Номер выгрузки в пределах загрузки
    unsigned frames;       // Число порций в опубликованном снимке
    unsigned name;         // Редакция имени в опубликованном снимке
    unsigned epoch;        // Поколение потока в опубликованном снимке
    const char *mode;     // Метка акустического тракта в опубликованном снимке
    int64_t triggered_ms; // Монотонное время подтверждения детектором, мс
} WakeTrace;

/* Журнал передаёт короткие строки PCM вне задачи распознавания. */
static void WakeTrace_Write(void *argument)
{
    WakeTrace *trace = argument;
    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        unsigned bytes = trace->frames * sizeof(trace->snapshot[0]);
        const unsigned char *pcm = (const unsigned char *)trace->snapshot;
        printf("PETWAKE_BEGIN %u %lld %u %u %s %u\n", trace->id, (long long)trace->triggered_ms,
            trace->epoch, trace->name, trace->mode, bytes);
        for (unsigned offset = 0; offset < bytes; offset += WAKE_TRACE_BYTES) {
            unsigned char encoded[WAKE_TRACE_BYTES * 4 / 3 + 1]; // Base64 одной порции
            unsigned chunk = bytes - offset < WAKE_TRACE_BYTES ? bytes - offset : WAKE_TRACE_BYTES;
            size_t length;
            if (mbedtls_base64_encode(encoded, sizeof(encoded), &length, pcm + offset, chunk))
                break;
            printf("PETWAKE_PCM %u %u %.*s\n", trace->id, offset, (int)length, (const char *)encoded);
        }
        printf("PETWAKE_END %u\n", trace->id);
        fflush(stdout);
        atomic_store_explicit(&trace->occupied, false, memory_order_release);
    }
}

static WakeTrace *WakeTrace_Create(void)
{
    unsigned caps = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
    WakeTrace *trace = heap_caps_calloc(1, sizeof(*trace), caps);
    if (!trace)
        return NULL;
    atomic_init(&trace->occupied, false);
    if (xTaskCreateWithCaps(WakeTrace_Write, "wake_trace", WAKE_TRACE_STACK, trace, 1, &trace->writer, caps) != pdPASS) {
        heap_caps_free(trace);
        return NULL;
    }
    return trace;
}

static void WakeTrace_Append(WakeTrace *trace, const WakeFrame *frame)
{
    if (!trace)
        return;
    bool analog = frame->near_blocks >= 0;
    if (trace->generation != frame->generation || trace->music != frame->music || trace->analog != analog) {
        trace->generation = frame->generation;
        trace->music = frame->music;
        trace->analog = analog;
        trace->next = trace->count = 0;
    }
    memcpy(trace->ring[trace->next], frame->samples, sizeof(frame->samples));
    trace->next = (trace->next + 1) % WAKE_TRACE_FRAMES;
    if (trace->count < WAKE_TRACE_FRAMES)
        ++trace->count;
}

/* Занятый вывод пропускает следующий снимок, не задерживая детектор. */
static void WakeTrace_Publish(WakeTrace *trace, const WakeFrame *frame)
{
    if (!trace || atomic_exchange_explicit(&trace->occupied, true, memory_order_acquire))
        return;
    unsigned first = (trace->next + WAKE_TRACE_FRAMES - trace->count) % WAKE_TRACE_FRAMES;
    unsigned linear = WAKE_TRACE_FRAMES - first;
    if (linear > trace->count)
        linear = trace->count;
    memcpy(trace->snapshot, trace->ring + first, linear * sizeof(trace->ring[0]));
    memcpy(trace->snapshot + linear, trace->ring, (trace->count - linear) * sizeof(trace->ring[0]));
    ++trace->id;
    trace->frames = trace->count;
    trace->name = frame->personal;
    trace->epoch = frame->generation;
    trace->mode = !frame->music ? "quiet" : frame->near_blocks >= 0 ? "music_analog" : "music_digital";
    trace->triggered_ms = esp_timer_get_time() / 1000;
    xTaskNotifyGive(trace->writer);
}

void WakeWord_DiagCounters(unsigned *resets, unsigned *overflows)
{
    *resets = atomic_load_explicit(&reset_count, memory_order_relaxed);
    *overflows = atomic_load_explicit(&overflow_count, memory_order_relaxed);
}
#endif

/* Модель и её состояние принадлежат только задаче распознавания. */
static void WakeWord_Task(void *context)
{
    (void)context;
    srmodel_list_t *models = srmodel_load(PetBox_WakeModel);
    const esp_wn_iface_t *iface = esp_wn_handle_from_name(name);
    model_iface_data_t *model = models && iface ? iface->create(name, DET_MODE_90) : NULL;
    if (!model || iface->get_samp_chunksize(model) != WAKE_FRAME_SAMPLES ||
        iface->get_samp_rate(model) != 16000 || iface->get_channel_num(model) != 1) {
        ESP_LOGE("wake", "WakeNet unavailable or unexpected model input format");
        if (model)
            iface->destroy(model);
        vTaskDeleteWithCaps(NULL);
        return;
    }

#ifdef PETBOX_AUDIO_DIAG
    WakeTrace *trace = WakeTrace_Create();
    if (!trace)
        ESP_LOGW("wake", "Diagnostic wake trace unavailable");
#endif
    ESP_LOGI("wake", "WakeNet ready");
    atomic_store(&ready, true);
    unsigned active = 0;
    unsigned threshold = 0; // Действующий порог, сотые доли
    unsigned applied_name = 0; // Имя, обработанное владельцем модели
    bool name_ready = false;
    bool personal_priority = false;
    WakeFrame frame;
    while (true) {
        if (xQueueReceive(frames, &frame, portMAX_DELAY) != pdTRUE || frame.generation != atomic_load(&generation))
            continue;
        if (!!frame.personal != personal_priority) {
            personal_priority = frame.personal != 0;
            vTaskPrioritySet(NULL, personal_priority ? NAME_PRIORITY : WAKE_PRIORITY);
        }
        if (active != frame.generation) {
            if (active && iface->clean)
                iface->clean(model);
            unsigned requested = atomic_load_explicit(&threshold_percent, memory_order_relaxed);
            if (requested != threshold) {
                bool changed = requested ? iface->set_det_threshold &&
                    iface->set_det_threshold(model, requested / 100.0f, 1) :
                    iface->reset_det_threshold && iface->reset_det_threshold(model);
#ifdef PETBOX_AUDIO_DIAG
                ESP_LOGI("wake", "Threshold request=%u applied=%u actual=%.3f", requested, changed,
                    iface->get_det_threshold ? iface->get_det_threshold(model, 1) : 0.0);
#endif
                if (!changed)
                    ESP_LOGW("wake", "Threshold %u unavailable", requested);
                threshold = requested;
            }
            active = frame.generation;
            if (frame.personal)
                NameWake_Reset();
        }
#ifdef PETBOX_AUDIO_DIAG
        WakeTrace_Append(trace, &frame);
#endif
        bool wake;
        if (frame.personal) {
            if (frame.personal != applied_name) {
                char value[NAME_WAKE_TEXT_BYTES]; // Снимок имени относится к редакции кадра
                portENTER_CRITICAL(&name_guard);
                bool current = frame.personal == atomic_load_explicit(&name_revision, memory_order_relaxed);
                memcpy(value, configured_name, sizeof(value));
                portEXIT_CRITICAL(&name_guard);
                if (!current)
                    continue;
                applied_name = frame.personal;
                name_ready = NameWake_Set(value);
                if (!name_ready)
                    ESP_LOGW("wake", "Personal wake model unavailable");
                else
                    NameWake_Reset();
            }
            wake = name_ready && NameWake_Feed(frame.samples, WAKE_FRAME_SAMPLES, frame.music, frame.near_blocks);
        } else
            wake = iface->detect(model, frame.samples) == WAKENET_DETECTED;
        if (wake) {
            atomic_store(&detected, active);
#ifdef PETBOX_AUDIO_DIAG
            WakeTrace_Publish(trace, &frame);
#endif
        }
    }
}

bool WakeWord_Init(void)
{
    if (frames)
        return true;

    unsigned caps = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
    pending = heap_caps_malloc(sizeof(*pending), caps);
    if (!pending)
        return false;
    frames = xQueueCreateWithCaps(NAME_QUEUE_FRAMES, sizeof(WakeFrame), caps);
    if (!frames) {
        heap_caps_free(pending);
        pending = NULL;
        return false;
    }
    if (xTaskCreateWithCaps(WakeWord_Task, "wake", WAKE_STACK_BYTES, NULL, WAKE_PRIORITY, NULL,
                            caps) != pdPASS) {
        vQueueDeleteWithCaps(frames);
        frames = NULL;
        heap_caps_free(pending);
        pending = NULL;
        return false;
    }
    return true;
}

/* Смена поколения исключает результаты и буферы от предыдущего режима. */
void WakeWord_Reset(void)
{
#ifdef PETBOX_AUDIO_DIAG
    ++reset_count;
#endif
    unsigned next = atomic_load(&generation) + 1;
    atomic_store(&generation, next ? next : 1);
    atomic_store(&detected, 0);
    written = 0;
}

static bool Feed(const int16_t *samples, size_t count, int near_voice)
{
    if (!atomic_load(&ready))
        return false;
    unsigned current = atomic_load(&generation);
    if (atomic_exchange(&detected, 0) == current) {
        WakeWord_Reset();
        return true;
    }

    while (count) {
        if (!written)
            pending->near_blocks = near_voice < 0 ? -1 : 0;
        if (near_voice > 0) {
            ++pending->near_blocks;
            near_voice = 0;
        }
        size_t available = WAKE_FRAME_SAMPLES - written;
        size_t copied = count < available ? count : available;
        memcpy(pending->samples + written, samples, copied * sizeof(*samples));
        written += copied;
        samples += copied;
        count -= copied;
        if (written == WAKE_FRAME_SAMPLES) {
            pending->generation = current;
            pending->personal = selected_name;
            pending->music = selected_music;
            bool queued = (selected_name || uxQueueMessagesWaiting(frames) < WAKE_QUEUE_FRAMES) &&
                xQueueSend(frames, pending, 0) == pdTRUE;
            if (!queued) {
#ifdef PETBOX_AUDIO_DIAG
                ++overflow_count;
#endif
                WakeWord_Reset();
                return false;
            }
            written = 0;
        }
    }
    return false;
}

bool WakeWord_Feed(const int16_t *samples, size_t count)
{
    return Feed(samples, count, -1);
}

bool WakeWord_FeedAnalog(const int16_t *samples, size_t count, bool near_voice)
{
    return Feed(samples, count, near_voice);
}
