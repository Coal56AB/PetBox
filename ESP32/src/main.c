#include "app/app.h"
#include "display/display_port.h"
#include "diagnostics/performance.h"
#include "diagnostics/audio_probe.h"
#include "diagnostics/ota_boot.h"
#include "network/network.h"
#include "network/weather_service.h"
#include "ui/ui.h"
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

/* Сон приглушает подсветку лишь на открытом лице питомца */
static unsigned BacklightLevel(int64_t now_ms)
{
    unsigned normal = Ui_BacklightLevel();
    if (!Ui_FaceVisible() || app.alarms.ringing || app.finished || now_ms < reveal_until_ms ||
        (!app.settings.dnd && now_ms < app.reminder_until_ms))
        return normal;
    if (app.pet.mood != PET_DROWSY && app.pet.mood != PET_SLEEP)
        return normal;
    unsigned minimum = Setting_Min(SET_LIGHT);
    if (Ui_SleepClockVisible())
        return minimum;
    unsigned dimmed = (normal + 1) / 2;
    return dimmed > minimum ? dimmed : minimum;
}

/* Ядро 1 владеет LVGL и прикладными состояниями */
static void UiTask(void *unused)
{
    bool screen = Display_Init(TouchSample) == ESP_OK;
    if (screen) {
        Ui_Init(&app);
        Display_Brightness(app.settings.values[SET_LIGHT]);
        ESP_LOGI("ui", "PetBox display ready");
    }
    else
        ESP_LOGE("ui", "LCD unavailable");

    int64_t previous_ms = App_Now();
    for (;;) {
        if (AudioProbe_Paused()) {
            vTaskDelay(pdMS_TO_TICKS(10));
            continue;
        }
        App_Update(&app, !screen || Ui_FaceVisible());
        int64_t now = App_Now();
        if (screen) {
            lv_tick_inc((uint32_t)(now - previous_ms));
            Ui_Update();
            lv_timer_handler();
            OtaBoot_ReportHealth(startup_ok && app.audio.ready && Display_HasTransfer());
            unsigned level = BacklightLevel(now);
            Display_Brightness(level);
            Performance_Report();
        }
        previous_ms = now;
        vTaskDelay(pdMS_TO_TICKS(UI_ACTIVE_PERIOD_MS));
    }
}

/* Готовит общие ресурсы до запуска их владельцев */
void app_main(void)
{
    OtaBoot_Begin();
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
