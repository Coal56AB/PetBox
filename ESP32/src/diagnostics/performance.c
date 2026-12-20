#include "performance.h"

#include <inttypes.h>
#include <stdatomic.h>
#include <string.h>
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

typedef struct {
    unsigned frames;        // Число полностью переданных обновлений
    uint64_t frame_us;      // Суммарная задержка обновлений, мкс
    uint64_t draw_us;       // Время подготовки кадров вне ожидания DMA, мкс
    uint64_t transfer_us;   // Сумма интервалов выдачи полос, мкс
    unsigned worst_us;      // Наибольшая задержка кадра, мкс
} Window_t;
static Window_t window;
static portMUX_TYPE lock = portMUX_INITIALIZER_UNLOCKED;
static atomic_bool enabled;
static int64_t frame_start, wait_start, wait_us, submit, flight_start, flight_draw;
static int64_t report_start, submit_begin, setup_us;
static uint64_t frame_transfer_us;
static bool flight_failed;
static bool last_stripe, failed_frame;
static uint32_t previous_idle[2];
static bool baseline;

#ifdef PETBOX_AUDIO_DIAG
static PerformanceSpan_t probe_span;
static int64_t probe_first_us, probe_last_us; // Монотонные метки полной передачи, мкс
static int64_t probe_motion_first_us, probe_motion_last_us; // Метки кадров движения, мкс
static atomic_bool probe_active;
static atomic_bool probe_motion;
static bool probe_enabled_performance; // Счётчик включён для текущей серии USB

void Performance_ProbeBegin(void)
{
    portENTER_CRITICAL(&lock);
    probe_span = (PerformanceSpan_t){0};
    atomic_store(&probe_active, true);
    portEXIT_CRITICAL(&lock);
}

PerformanceSpan_t Performance_ProbeEnd(void)
{
    portENTER_CRITICAL(&lock);
    atomic_store(&probe_active, false);
    PerformanceSpan_t result = probe_span;
    portEXIT_CRITICAL(&lock);
    return result;
}

void Performance_ProbeMotion(bool active)
{
    atomic_store(&probe_motion, active);
}

static void ProbeFrameDone(int64_t at)
{
    if (!atomic_load(&probe_active))
        return;
    if (probe_span.frames++) {
        unsigned gap = at - probe_last_us;
        if (gap > probe_span.max_gap_us)
            probe_span.max_gap_us = gap;
        probe_span.elapsed_us = at - probe_first_us;
    } else
        probe_first_us = at;
    probe_last_us = at;
    if (atomic_load(&probe_motion)) {
        if (probe_span.motion_frames++) {
            unsigned gap = at - probe_motion_last_us;
            if (gap > probe_span.motion_max_gap_us)
                probe_span.motion_max_gap_us = gap;
            probe_span.motion_elapsed_us = at - probe_motion_first_us;
        } else
            probe_motion_first_us = at;
        probe_motion_last_us = at;
    }
}
#endif

/* Начало измерений сбрасывает неполный предыдущий интервал */
void Performance_Enable(bool on)
{
    portENTER_CRITICAL(&lock);
    atomic_store(&enabled, on);
    window = (Window_t){0};
    frame_transfer_us = 0;
    last_stripe = false;
    submit = 0;
    frame_start = 0;
    portEXIT_CRITICAL(&lock);
    report_start = esp_timer_get_time();
    baseline = false;
}

/* Начало соответствует первому непустому списку областей LVGL */
void Performance_Start(lv_disp_drv_t *display)
{
    if (!atomic_load(&enabled))
        return;
    frame_start = esp_timer_get_time();
    wait_us = 0;
    setup_us = 0;
    failed_frame = false;
}

/* Только ожидания внутри текущего обновления входят в поправку */
void Performance_Wait(bool begin)
{
    if (!atomic_load(&enabled))
        return;
    if (begin)
        wait_start = esp_timer_get_time();
    else
        wait_us += esp_timer_get_time() - wait_start;
}

/* Метка последней полосы сохраняет начало именно ее кадра до IRQ */
void Performance_Flush(bool last)
{
    if (!atomic_load(&enabled) || !frame_start)
        return;
    portENTER_CRITICAL(&lock);
    submit = esp_timer_get_time();
    submit_begin = submit;
    last_stripe = last;
    flight_failed = failed_frame;
    flight_start = frame_start;
    flight_draw = submit - frame_start - wait_us - setup_us;
    portEXIT_CRITICAL(&lock);
}

/* Из следующего интервала подготовки вычитается время постановки текущей полосы */
void Performance_Queued(void)
{
    if (atomic_load(&enabled) && frame_start)
        setup_us += esp_timer_get_time() - submit_begin;
}

/* Успешный IRQ последней полосы завершает один кадр независимо от числа полос */
void Performance_Done(void)
{
    if (!atomic_load(&enabled))
        return;
    int64_t end = esp_timer_get_time();
    portENTER_CRITICAL_ISR(&lock);
    if (submit) {
        frame_transfer_us += end - submit;
        if (last_stripe && !flight_failed) {
#ifdef PETBOX_AUDIO_DIAG
            ProbeFrameDone(end);
#endif
            window.transfer_us += frame_transfer_us;
            unsigned delay = end - flight_start;
            ++window.frames;
            window.draw_us += flight_draw;
            window.frame_us += delay;
            if (delay > window.worst_us)
                window.worst_us = delay;
        }
        if (last_stripe)
            frame_transfer_us = 0;
        submit = 0;
    }
    portEXIT_CRITICAL_ISR(&lock);
}

/* Кадр с потерянной областью не попадает в FPS */
void Performance_Failed(void)
{
    failed_frame = true;
    portENTER_CRITICAL(&lock);
    frame_transfer_us = 0;
    submit = 0;
    portEXIT_CRITICAL(&lock);
}

/* Раз в секунду штатный монитор получает статистику и минимальные остатки стеков */
void Performance_Report(void)
{
#ifdef PETBOX_AUDIO_DIAG
    // Задача графики включает измерение у себя, пока USB снимает интервалы кадров.
    bool recording = atomic_load(&probe_active);
    if (recording && !atomic_load(&enabled)) {
        Performance_Enable(true);
        probe_enabled_performance = true;
    } else if (!recording && probe_enabled_performance) {
        probe_enabled_performance = false;
        Performance_Enable(false);
    }
#endif
    if (!atomic_load(&enabled))
        return;
    int64_t now = esp_timer_get_time();
    int64_t elapsed = now - report_start;
    if (elapsed < 1000000)
        return;

    portENTER_CRITICAL(&lock);
    Window_t sample = window;
    window = (Window_t){0};
    portEXIT_CRITICAL(&lock);
    report_start = now;
    unsigned divisor = sample.frames ? sample.frames : 1;
    ESP_LOGI("perf", "fps=%.1f frame_avg_us=%" PRIu64 " frame_max_us=%u draw_est_us=%" PRIu64
        " transfer_us_per_frame=%" PRIu64 " SRAM=%u DMA=%u PSRAM=%u",
        sample.frames * 1000000.0 / elapsed, sample.frame_us / divisor, sample.worst_us,
        sample.draw_us / divisor, sample.transfer_us / divisor,
        (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
        (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA),
        (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));

    enum { TASK_LIMIT = 24 };
    static TaskStatus_t *tasks; // Снимок по номеру задачи в PSRAM
    if (!tasks)
        tasks = heap_caps_malloc(TASK_LIMIT * sizeof(*tasks), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!tasks)
        return;
    unsigned count = uxTaskGetSystemState(tasks, TASK_LIMIT, NULL);
    for (unsigned index = 0; index < count; ++index) {
        const TaskStatus_t *task = &tasks[index];
        bool show_stack = !strcmp(task->pcTaskName, "audio") || !strcmp(task->pcTaskName, "ui") ||
            !strcmp(task->pcTaskName, "board");
#ifdef PETBOX_AUDIO_DIAG
        show_stack |= !strcmp(task->pcTaskName, "weather") || !strcmp(task->pcTaskName, "network") ||
            !strcmp(task->pcTaskName, "remote_settings") || !strcmp(task->pcTaskName, "message_net");
#endif
        if (show_stack)
            ESP_LOGI("perf", "%s stack_min_bytes=%u", task->pcTaskName, (unsigned)task->usStackHighWaterMark);
        if (!strcmp(task->pcTaskName, "IDLE0") || !strcmp(task->pcTaskName, "IDLE1")) {
            unsigned core = task->pcTaskName[4] - '0';
            uint32_t idle_us = task->ulRunTimeCounter - previous_idle[core];
            if (baseline) {
                unsigned idle_pct = idle_us * 100ULL / elapsed;
                ESP_LOGI("perf", "CPU%u load=%u%%", core, idle_pct < 100 ? 100 - idle_pct : 0);
            }
            previous_idle[core] = task->ulRunTimeCounter;
        }
    }
    baseline = count != 0;
}
