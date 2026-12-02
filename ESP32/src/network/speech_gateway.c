#include "speech_gateway.h"

#include <stdatomic.h>
#include <string.h>

#include "audio/wav.h"
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "network_https.h"

typedef struct {
    uint32_t request;    // Номер ручной отправки
    int16_t *allocation; // Переданный буфер захвата в PSRAM
    unsigned offset;    // Первый отсчет фразы от начала буфера
    unsigned samples;   // Число отсчетов фразы на 16 кГц
    char url[SPEECH_GATEWAY_URL_BYTES]; // UTF-8 адрес до 255 байт
} SpeechJob_t;

static QueueHandle_t jobs;                    // Вход одного сетевого владельца
static QueueHandle_t returned;                // Буфер неудавшейся отправки для аудиозадачи
static _Atomic(QueueHandle_t) responses;      // Снимок ответа для прикладной задачи
static _Atomic uint32_t active;               // Номер запроса, старший бит отмечает отмену

/* Между сетевыми вызовами проверяется номер переданного запроса. */
static bool Canceled(void *context)
{
    const SpeechJob_t *job = context;
    return atomic_load_explicit(&active, memory_order_acquire) != job->request;
}

/* Сетевой поток владеет принятым буфером и собирает WAV из двух частей. */
static void SpeechTask(void *context)
{
    QueueHandle_t inbox = context;
    for (;;) {
        SpeechJob_t job;
        if (xQueueReceive(inbox, &job, portMAX_DELAY) != pdTRUE)
            continue;
        uint8_t header[WAV_HEADER_BYTES];
        NetworkHttpsPayload_t payload = {
            .content_type = "audio/wav",
            .prefix = header,
            .prefix_size = sizeof(header),
            .data = job.allocation + job.offset,
            .data_size = job.samples * sizeof(*job.allocation),
            .canceled = Canceled,
            .context = &job,
        };
        SpeechGatewayResponse_t result = { .request = job.request, .result = NETWORK_HTTPS_INVALID_ARGUMENT };
        int status = 0;
        size_t received = 0;
        if (Wav_MakeHeader(header, job.samples)) {
            result.result = NetworkHttps_Post(job.url, &payload, result.text, sizeof(result.text), &received, &status);
            if (result.result == NETWORK_HTTPS_OK && memchr(result.text, '\0', received))
                result.result = NETWORK_HTTPS_INVALID_ARGUMENT;
        }
        if (result.result != NETWORK_HTTPS_OK) {
            result.text[0] = 0;
            SpeechGatewayClip_t clip = { .request = job.request, .allocation = job.allocation };
            if (!Canceled(&job) && xQueueSend(returned, &clip, 0) == pdTRUE)
                job.allocation = NULL;
        }
        heap_caps_free(job.allocation);
        atomic_store_explicit(&active, 0, memory_order_release);
        xQueueOverwrite(atomic_load_explicit(&responses, memory_order_acquire), &result);
    }
}

/* Очереди и стек создаются после первой явной отправки. */
static bool InitGateway(void)
{
    QueueHandle_t inbox = xQueueCreate(1, sizeof(SpeechJob_t));
    QueueHandle_t outbox = xQueueCreate(1, sizeof(SpeechGatewayResponse_t));
    QueueHandle_t clips = xQueueCreate(1, sizeof(SpeechGatewayClip_t));
    if (inbox && outbox && clips && xTaskCreate(SpeechTask, "speech_net", 6144, inbox, 3, NULL) == pdPASS) {
        jobs = inbox;
        returned = clips;
        atomic_store_explicit(&responses, outbox, memory_order_release);
        return true;
    }
    if (inbox)
        vQueueDelete(inbox);
    if (outbox)
        vQueueDelete(outbox);
    if (clips)
        vQueueDelete(clips);
    return false;
}

bool SpeechGateway_Start(const char *url, uint32_t request, int16_t *allocation, unsigned offset, unsigned samples)
{
    if (!url || !request || request > INT32_MAX || !allocation || !samples || samples > (UINT32_MAX - 36) / 2)
        return false;
    size_t length = strnlen(url, SPEECH_GATEWAY_URL_BYTES);
    if (length <= 8 || length >= SPEECH_GATEWAY_URL_BYTES || strncmp(url, "https://", 8))
        return false;
    uint32_t available = 0;
    if (!atomic_compare_exchange_strong_explicit(&active, &available, request,
        memory_order_acq_rel, memory_order_acquire))
        return false;
    if (jobs || InitGateway()) {
        SpeechJob_t job = { .request = request, .allocation = allocation, .offset = offset, .samples = samples };
        memcpy(job.url, url, length + 1);
        if (xQueueSend(jobs, &job, 0) == pdTRUE)
            return true;
    }
    atomic_store_explicit(&active, 0, memory_order_release);
    return false;
}

void SpeechGateway_Cancel(uint32_t request)
{
    if (request && request <= INT32_MAX) {
        uint32_t canceled = request | (UINT32_C(1) << 31);
        atomic_compare_exchange_strong_explicit(&active, &request, canceled,
            memory_order_acq_rel, memory_order_acquire);
    }
}

bool SpeechGateway_Response(SpeechGatewayResponse_t *response)
{
    QueueHandle_t outbox = atomic_load_explicit(&responses, memory_order_acquire);
    return outbox && response && xQueueReceive(outbox, response, 0) == pdTRUE;
}

bool SpeechGateway_TakeClip(SpeechGatewayClip_t *clip)
{
    return returned && xQueueReceive(returned, clip, 0) == pdTRUE;
}
