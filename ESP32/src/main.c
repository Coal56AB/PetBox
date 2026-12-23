#include "app/app.h"
#include "display/display_port.h"
#include "diagnostics/performance.h"
#include "diagnostics/audio_probe.h"
#include "diagnostics/diagnostic_log.h"
#include "diagnostics/ota_boot.h"
#include "network/network.h"
#include "network/ota_update.h"
#include "network/weather_service.h"
#include "ui/ui.h"
#include "ui/motion.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/task.h"

static Board_t board;
static App_t app;
static bool startup_ok;
static int64_t reveal_until_ms;
enum { TOUCH_REVEAL_MS = 5000, UI_ACTIVE_PERIOD_MS = 2 };

/* Касание открывает лицо и передается распознавателю без смены жеста */
static void TouchSample(bool down, int x, int y)
{
    if (down)
        reveal_until_ms = App_Now() + TOUCH_REVEAL_MS;
    Ui_Touch(down, x, y);
}

/* Сон приглушает подсветку на лице и при переходе из истории к часам. */
static unsigned BacklightLevel(int64_t now_ms, bool *dimmed)
{
    unsigned normal = Ui_BacklightLevel();
    *dimmed = false;
    bool clock = Ui_SleepClockDimming();
    if ((!Ui_FaceVisible() && !clock) || app.alarms.ringing || app.finished || now_ms < reveal_until_ms ||
        (!app.settings.dnd && now_ms < app.reminder_until_ms))
        return normal;
    if (app.pet.mood != PET_DROWSY && app.pet.mood != PET_SLEEP)
        return normal;
    *dimmed = true;
    unsigned minimum = Setting_Min(SET_LIGHT);
    if (clock)
        return minimum;
    unsigned reduced = (normal + 1) / 2;
    return reduced > minimum ? reduced : minimum;
}

/* Переходы сна меняют подсветку постепенно. Ползунок яркости действует сразу. */
static void UpdateBacklight(int64_t now_ms)
{
    static int64_t started_ms; // Начало текущего изменения, мс
    static unsigned start, target, level; // Уровни подсветки, проценты
    static bool was_dimmed;
    bool dimmed;
    unsigned next = BacklightLevel(now_ms, &dimmed);
    if (next != target) {
        start = level;
        target = next;
        started_ms = dimmed || was_dimmed ? now_ms : 0;
    }
    was_dimmed = dimmed;
    int64_t elapsed = now_ms - started_ms;
    level = !started_ms || elapsed >= UI_MOTION_FEEDBACK_MS ? target :
        UiMotion_Value(start, target, elapsed, UI_MOTION_FEEDBACK_MS);
    Display_Brightness(level);
}

/* Ядро 1 владеет LVGL и прикладными состояниями */
static void UiTask(void *unused)
{
    bool screen = Display_Init(TouchSample) == ESP_OK;
    if (screen) {
        if (Ui_Init(&app)) {
            // Первый кадр завершает отрисовку при выключенной подсветке.
            lv_refr_now(NULL);
            Display_Brightness(Ui_BacklightLevel());
            ESP_LOGI("ui", "PetBox display ready");
        }
        else {
            screen = false;
            ESP_LOGE("ui", "UI memory unavailable");
        }
    }
    else
        ESP_LOGE("ui", "LCD unavailable");

    int64_t previous_ms = App_Now();
    for (;;) {
        if (AudioProbe_Paused()) {
            OtaUpdate_SetAutoReady(false);
            vTaskDelay(pdMS_TO_TICKS(10));
            continue;
        }
        App_Update(&app, !screen || Ui_FaceVisible());
        int64_t now = App_Now();
        if (screen) {
            lv_tick_inc((uint32_t)(now - previous_ms));
            Ui_Update();
#ifdef PETBOX_AUDIO_DIAG
            Display_ProbePoll();
#endif
            lv_timer_handler();
            OtaBoot_ReportHealth(startup_ok && app.audio.ready && Display_HasTransfer());
            UpdateBacklight(now);
            Performance_Report();
        }
        OtaUpdate_SetAutoReady(screen && Ui_FirmwareIdle() && App_FirmwareReady(&app));
        previous_ms = now;
        vTaskDelay(pdMS_TO_TICKS(UI_ACTIVE_PERIOD_MS));
    }
}

/* Готовит общие ресурсы до запуска их владельцев */
void app_main(void)
{
    if (!DiagnosticLog_Init())
        ESP_LOGW("diagnostic", "Log queue unavailable");
    OtaBoot_Begin();
    OtaUpdate_Init();
    bool board_ready = Board_Init(&board) == ESP_OK;
    if (!board_ready)
        ESP_LOGW("board", "Peripheral reset unavailable");
    App_Init(&app);
    bool settings_ready = Services_LoadSettings(&app.settings);
    App_ApplyPetProfile(&app);
    if (!Services_Init(&board)) {
        ESP_LOGE("board", "Input service unavailable");
        return;
    }
    bool audio_started = Audio_Init(&board, app.settings.values[SET_VOLUME], app.settings.values[SET_SENSE],
        app.settings.music_origin);
    if (!audio_started)
        ESP_LOGE("audio", "Audio task unavailable");
    startup_ok = board_ready && settings_ready && audio_started;
    if (xTaskCreatePinnedToCoreWithCaps(UiTask, "ui", 8192, NULL, 4, NULL, 1,
            MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS)
        ESP_LOGE("ui", "UI task unavailable");
    if (!Network_Init())
        ESP_LOGW("net", "Wi-Fi task unavailable");
    if (!Weather_Init())
        ESP_LOGW("net", "Weather task unavailable");
    AudioProbe_Init();
}
