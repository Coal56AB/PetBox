#include "settings_browser.h"

#include <stdatomic.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"

typedef enum { BROWSER_SETTING, BROWSER_ALARM, BROWSER_PET_NAME, BROWSER_PALETTE,
    BROWSER_CLOCK, BROWSER_CLOCK_TIME } BrowserChangeKind_t;

typedef struct {
    Setting_t field; // Параметр запроса
    unsigned value;  // Значение в единицах параметра
} BrowserSetting_t;

typedef struct {
    unsigned slot;        // Номер будильника от 0 до ALARM_COUNT - 1
    AlarmConfig_t config; // Новые параметры будильника
    uint32_t date;        // Дата ГГГГММДД либо 0
    bool used;            // Слот создан
    bool dated;           // Запрос содержит дату и наличие слота
} BrowserAlarm_t;

typedef struct {
    int quarters;       // Смещение UTC в четвертях часа
    bool automatic;     // Синхронизация по сети
    bool by_city;       // Смещение по городу прогноза
} BrowserClock_t;

typedef struct {
    BrowserChangeKind_t kind; // Вид запроса браузера
    uint32_t serial;          // Номер запроса браузера
    union {
        BrowserSetting_t setting; // Поля настройки при BROWSER_SETTING
        BrowserAlarm_t alarm;     // Поля расписания при BROWSER_ALARM
        char name[PET_NAME_BYTES]; // UTF-8 по индексу байта при BROWSER_PET_NAME
        uint32_t colors[PET_COLOR_COUNT]; // RGB888 по роли палитры
        BrowserClock_t clock;       // Параметры синхронизации RTC
        struct tm date;             // Запрошенная местная дата и время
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
static int64_t pending_clock_until; // Предел ожидания чтения RTC, мс с запуска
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
    BrowserChange_t change = { .kind = BROWSER_ALARM, .change.alarm = { .slot = slot, .config = config, .used = true } };
    return Request(change, serial);
}

bool SettingsBrowser_RequestAlarmSlot(unsigned slot, bool used, AlarmConfig_t config, uint32_t date, uint32_t *serial)
{
    if (slot >= ALARM_COUNT || (used && (!Alarm_Valid(config) ||
            (date && (!config.enabled || config.days || !Alarm_DateValid(date))))))
        return false;
    BrowserChange_t change = { .kind = BROWSER_ALARM, .change.alarm = {
        .slot = slot, .config = config, .date = date, .used = used, .dated = true } };
    return Request(change, serial);
}

bool SettingsBrowser_RequestPetName(const char *name, uint32_t *serial)
{
    if (!Settings_PetNameEditValid(name))
        return false;
    BrowserChange_t change = { .kind = BROWSER_PET_NAME };
    memcpy(change.change.name, name, strlen(name) + 1);
    return Request(change, serial);
}

bool SettingsBrowser_RequestPalette(const uint32_t colors[PET_COLOR_COUNT], uint32_t *serial)
{
    BrowserChange_t change = { .kind = BROWSER_PALETTE };
    for (unsigned role = 0; role < PET_COLOR_COUNT; ++role) {
        if (colors[role] > 0xffffff)
            return false;
        change.change.colors[role] = colors[role];
    }
    return Request(change, serial);
}

bool SettingsBrowser_RequestClock(int quarters, bool automatic, bool by_city, uint32_t *serial)
{
    if (quarters < -CLOCK_ZONE_ZERO || quarters > CLOCK_ZONE_MAX - CLOCK_ZONE_ZERO)
        return false;
    BrowserChange_t change = { .kind = BROWSER_CLOCK, .change.clock = { quarters, automatic, by_city } };
    return Request(change, serial);
}

bool SettingsBrowser_RequestClockTime(struct tm date, uint32_t *serial)
{
    if (!Alarm_Date(&date, false) || date.tm_hour < 0 || date.tm_hour > 23 ||
            date.tm_min < 0 || date.tm_min > 59)
        return false;
    date.tm_sec = 0;
    date.tm_isdst = -1;
    if (mktime(&date) == (time_t)-1)
        return false;
    BrowserChange_t change = { .kind = BROWSER_CLOCK_TIME, .change.date = date };
    return Request(change, serial);
}

bool SettingsBrowser_ClockMatches(const struct tm *actual, const struct tm *requested)
{
    struct tm first = *actual, second = *requested;
    first.tm_sec = second.tm_sec = 0;
    first.tm_isdst = second.tm_isdst = -1;
    time_t received = mktime(&first), wanted = mktime(&second);
    return received != (time_t)-1 && wanted != (time_t)-1 && received >= wanted && received - wanted <= 60;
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
    if (request->kind == BROWSER_PALETTE) {
        uint32_t colors[PET_COLOR_COUNT]; // RGB888 по роли палитры
        Settings_GetPalette(settings, colors);
        return !memcmp(colors, request->change.colors, sizeof(colors));
    }
    if (request->kind == BROWSER_CLOCK) {
        const BrowserClock_t *clock = &request->change.clock;
        return Setting_ClockZone(settings) == clock->quarters && Setting_ClockAuto(settings) == clock->automatic &&
            Setting_ClockZoneByCity(settings) == clock->by_city;
    }
    const BrowserAlarm_t *alarm = &request->change.alarm;
    if (alarm->dated) {
        if (((settings->alarm_slots >> alarm->slot) & 1u) != alarm->used)
            return false;
        if (!alarm->used)
            return true;
        if (settings->alarm_dates[alarm->slot] != alarm->date)
            return false;
    }
    return memcmp(&settings->alarms[alarm->slot], &alarm->config, sizeof(alarm->config)) == 0;
}

/* Результат публикуется для того же номера запроса после записи. */
static void Finish(bool saved)
{
    BrowserResult_t result = { .serial = pending.serial, .saved = saved };
    completed.entries[result.serial % BROWSER_RESULTS] = result;
    xQueueOverwrite(results, &completed);
    pending_write = 0;
    pending_clock_until = 0;
    atomic_store(&busy, false);
}

/* Прикладная задача исполняет команду вместе с местными настройками. */
void SettingsBrowser_Update(App_t *app)
{
    if (commands && !pending_write && !pending_clock_until && xQueueReceive(commands, &pending, 0) == pdTRUE) {
        if (pending.kind == BROWSER_ALARM) {
            const BrowserAlarm_t *alarm = &pending.change.alarm;
            if (!alarm->used)
                App_AlarmDeleteTracked(app, alarm->slot, &pending_write);
            else if (alarm->dated)
                App_ScheduleSaveDated(app, false, alarm->slot, alarm->config, alarm->date, &pending_write);
            else
                App_ScheduleSave(app, false, alarm->slot, alarm->config, &pending_write);
        }
        else if (pending.kind == BROWSER_PET_NAME)
            App_SetPetName(app, pending.change.name, &pending_write);
        else if (pending.kind == BROWSER_PALETTE)
            pending_write = App_SetPalette(app, pending.change.colors);
        else if (pending.kind == BROWSER_CLOCK) {
            const BrowserClock_t *clock = &pending.change.clock;
            pending_write = App_ClockZone(app, clock->quarters, clock->automatic, clock->by_city);
        }
        else if (pending.kind == BROWSER_CLOCK_TIME) {
            if (Setting_ClockAuto(&app->settings) || !Services_SetClock(pending.change.date))
                Finish(false);
            else
                pending_clock_until = App_Now() + 10000;
        }
        else {
            const BrowserSetting_t *setting = &pending.change.setting;
            int delta = (int)setting->value - (int)Setting_Value(&app->settings, setting->field);
            pending_write = App_Adjust(app, setting->field, delta);
        }
        if (!pending_write && pending.kind != BROWSER_CLOCK_TIME)
            pending_write = Services_Save(&app->settings);
    }
    if (snapshots && (!published_ready || memcmp(&published, &app->settings, sizeof(published)) != 0)) {
        published = app->settings;
        published_ready = true;
        xQueueOverwrite(snapshots, &published);
    }
    if (pending_write && app->sensors.settings_write &&
        (int32_t)(app->sensors.settings_write - pending_write) >= 0) {
        Finish(!app->sensors.storage_error && Matches(&app->settings, &pending));
    }
    if (pending_clock_until) {
        if (app->sensors.clock_valid && SettingsBrowser_ClockMatches(&app->sensors.date, &pending.change.date))
            Finish(true);
        else if (App_Now() >= pending_clock_until)
            Finish(false);
    }
}
