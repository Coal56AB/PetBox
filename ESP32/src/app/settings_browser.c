#include "settings_browser.h"

#include <stdatomic.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"

typedef struct {
    Setting_t setting; // Параметр запроса
    unsigned value;    // Значение в единицах параметра
    uint32_t serial;   // Номер запроса браузера
} BrowserChange_t;

typedef struct {
    uint32_t serial; // Номер завершенного запроса
    bool saved;     // Подтверждение записи в NVS
} BrowserResult_t;

static QueueHandle_t snapshots, commands, results;
static atomic_bool busy;
static uint32_t next_serial, pending_write;
static BrowserChange_t pending;
static Settings_t published;
static bool published_ready;

void SettingsBrowser_Init(void)
{
    snapshots = xQueueCreate(1, sizeof(Settings_t));
    commands = xQueueCreate(1, sizeof(BrowserChange_t));
    results = xQueueCreate(1, sizeof(BrowserResult_t));
}

bool SettingsBrowser_Snapshot(Settings_t *snapshot)
{
    return snapshots && xQueuePeek(snapshots, snapshot, 0) == pdTRUE;
}

bool SettingsBrowser_Request(Setting_t setting, unsigned value, uint32_t *serial)
{
    if (!commands || !results || (setting != SET_LIGHT && setting != SET_VOLUME &&
        setting != SET_SOUNDS && setting != SET_SENSE && setting != SET_SLEEP && setting != SET_DND))
        return false;
    if (value < Setting_Min(setting) || value > Setting_Max(setting) || atomic_exchange(&busy, true))
        return false;

    if (!++next_serial)
        ++next_serial;
    BrowserChange_t change = { .setting = setting, .value = value, .serial = next_serial };
    if (xQueueSend(commands, &change, 0) != pdTRUE) {
        atomic_store(&busy, false);
        return false;
    }
    *serial = change.serial;
    return true;
}

bool SettingsBrowser_Result(uint32_t serial, bool *saved)
{
    BrowserResult_t result;
    if (!results || xQueuePeek(results, &result, 0) != pdTRUE || result.serial != serial)
        return false;
    *saved = result.saved;
    return true;
}

/* Прикладная задача исполняет команду вместе с местными настройками. */
void SettingsBrowser_Update(App_t *app)
{
    if (commands && !pending_write && xQueueReceive(commands, &pending, 0) == pdTRUE) {
        int delta = (int)pending.value - (int)Setting_Value(&app->settings, pending.setting);
        pending_write = App_Adjust(app, pending.setting, delta);
        if (!pending_write)
            pending_write = Services_Save(&app->settings);
    }
    if (snapshots && (!published_ready || memcmp(&published, &app->settings, sizeof(published)) != 0)) {
        published = app->settings;
        published_ready = true;
        xQueueOverwrite(snapshots, &published);
    }
    if (pending_write && app->sensors.settings_write &&
        (int32_t)(app->sensors.settings_write - pending_write) >= 0) {
        BrowserResult_t result = { .serial = pending.serial,
            .saved = !app->sensors.storage_error && Setting_Value(&app->settings, pending.setting) == pending.value };
        xQueueOverwrite(results, &result);
        pending_write = 0;
        atomic_store(&busy, false);
    }
}
