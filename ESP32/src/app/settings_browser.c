#include "settings_browser.h"

#include <stdatomic.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"

typedef enum { BROWSER_SETTING, BROWSER_ALARM, BROWSER_PET_NAME } BrowserChangeKind_t;

typedef struct {
    Setting_t field; // Параметр запроса
    unsigned value;  // Значение в единицах параметра
} BrowserSetting_t;

typedef struct {
    unsigned slot;        // Номер будильника от 0 до ALARM_COUNT - 1
    AlarmConfig_t config; // Новые параметры будильника
} BrowserAlarm_t;

typedef struct {
    BrowserChangeKind_t kind; // Вид запроса браузера
    uint32_t serial;          // Номер запроса браузера
    union {
        BrowserSetting_t setting; // Поля настройки при BROWSER_SETTING
        BrowserAlarm_t alarm;     // Поля расписания при BROWSER_ALARM
        char name[PET_NAME_BYTES]; // UTF-8 по индексу байта при BROWSER_PET_NAME
    } change; // Данные по виду команды
} BrowserChange_t;

typedef struct {
    uint32_t serial; // Номер завершенного запроса
    bool saved;     // Подтверждение записи в NVS
} BrowserResult_t;

enum { BROWSER_RESULTS = 8 };
typedef struct {
    BrowserResult_t entries[BROWSER_RESULTS]; // Результаты по остатку номера запроса
} BrowserResults_t;

static QueueHandle_t snapshots, commands, results, backups;
static BrowserResults_t completed;
static atomic_bool busy;
static uint32_t next_serial, pending_write;
static BrowserChange_t pending;
static Settings_t published;
static bool published_ready;

void SettingsBrowser_Init(void)
{
    snapshots = xQueueCreate(1, sizeof(Settings_t));
    commands = xQueueCreate(1, sizeof(BrowserChange_t));
    results = xQueueCreate(1, sizeof(BrowserResults_t));
    backups = xQueueCreate(1, sizeof(Settings_t));
}

bool SettingsBrowser_Snapshot(Settings_t *snapshot)
{
    return snapshots && xQueuePeek(snapshots, snapshot, 0) == pdTRUE;
}

bool SettingsBrowser_Busy(void)
{
    return atomic_load(&busy);
}

/* Один запрос владеет очередью до подтверждения записи. */
static bool Request(BrowserChange_t change, uint32_t *serial)
{
    if (!commands || !results || !serial || atomic_exchange(&busy, true))
        return false;

    if (!++next_serial)
        ++next_serial;
    change.serial = next_serial;
    if (xQueueSend(commands, &change, 0) != pdTRUE) {
        atomic_store(&busy, false);
        return false;
    }
    *serial = change.serial;
    return true;
}

bool SettingsBrowser_Request(Setting_t setting, unsigned value, uint32_t *serial)
{
    if (setting != SET_LIGHT && setting != SET_VOLUME && setting != SET_SOUNDS &&
        setting != SET_SENSE && setting != SET_SLEEP && setting != SET_DND && setting != SET_TEMPERAMENT)
        return false;
    if (value < Setting_Min(setting) || value > Setting_Max(setting))
        return false;
    BrowserChange_t change = { .kind = BROWSER_SETTING, .change.setting = {setting, value} };
    return Request(change, serial);
}

bool SettingsBrowser_RequestAlarm(unsigned slot, AlarmConfig_t config, uint32_t *serial)
{
    if (slot >= ALARM_COUNT || !Alarm_Valid(config))
        return false;
    BrowserChange_t change = { .kind = BROWSER_ALARM, .change.alarm = {slot, config} };
    return Request(change, serial);
}

bool SettingsBrowser_RequestPetName(const char *name, uint32_t *serial)
{
    if (!Settings_PetNameValid(name))
        return false;
    BrowserChange_t change = { .kind = BROWSER_PET_NAME };
    memcpy(change.change.name, name, strlen(name) + 1);
    return Request(change, serial);
}

bool SettingsBrowser_StageBackup(const Settings_t *snapshot)
{
    return backups && snapshot && xQueueSend(backups, snapshot, 0) == pdTRUE;
}

bool SettingsBrowser_TakeBackup(Settings_t *snapshot)
{
    return backups && snapshot && xQueueReceive(backups, snapshot, 0) == pdTRUE;
}

bool SettingsBrowser_Result(uint32_t serial, bool *saved)
{
    BrowserResults_t snapshot;
    if (!serial || !saved || !results || xQueuePeek(results, &snapshot, 0) != pdTRUE)
        return false;
    BrowserResult_t result = snapshot.entries[serial % BROWSER_RESULTS];
    if (result.serial != serial)
        return false;
    *saved = result.saved;
    return true;
}

/* Снимок подтверждает всю запрошенную запись после возможной местной правки. */
static bool Matches(const Settings_t *settings, const BrowserChange_t *request)
{
    if (request->kind == BROWSER_SETTING)
        return Setting_Value(settings, request->change.setting.field) == request->change.setting.value;
    if (request->kind == BROWSER_PET_NAME)
        return strcmp(settings->pet_name, request->change.name) == 0;
    const BrowserAlarm_t *alarm = &request->change.alarm;
    return memcmp(&settings->alarms[alarm->slot], &alarm->config, sizeof(alarm->config)) == 0;
}

/* Прикладная задача исполняет команду вместе с местными настройками. */
void SettingsBrowser_Update(App_t *app)
{
    if (commands && !pending_write && xQueueReceive(commands, &pending, 0) == pdTRUE) {
        if (pending.kind == BROWSER_ALARM) {
            const BrowserAlarm_t *alarm = &pending.change.alarm;
            App_ScheduleSave(app, false, alarm->slot, alarm->config, &pending_write);
        }
        else if (pending.kind == BROWSER_PET_NAME)
            App_SetPetName(app, pending.change.name, &pending_write);
        else {
            const BrowserSetting_t *setting = &pending.change.setting;
            int delta = (int)setting->value - (int)Setting_Value(&app->settings, setting->field);
            pending_write = App_Adjust(app, setting->field, delta);
        }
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
            .saved = !app->sensors.storage_error && Matches(&app->settings, &pending) };
        completed.entries[result.serial % BROWSER_RESULTS] = result;
        xQueueOverwrite(results, &completed);
        pending_write = 0;
        atomic_store(&busy, false);
    }
}
