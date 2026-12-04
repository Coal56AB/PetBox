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
    WakeFrame frame;
    while (true) {
        if (xQueueReceive(frames, &frame, portMAX_DELAY) != pdTRUE || frame.generation != atomic_load(&generation))
            continue;
        if (active != frame.generation) {
            if (active && iface->clean)
                iface->clean(model);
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
                WakeWord_Reset();
                return false;
            }
            written = 0;
        }
    }
    return false;
}
