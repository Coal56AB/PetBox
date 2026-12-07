#include "audio/wake_word.h"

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

enum {
    WAKE_FRAME_SAMPLES = 512,    /* Отсчётов PCM в блоке WakeNet10 */
    WAKE_QUEUE_FRAMES = 4,      /* Блоков в очереди без ожидания */
    WAKE_STACK_BYTES = 12288,   /* Стек задачи в PSRAM, байт */
};

typedef struct {
    unsigned generation;                 /* Номер непрерывного потока PCM */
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

void WakeWord_SetThreshold(unsigned percent)
{
    unsigned previous = atomic_load_explicit(&threshold_percent, memory_order_relaxed);
    if (previous != percent) {
        atomic_store_explicit(&threshold_percent, percent, memory_order_relaxed);
        WakeWord_Reset();
    }
}

#ifdef PETBOX_AUDIO_DIAG
static unsigned reset_count, overflow_count; // Накопленные счётчики аудиозадачи

void WakeWord_DiagCounters(unsigned *resets, unsigned *overflows)
{
    *resets = reset_count;
    *overflows = overflow_count;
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

    ESP_LOGI("wake", "WakeNet ready");
    atomic_store(&ready, true);
    unsigned active = 0;
    unsigned threshold = 0; // Действующий порог, сотые доли
    WakeFrame frame;
    while (true) {
        if (xQueueReceive(frames, &frame, portMAX_DELAY) != pdTRUE || frame.generation != atomic_load(&generation))
            continue;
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
        }
        if (iface->detect(model, frame.samples) == WAKENET_DETECTED)
            atomic_store(&detected, active);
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
    frames = xQueueCreateWithCaps(WAKE_QUEUE_FRAMES, sizeof(WakeFrame), caps);
    if (!frames) {
        heap_caps_free(pending);
        pending = NULL;
        return false;
    }
    if (xTaskCreateWithCaps(WakeWord_Task, "wake", WAKE_STACK_BYTES, NULL, 2, NULL,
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

bool WakeWord_Feed(const int16_t *samples, size_t count)
{
    if (!atomic_load(&ready))
        return false;
    unsigned current = atomic_load(&generation);
    if (atomic_exchange(&detected, 0) == current) {
        WakeWord_Reset();
        return true;
    }

    while (count) {
        size_t available = WAKE_FRAME_SAMPLES - written;
        size_t copied = count < available ? count : available;
        memcpy(pending->samples + written, samples, copied * sizeof(*samples));
        written += copied;
        samples += copied;
        count -= copied;
        if (written == WAKE_FRAME_SAMPLES) {
            pending->generation = current;
            if (xQueueSend(frames, pending, 0) != pdTRUE) {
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
