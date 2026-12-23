#include "diagnostic_log.h"
#include "diagnostic_spool.h"
#include "audio/audio.h"
#include "network/network.h"
#include "network/network_clock.h"
#include "network/network_https.h"
#include "network/ota_update.h"
#include "network/speech_gateway.h"
#include "esp_app_desc.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/ringbuf.h"
#include "freertos/task.h"
#include <inttypes.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {
    LOG_QUEUE_BYTES = 192 * 1024, // Память очереди во внешней RAM, байты
    LOG_LINE_BYTES = 512,          // Максимальная строка журнала, байты
    LOG_FORMAT_SLOTS = 4,          // Независимые буферы форматирования для задач
    LOG_PACKET_BYTES = 16384,      // Максимальная посылка HTTPS, байты
    LOG_FLUSH_MS = 5000,           // Срок сохранения неполной посылки, мс
    LOG_RETRY_MS = 10000,          // Пауза после неудачной отправки, мс
    LOG_POLL_MS = 200              // Период сетевой проверки, мс
};

typedef enum { LOG_EMPTY, LOG_READY, LOG_SENDING, LOG_ACK, LOG_RETRY } LogUploadState_t;

typedef struct {
    char *url;       // HTTPS с путём журнала, байты UTF-8
    char *device;    // ID технической пары, ASCII
    char *token;     // Пароль технической пары, ASCII
    char *ca;        // Дополнительный PEM либо NULL
} LogConfig_t;

typedef struct {
    unsigned char data[LOG_PACKET_BYTES]; // Посылка с заголовком и строками, байты
    size_t size;                         // Размер посылки, байты
    uint64_t ticket;                     // Идентификатор файла local spool либо 0
    bool stored;                         // Посылка прочитана с карты
} LogPacket_t;

static RingbufHandle_t logs; // Запись выполняют источники, чтение AudioTask
static char *format_lines;   // Буферы строк во внешней RAM по номеру слота
static atomic_bool format_busy[LOG_FORMAT_SLOTS]; // Владение буфером источниками
static vprintf_like_t serial_print = vprintf; // Исходный вывод штатного журнала
static atomic_uint lost_lines; // Не поместившиеся строки с момента последнего отчёта
static atomic_uint truncated_lines; // Усечённые строки с момента последнего отчёта
static atomic_uint failed_uploads; // Неудачные отправки с момента последнего отчёта
static atomic_int upload_error; // Последний код ошибки отправки
static atomic_int upload_state; // Публикация посылки и её подтверждения
static atomic_bool configured;  // Сетевой владелец журнала запущен
static _Atomic(TaskHandle_t) upload_task; // Собственные сообщения сети остаются в USB-журнале
static LogPacket_t *upload;     // Один неизменяемый пакет до подтверждения сервера
static unsigned char *batch;    // Рабочая посылка аудиозадачи, байты
static size_t batch_size;       // Заполненная часть рабочей посылки, байты
static int64_t batch_since;     // Начало посылки, мс
static int64_t next_card_try;   // Следующая попытка работы с картой, мс
static int64_t next_poll;       // Следующее обслуживание очереди, мс
static uint64_t pending_ack;    // Подтверждённый файл ожидает удаления в тихом окне
static bool spool_ready;        // Восстановлена очередь на карте
static bool spool_reported;     // Первое сохранение на карту подтверждено в журнале
static char boot_id[33];        // Случайный номер запуска в hex
static uint64_t sequence;       // Порядковый номер посылки данного запуска

/* Источник сохраняет ограниченную строку без ожидания места и сохраняет обычный USB-вывод. */
static int CaptureLog(const char *format, va_list arguments)
{
    if (xTaskGetCurrentTaskHandle() == atomic_load_explicit(&upload_task, memory_order_relaxed))
        return serial_print(format, arguments);
    unsigned slot = 0;
    while (slot < LOG_FORMAT_SLOTS && atomic_exchange_explicit(&format_busy[slot], true, memory_order_acquire))
        ++slot;
    if (slot < LOG_FORMAT_SLOTS) {
        char *line = format_lines + slot * LOG_LINE_BYTES;
        va_list copy;
        va_copy(copy, arguments);
        int size = vsnprintf(line, LOG_LINE_BYTES, format, copy);
        va_end(copy);
        if (size > 0) {
            if (size >= LOG_LINE_BYTES) {
                size = LOG_LINE_BYTES - 1;
                line[size - 1] = '\n';
                atomic_fetch_add_explicit(&truncated_lines, 1, memory_order_relaxed);
            }
            if (xRingbufferSend(logs, line, (size_t)size, 0) != pdTRUE)
                atomic_fetch_add_explicit(&lost_lines, 1, memory_order_relaxed);
        }
        atomic_store_explicit(&format_busy[slot], false, memory_order_release);
    } else
        atomic_fetch_add_explicit(&lost_lines, 1, memory_order_relaxed);
    return serial_print(format, arguments);
}

bool DiagnosticLog_Init(void)
{
    logs = xRingbufferCreateWithCaps(LOG_QUEUE_BYTES, RINGBUF_TYPE_NOSPLIT, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    format_lines = heap_caps_malloc(LOG_FORMAT_SLOTS * LOG_LINE_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    batch = heap_caps_malloc(LOG_PACKET_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    upload = heap_caps_malloc(sizeof(*upload), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!logs || !format_lines || !batch || !upload) {
        if (logs)
            vRingbufferDeleteWithCaps(logs);
        heap_caps_free(batch);
        heap_caps_free(upload);
        heap_caps_free(format_lines);
        logs = NULL;
        return false;
    }
    unsigned char random[16]; // Случайные байты номера запуска
    esp_fill_random(random, sizeof(random));
    for (unsigned index = 0; index < sizeof(random); ++index)
        snprintf(boot_id + index * 2, 3, "%02x", random[index]);
    serial_print = esp_log_set_vprintf(CaptureLog);
    const esp_app_desc_t *app = esp_app_get_description();
    ESP_LOGI("diagnostic", "Boot %s reset=%d ELF=%02x%02x%02x%02x", boot_id, (int)esp_reset_reason(),
        app->app_elf_sha256[0], app->app_elf_sha256[1], app->app_elf_sha256[2], app->app_elf_sha256[3]);
    return true;
}

/* Голосовой обмен и обновление получают сетевой ресурс раньше фонового журнала. */
static bool UploadBlocked(void *unused)
{
    NetworkStatus_t network;
    Network_Status(&network);
    if (network.phase != NETWORK_ONLINE || network.setup_active || OtaUpdate_Busy() || SpeechGateway_Busy())
        return true;
    AudioStatus_t audio;
    Audio_Status(&audio);
    return !audio.startup_ready || audio.mode == AUDIO_SPEECH || audio.mode == AUDIO_RECORD ||
        audio.speech_reply || audio.speech_playing || audio.speech_action_pending || audio.welcome_voice_busy ||
        audio.music_buffering || audio.music_seeking;
}

static bool Online(void)
{
    NetworkStatus_t network;
    Network_Status(&network);
    return network.phase == NETWORK_ONLINE && !network.setup_active;
}

/* Сетевая задача читает только опубликованный пакет и подтверждает его после HTTPS. */
static void UploadTask(void *context)
{
    const LogConfig_t *config = context;
    const NetworkHttpsAuth_t auth = { .username = config->device, .password = config->token, .ca_pem = config->ca };
    int64_t retry_at = 0;
    int previous_error = 0;
    bool first_upload = true;
    for (;;) {
        int64_t now = esp_timer_get_time() / 1000;
        int ready = LOG_READY;
        if (now >= retry_at && !UploadBlocked(NULL) &&
                atomic_compare_exchange_strong_explicit(&upload_state, &ready, LOG_SENDING,
                    memory_order_acq_rel, memory_order_acquire)) {
            NetworkHttpsPayload_t payload = { .content_type = "application/vnd.petbox.diagnostics",
                .data = upload->data, .data_size = upload->size, .canceled = UploadBlocked,
                .connect_timeout_ms = 1500, .response_wait_ms = 2000 };
            char response[128]; // Небольшой ответ сервера либо код ошибки, байты
            size_t received = 0;
            int status = 0;
            NetworkHttpsResult_t result = NetworkHttps_SendAuth(config->url, false, &auth, &payload,
                response, sizeof(response), &received, &status);
            if (result == NETWORK_HTTPS_OK && (status == 200 || status == 204)) {
                previous_error = 0;
                if (first_upload) {
                    ESP_LOGI("diagnostic", "First upload confirmed bytes=%u", (unsigned)upload->size);
                    first_upload = false;
                }
                atomic_store_explicit(&upload_state, LOG_ACK, memory_order_release);
            } else {
                int error = status ? status : -(int)result;
                if (result != NETWORK_HTTPS_CANCELED) {
                    atomic_fetch_add(&failed_uploads, 1);
                    atomic_store(&upload_error, error);
                }
                if (error != previous_error && result != NETWORK_HTTPS_CANCELED) {
                    ESP_LOGW("diagnostic", "Upload failed result=%d http=%d", result, status);
                    previous_error = error;
                }
                retry_at = esp_timer_get_time() / 1000 + LOG_RETRY_MS;
                atomic_store_explicit(&upload_state, LOG_RETRY, memory_order_release);
            }
        }
        vTaskDelay(pdMS_TO_TICKS(LOG_POLL_MS));
    }
}

bool DiagnosticLog_Configure(const char *base, const char *device, const char *token, const char *ca)
{
    if (!logs || !base || !device || !token || atomic_load(&configured))
        return false;
    LogConfig_t *config = heap_caps_calloc(1, sizeof(*config), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!config)
        return false;
    size_t url_size = strlen(base) + sizeof("/diagnostics");
    config->url = heap_caps_malloc(url_size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    config->device = strdup(device);
    config->token = strdup(token);
    config->ca = ca ? strdup(ca) : NULL;
    if (config->url && config->device && config->token && (!ca || config->ca)) {
        snprintf(config->url, url_size, "%s/diagnostics", base);
        TaskHandle_t task;
        if (xTaskCreateWithCaps(UploadTask, "diagnostic_net", 8192, config, 2, &task,
                MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) == pdPASS) {
            atomic_store(&upload_task, task);
            atomic_store(&configured, true);
            return true;
        }
    }
    heap_caps_free(config->url);
    free(config->device);
    free(config->token);
    free(config->ca);
    heap_caps_free(config);
    return false;
}

/* Время синхронизации, пропуски и номер запуска позволяют сопоставить посылки после перезагрузки. */
static void BeginBatch(int64_t now)
{
    batch_size = (size_t)snprintf((char *)batch, LOG_PACKET_BYTES, "PETBOX-LOG %s%016" PRIx64 "\n", boot_id, ++sequence);
    batch_since = now;
    time_t utc = 0;
    uint32_t serial;
    bool clock = NetworkClock_Now(&utc, &serial);
    unsigned dropped = atomic_exchange(&lost_lines, 0), truncated = atomic_exchange(&truncated_lines, 0);
    unsigned overwritten = spool_ready ? DiagnosticSpool_TakeDropped() : 0;
    unsigned failed = atomic_exchange(&failed_uploads, 0);
    batch_size += (size_t)snprintf((char *)batch + batch_size, LOG_PACKET_BYTES - batch_size,
        "uptime_ms=%" PRId64 " utc=%" PRId64 " dropped=%u truncated=%u offline_overwritten=%u upload_failures=%u last_upload_error=%d\n",
        now, clock ? (int64_t)utc : 0, dropped, truncated, overwritten, failed, atomic_load(&upload_error));
}

/* Одна короткая порция очереди копируется даже во время воспроизведения. */
static bool FillBatch(int64_t now)
{
    for (unsigned count = 0; count < 8 && batch_size <= LOG_PACKET_BYTES - LOG_LINE_BYTES; ++count) {
        size_t size;
        void *line = xRingbufferReceive(logs, &size, 0);
        if (!line)
            break;
        if (!batch_size)
            BeginBatch(now);
        memcpy(batch + batch_size, line, size);
        batch_size += size;
        vRingbufferReturnItem(logs, line);
    }
    return batch_size && (batch_size > LOG_PACKET_BYTES - LOG_LINE_BYTES || now - batch_since >= LOG_FLUSH_MS);
}

static void PublishBatch(void)
{
    memcpy(upload->data, batch, batch_size);
    upload->size = batch_size;
    upload->stored = false;
    batch_size = 0;
    atomic_store_explicit(&upload_state, LOG_READY, memory_order_release);
}

static bool StorePacket(const void *data, size_t size, int64_t now)
{
    if (!DiagnosticSpool_Append(data, size)) {
        ESP_LOGW("diagnostic", "Offline queue write failed");
        next_card_try = now + LOG_RETRY_MS;
        return false;
    }
    if (!spool_reported) {
        ESP_LOGI("diagnostic", "Offline packet stored bytes=%u", (unsigned)size);
        spool_reported = true;
    }
    return true;
}

/* Карточка принадлежит AudioTask. За проход выполняется максимум одна файловая операция. */
void DiagnosticLog_Poll(bool card, bool idle)
{
    if (!logs)
        return;
    int64_t now = esp_timer_get_time() / 1000;
    if (now < next_poll)
        return;
    next_poll = now + 50;
    if (!card && spool_ready) {
        spool_ready = false;
        pending_ack = 0;
        upload->stored = false;
    }
    bool filled = FillBatch(now);
    if (idle && card && !spool_ready && now >= next_card_try) {
        spool_ready = DiagnosticSpool_Init();
        if (!spool_ready) {
            ESP_LOGW("diagnostic", "Offline queue unavailable");
            next_card_try = now + LOG_RETRY_MS;
        } else
            ESP_LOGI("diagnostic", "Offline queue ready");
        return;
    }
    int state = atomic_load_explicit(&upload_state, memory_order_acquire);
    if (state == LOG_ACK) {
        if (upload->stored)
            pending_ack = upload->ticket;
        atomic_store_explicit(&upload_state, LOG_EMPTY, memory_order_release);
        state = LOG_EMPTY;
    }
    if (pending_ack && idle && spool_ready && now >= next_card_try) {
        if (DiagnosticSpool_Acknowledge(pending_ack))
            pending_ack = 0;
        else
            next_card_try = now + LOG_RETRY_MS;
        return;
    }
    bool online = Online() && atomic_load(&configured);
    bool writable = idle && spool_ready && now >= next_card_try;
    if (state == LOG_READY && !online && !upload->stored && writable) {
        int ready = LOG_READY;
        if (atomic_compare_exchange_strong_explicit(&upload_state, &ready, LOG_RETRY,
                memory_order_acq_rel, memory_order_acquire))
            state = LOG_RETRY;
        else
            state = ready;
    }
    if (state == LOG_RETRY) {
        if (!upload->stored && writable) {
            if (StorePacket(upload->data, upload->size, now))
                atomic_store_explicit(&upload_state, LOG_EMPTY, memory_order_release);
            return;
        }
        atomic_store_explicit(&upload_state, LOG_READY, memory_order_release);
        state = LOG_READY;
    }
    if (filled && writable && (!online || state != LOG_EMPTY || !DiagnosticSpool_Empty())) {
        if (StorePacket(batch, batch_size, now))
            batch_size = 0;
        return;
    }
    if (state != LOG_EMPTY || !online)
        return;
    if (writable && !pending_ack && !DiagnosticSpool_Empty()) {
        if (DiagnosticSpool_Peek(upload->data, sizeof(upload->data), &upload->size, &upload->ticket)) {
            upload->stored = true;
            atomic_store_explicit(&upload_state, LOG_READY, memory_order_release);
        } else
            next_card_try = now + LOG_RETRY_MS;
        return;
    }
    if (filled)
        PublishBatch();
}
