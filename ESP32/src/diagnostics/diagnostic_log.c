#include "diagnostic_log.h"
#include "diagnostic_spool.h"
#include "diagnostic_crash.h"
#include "audio/audio.h"
#include "sensors/services.h"
#include "network/network.h"
#include "network/network_clock.h"
#include "network/network_https.h"
#include "network/ota_update.h"
#include "network/speech_gateway.h"
#include "esp_app_desc.h"
#include "esp_attr.h"
#include "esp_crc.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_partition.h"
#include "esp_rom_sys.h"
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
    LOG_POLL_MS = 200,             // Период сетевой проверки, мс
    STATE_PERIOD_MS = 1000,        // Период снимка контекста, мс
    STATE_FLASH_MS = 10000,        // Минимальный интервал записи критического снимка, мс
    STATE_RECORD_BYTES = 256,      // Размер записи Flash, байты
    STATE_SECTOR_BYTES = 4096,
    BOOT_REPORT_BYTES = 2048       // Отдельный отчёт о запуске до передачи накопленных пакетов, байты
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
static atomic_uint sequence;    // Порядковый номер посылки данного запуска
static atomic_uint trace_sequence; // Порядковый номер HTTPS текущего запуска
static atomic_uint ui_state = UINT32_MAX; // Страница, цель и этап знакомства по байтам
static bool batch_critical;     // В посылке есть критическое событие
static int64_t next_state, next_critical_store; // Сроки снимка и записи, мс

typedef struct {
    uint32_t magic, serial;              // Признак формата и номер сохранения
    char boot[33];                       // Загрузка, к которой относится снимок
    uint32_t uptime_ms, ui;              // Время после запуска, мс, экран по байтам
    int32_t battery_mv, battery_min_mv, battery_max_mv, battery_mode; // Напряжение BAT_OUT, мВ, состояние цепи
    uint32_t network, audio, speech;     // Состояния подсистем по enum
    uint32_t mic_level, mic_gate, level;  // Десятые доли процента PCM и уровень 0..100
    uint32_t speech_ms, request, stream; // Длительность фразы, мс, номера голосовых операций
    uint32_t flags, music_origin, track; // Признаки аудио и позиция в каталоге
    uint32_t internal, internal_min, largest, dma, external; // Свободная память, байты
    uint32_t crc;                        // Контроль целостности предыдущих полей
} DiagnosticState_t;
_Static_assert(sizeof(DiagnosticState_t) <= STATE_RECORD_BYTES, "Diagnostic state exceeds flash record");
enum { STATE_MAGIC = 0x50424432 };
static RTC_NOINIT_ATTR DiagnosticState_t retained_state; // Последний снимок при программном сбросе
typedef struct {
    uint32_t magic;             // Признак заполненной записи
    char boot[33], reason[40];  // Номер загрузки и причина программного перезапуска, ASCII
    uint32_t crc;               // Контроль целостности записи
} RestartState_t;
static RTC_NOINIT_ATTR RestartState_t retained_restart;
static DiagnosticState_t state_snapshot; // Последний снимок для записи Flash
static atomic_bool state_critical; // Изменился критический контекст
static atomic_bool flash_idle;  // Владелец звука допускает запись между операциями
static const esp_partition_t *state_partition;
static uint32_t state_offset, state_serial; // Следующая ячейка Flash и номер записи
static int64_t next_state_flash; // Срок разрешённой записи, мс
static char *boot_report;        // Временный пакет текущего запуска
static size_t boot_report_size;  // Длина отдельного пакета, байты
static char state_text[LOG_LINE_BYTES]; // Форматирование снимка на плате и при запуске
static atomic_bool crash_pending, crash_active; // Дамп обнаружен, отдельный владелец передачи запущен

/* Каждая посылка имеет независимый номер, включая фрагменты аварийного дампа. */
static size_t PacketHeader(char *out, size_t capacity)
{
    return (size_t)snprintf(out, capacity, "PETBOX-LOG %s%016" PRIx64 "\n", boot_id,
        (uint64_t)atomic_fetch_add(&sequence, 1) + 1);
}

/* Контекст предыдущего запуска получает отдельную очередь до накопленной истории. */
static void BootReportAppend(const char *line)
{
    if (!boot_report)
        return;
    size_t size = strlen(line);
    if (boot_report_size + size + 1 > BOOT_REPORT_BYTES)
        return;
    memcpy(boot_report + boot_report_size, line, size);
    boot_report_size += size;
    boot_report[boot_report_size++] = '\n';
}

/* Проверка снимка защищает от оборванной записи и холодной инициализации RTC. */
static bool StateValid(const DiagnosticState_t *state)
{
    return state->magic == STATE_MAGIC && state->boot[32] == '\0' &&
        state->crc == esp_crc32_le(0, (const uint8_t *)state, offsetof(DiagnosticState_t, crc));
}

static void LogState(const char *kind, const DiagnosticState_t *state)
{
    snprintf(state_text, sizeof(state_text), "%s boot=%s uptime_ms=%u page=%u target=%u welcome=%u bat_mv=%d bat_min=%d bat_max=%d bat_mode=%d "
        "net=%u audio=%u speech=%u mic=%u gate=%u level=%u speech_ms=%u request=%u stream=%u flags=%08x "
        "music=%u track=%u internal=%u min=%u largest=%u dma=%u psram=%u",
        kind, state->boot, (unsigned)state->uptime_ms, (unsigned)(state->ui & 255),
        (unsigned)((state->ui >> 8) & 255), (unsigned)((state->ui >> 16) & 255),
        (int)state->battery_mv, (int)state->battery_min_mv, (int)state->battery_max_mv,
        (int)state->battery_mode, (unsigned)state->network, (unsigned)state->audio,
        (unsigned)state->speech, (unsigned)state->mic_level, (unsigned)state->mic_gate, (unsigned)state->level,
        (unsigned)state->speech_ms, (unsigned)state->request, (unsigned)state->stream, (unsigned)state->flags,
        (unsigned)state->music_origin, (unsigned)state->track, (unsigned)state->internal,
        (unsigned)state->internal_min, (unsigned)state->largest, (unsigned)state->dma, (unsigned)state->external);
    ESP_LOGI("diagnostic", "%s", state_text);
    if (!strncmp(kind, "previous_", 9))
        BootReportAppend(state_text);
}

/* Сканирование один раз при запуске находит последнюю целую запись компактного кольца. */
static void StateInit(void)
{
    if (retained_restart.magic == STATE_MAGIC && retained_restart.boot[32] == '\0' &&
        retained_restart.reason[39] == '\0' && retained_restart.crc ==
            esp_crc32_le(0, (const uint8_t *)&retained_restart, offsetof(RestartState_t, crc))) {
        snprintf(state_text, sizeof(state_text), "previous_restart boot=%s requested=%s", retained_restart.boot, retained_restart.reason);
        ESP_LOGI("diagnostic", "%s", state_text);
        BootReportAppend(state_text);
    }
    retained_restart.magic = 0;
    if (StateValid(&retained_state))
        LogState("previous_rtc", &retained_state);
    state_partition = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, 0x40, "diagstate");
    if (!state_partition)
        return;
    DiagnosticState_t latest = {0};
    unsigned char *sector = heap_caps_malloc(STATE_SECTOR_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!sector) {
        state_partition = NULL;
        return;
    }
    for (uint32_t at = 0; at + STATE_SECTOR_BYTES <= state_partition->size; at += STATE_SECTOR_BYTES) {
        if (esp_partition_read(state_partition, at, sector, STATE_SECTOR_BYTES) != ESP_OK)
            break;
        for (unsigned index = 0; index < STATE_SECTOR_BYTES; index += STATE_RECORD_BYTES) {
            DiagnosticState_t item;
            memcpy(&item, sector + index, sizeof(item));
            if (StateValid(&item) && (!latest.serial || (int32_t)(item.serial - latest.serial) > 0)) {
                latest = item;
                state_offset = at + index + STATE_RECORD_BYTES;
            }
        }
    }
    heap_caps_free(sector);
    if (state_offset >= state_partition->size)
        state_offset = 0;
    state_serial = latest.serial;
    if (latest.serial)
        LogState("previous_flash", &latest);
}

void DiagnosticLog_Ui(unsigned page, unsigned target, unsigned welcome)
{
    uint32_t value = (page & 255) | ((target & 255) << 8) | ((welcome & 255) << 16);
    atomic_store_explicit(&ui_state, value, memory_order_relaxed);
}

bool DiagnosticLog_TraceId(char trace[DIAGNOSTIC_TRACE_BYTES])
{
    if (!boot_id[0])
        return false;
    snprintf(trace, DIAGNOSTIC_TRACE_BYTES, "%s%08x", boot_id, atomic_fetch_add(&trace_sequence, 1) + 1);
    return true;
}

void DiagnosticLog_Restart(const char *reason)
{
    RestartState_t restart = { .magic = STATE_MAGIC };
    memcpy(restart.boot, boot_id, sizeof(restart.boot));
    strlcpy(restart.reason, reason, sizeof(restart.reason));
    restart.crc = esp_crc32_le(0, (const uint8_t *)&restart, offsetof(RestartState_t, crc));
    retained_restart = restart;
    ESP_LOGI("diagnostic", "Restart requested=%s", reason);
}

/* Серьёзные ошибки и смена питания либо учебного задания ускоряют сохранение. */
static bool CriticalLine(const char *line, size_t size)
{
    if (size && line[0] == '\033') {
        const char *end = memchr(line, 'm', size);
        if (end) {
            size -= end + 1 - line;
            line = end + 1;
        }
    }
    return (size > 2 && (line[0] == 'E' || line[0] == 'W') && line[1] == ' ') ||
        memmem(line, size, " power:", 7) || memmem(line, size, " welcome: Step", 14) ||
        memmem(line, size, " diagnostic: state_change", 25);
}

/* Измерения уже получены своими владельцами, поэтому дополнительные обращения к АЦП и I2S отсутствуют. */
static void SampleState(int64_t now)
{
    static int64_t next_log, next_memory;
    static Sensors_t sensors;
    static AudioStatus_t audio;
    static NetworkStatus_t network;
    DiagnosticState_t state = state_snapshot;
    Services_Read(&sensors);
    Audio_Status(&audio);
    Network_Status(&network);
    state.magic = STATE_MAGIC;
    memcpy(state.boot, boot_id, sizeof(state.boot));
    state.uptime_ms = (uint32_t)now;
    state.ui = atomic_load_explicit(&ui_state, memory_order_relaxed);
    state.battery_mv = sensors.battery_mv;
    state.battery_min_mv = sensors.battery_min_mv;
    state.battery_max_mv = sensors.battery_max_mv;
    state.battery_mode = sensors.battery.mode;
    state.network = network.phase;
    state.audio = audio.mode;
    state.speech = audio.speech_status;
    state.mic_level = audio.voice_level;
    state.mic_gate = audio.voice_gate;
    state.level = audio.level;
    state.speech_ms = audio.speech_ms;
    state.request = audio.speech_request;
    state.stream = audio.speech_stream_request;
    state.flags = audio.ready | (audio.card << 1) | (audio.error << 2) | (audio.speech_reply << 3) |
        (audio.speech_gateway << 4) | (audio.speech_sent << 5) | (audio.music_buffering << 6) |
        (audio.music_seeking << 7) | (audio.welcome_voice_busy << 8) | (network.setup_active << 9) |
        (sensors.storage_error << 10) | (audio.speech_playing << 11);
    state.music_origin = audio.music_origin;
    state.track = audio.track_number;
    if (now >= next_memory) {
        next_memory = now + 5000;
        const uint32_t internal = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
        state.internal = heap_caps_get_free_size(internal);
        state.internal_min = heap_caps_get_minimum_free_size(internal);
        state.largest = heap_caps_get_largest_free_block(internal);
        state.dma = heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA);
        state.external = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
    }
    bool changed = state.ui != state_snapshot.ui || state.battery_mode != state_snapshot.battery_mode ||
        abs(state.battery_min_mv - state_snapshot.battery_min_mv) >= 200 ||
        state.network != state_snapshot.network || state.audio != state_snapshot.audio ||
        state.speech != state_snapshot.speech || state.flags != state_snapshot.flags || state.track != state_snapshot.track;
    state.crc = esp_crc32_le(0, (const uint8_t *)&state, offsetof(DiagnosticState_t, crc));
    retained_state = state;
    state_snapshot = state;
    if (changed)
        atomic_store(&state_critical, true);
    if (changed || now >= next_log) {
        next_log = now + 10000;
        LogState(changed ? "state_change" : "state", &state);
    }
}

/* Перед записью платы проверяется тихое окно, а неподтверждённая ячейка пропускается. */
void DiagnosticLog_Service(void)
{
    if (!logs)
        return;
    int64_t now = esp_timer_get_time() / 1000;
    if (now >= next_state) {
        next_state = now + STATE_PERIOD_MS;
        SampleState(now);
    }
    if (!atomic_load_explicit(&flash_idle, memory_order_acquire) || OtaUpdate_Busy() || SpeechGateway_Busy() ||
            Services_PressNear((uint32_t)now))
        return;
    DiagnosticCrash_Clear();
    if (!state_partition || now < next_state_flash || !atomic_exchange(&state_critical, false))
        return;
    next_state_flash = now + STATE_FLASH_MS;
    DiagnosticState_t state = state_snapshot;
    if (!StateValid(&state))
        return;
    uint32_t head;
    esp_err_t result = esp_partition_read(state_partition, state_offset, &head, sizeof(head));
    if (result == ESP_OK && head != UINT32_MAX) {
        if (state_offset % STATE_SECTOR_BYTES)
            state_offset = (state_offset + STATE_SECTOR_BYTES) & ~(STATE_SECTOR_BYTES - 1);
        if (state_offset >= state_partition->size)
            state_offset = 0;
        result = esp_partition_erase_range(state_partition, state_offset, STATE_SECTOR_BYTES);
    }
    state.serial = state_serial + 1;
    if (!state.serial)
        state.serial = 1;
    state.crc = esp_crc32_le(0, (const uint8_t *)&state, offsetof(DiagnosticState_t, crc));
    if (result == ESP_OK)
        result = esp_partition_write(state_partition, state_offset, &state, sizeof(state));
    if (result == ESP_OK) {
        state_serial = state.serial;
        state_offset += STATE_RECORD_BYTES;
        if (state_offset >= state_partition->size)
            state_offset = 0;
    } else
        atomic_store(&state_critical, true);
}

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
            if (CriticalLine(line, (size_t)size))
                atomic_store(&state_critical, true);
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
    boot_report = heap_caps_malloc(BOOT_REPORT_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (boot_report)
        boot_report_size = PacketHeader(boot_report, BOOT_REPORT_BYTES);
    static const char *const resets[] = { "unknown", "power_on", "external", "software", "panic", "interrupt_wdt",
        "task_wdt", "watchdog", "deep_sleep", "brownout", "sdio", "usb", "jtag", "efuse", "power_glitch", "cpu_lockup" };
    unsigned reset = esp_reset_reason();
    snprintf(state_text, sizeof(state_text), "Boot %s reset=%u reason=%s raw_cpu0=%u raw_cpu1=%u ELF=%s", boot_id, reset,
        reset < sizeof(resets) / sizeof(*resets) ? resets[reset] : "unknown",
        (unsigned)esp_rom_get_reset_reason(0), (unsigned)esp_rom_get_reset_reason(1), esp_app_get_elf_sha256_str());
    ESP_LOGI("diagnostic", "%s", state_text);
    BootReportAppend(state_text);
    StateInit();
    /* Главная задача имеет внутренний стек. Обычная сетевая задача использует PSRAM. */
    atomic_store(&crash_pending, DiagnosticCrash_Init());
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

static bool CrashBlocked(void *unused)
{
    AudioStatus_t audio = {0};
    Audio_Status(&audio);
    return audio.mode != AUDIO_QUIET || UploadBlocked(unused);
}

static NetworkHttpsResult_t SendPacket(const LogConfig_t *config, const NetworkHttpsAuth_t *auth,
    const void *data, size_t size, bool (*blocked)(void *), int *status)
{
    NetworkHttpsPayload_t payload = { .content_type = "application/vnd.petbox.diagnostics",
        .data = data, .data_size = size, .canceled = blocked,
        .connect_timeout_ms = 1500, .response_wait_ms = 2000 };
    char response[128]; // Небольшой ответ сервера либо код ошибки, байты
    size_t received = 0;
    return NetworkHttps_SendAuth(config->url, false, auth, &payload, response, sizeof(response), &received, status);
}

/* После сбоя временная задача с внутренним стеком читает Flash и отправляет дамп частями. */
static void CrashUploadTask(void *context)
{
    const LogConfig_t *config = context;
    const NetworkHttpsAuth_t auth = { .username = config->device, .password = config->token, .ca_pem = config->ca };
    char *packet = heap_caps_malloc(LOG_PACKET_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    size_t size = 0;
    int64_t retry_at = 0;
    if (packet) {
        for (;;) {
            int64_t now = esp_timer_get_time() / 1000;
            if (now >= retry_at && !CrashBlocked(NULL)) {
                if (!size) {
                    size_t header = PacketHeader(packet, LOG_PACKET_BYTES);
                    size_t body = DiagnosticCrash_Packet(packet + header, LOG_PACKET_BYTES - header);
                    if (body)
                        size = header + body;
                }
                int status = 0;
                NetworkHttpsResult_t result = size ? SendPacket(config, &auth, packet, size, CrashBlocked, &status) :
                    NETWORK_HTTPS_TRANSPORT_ERROR;
                if (result == NETWORK_HTTPS_OK && (status == 200 || status == 204)) {
                    size = 0;
                    if (DiagnosticCrash_Acknowledge()) {
                        atomic_store(&crash_pending, false);
                        ESP_LOGI("diagnostic", "Crash upload confirmed");
                        break;
                    }
                } else
                    retry_at = now + LOG_RETRY_MS;
            }
            vTaskDelay(pdMS_TO_TICKS(LOG_POLL_MS));
        }
        heap_caps_free(packet);
    }
    atomic_store_explicit(&crash_active, false, memory_order_release);
    vTaskDeleteWithCaps(NULL);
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
        if (boot_report && now >= retry_at && !UploadBlocked(NULL)) {
            int status = 0;
            NetworkHttpsResult_t result = SendPacket(config, &auth, boot_report, boot_report_size, UploadBlocked, &status);
            if (result == NETWORK_HTTPS_OK && (status == 200 || status == 204)) {
                heap_caps_free(boot_report);
                boot_report = NULL;
            } else
                retry_at = now + LOG_RETRY_MS;
            vTaskDelay(pdMS_TO_TICKS(LOG_POLL_MS));
            continue;
        }
        if (atomic_load_explicit(&crash_pending, memory_order_acquire) && now >= retry_at && !CrashBlocked(NULL) &&
                !atomic_exchange_explicit(&crash_active, true, memory_order_acq_rel)) {
            if (xTaskCreatePinnedToCoreWithCaps(CrashUploadTask, "diagnostic_crash", 8192, (void *)config, 2,
                    NULL, 0, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) != pdPASS)
                atomic_store(&crash_active, false);
            retry_at = now + LOG_RETRY_MS;
        }
        if (atomic_load_explicit(&crash_active, memory_order_acquire)) {
            vTaskDelay(pdMS_TO_TICKS(LOG_POLL_MS));
            continue;
        }
        int ready = LOG_READY;
        if (now >= retry_at && !UploadBlocked(NULL) &&
                atomic_compare_exchange_strong_explicit(&upload_state, &ready, LOG_SENDING,
                    memory_order_acq_rel, memory_order_acquire)) {
            int status = 0;
            NetworkHttpsResult_t result = SendPacket(config, &auth, upload->data, upload->size, UploadBlocked, &status);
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
    batch_size = PacketHeader((char *)batch, LOG_PACKET_BYTES);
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
        if (CriticalLine(line, size))
            batch_critical = true;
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
    batch_critical = false;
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
    atomic_store_explicit(&flash_idle, idle, memory_order_release);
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
    /* Критическая посылка сохраняется, не дожидаясь обычного пятиисекундного срока. */
    if (batch_critical && batch_size && writable && now >= next_critical_store) {
        next_critical_store = now + 1000;
        if (StorePacket(batch, batch_size, now)) {
            batch_size = 0;
            batch_critical = false;
        }
        return;
    }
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
        if (StorePacket(batch, batch_size, now)) {
            batch_size = 0;
            batch_critical = false;
        }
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
