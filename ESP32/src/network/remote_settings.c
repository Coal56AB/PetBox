#include "remote_settings.h"

#include <inttypes.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include "app/messages.h"
#include "app/settings_browser.h"
#include "cJSON.h"
#include "esp_heap_caps.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/task.h"
#include "network.h"
#include "network_https.h"
#include "nvs.h"
#include "remote_firmware.h"
#include "weather_service.h"

enum { URL_BYTES = 272, TOKEN_BYTES = 97, RESPONSE_BYTES = 384, POLL_MS = 4000, SAVE_POLL_MS = 250, SNAPSHOT_MS = 30000 };
enum { PAIR_LIFETIME_MS = 300000, PAIR_RETRY_MS = 20000 };
enum { SNAPSHOT_JSON_BYTES = 1024 };

typedef struct {
    const char *key; // Имя настройки в HTTPS
    Setting_t id; // Параметр общей очереди настроек
} RemoteField_t;

typedef struct {
    int latitude; // Сотые доли градуса
    int longitude; // Сотые доли градуса
    char name[WEATHER_PLACE_BYTES]; // UTF-8 по позиции байта
    char country[WEATHER_COUNTRY_BYTES]; // Код страны по позиции байта
} RemotePlace_t;

static const RemoteField_t fields[] = { // Порядок значений снимка
    {"brightness", SET_LIGHT}, {"volume", SET_VOLUME}, {"sensitivity", SET_SENSE},
    {"sleep", SET_SLEEP}, {"sounds", SET_SOUNDS}, {"dnd", SET_DND}, {"temperament", SET_TEMPERAMENT}
};
static const char *const alarm_keys[] = { // Ключ по номеру будильника
    "alarm_1", "alarm_2", "alarm_3"
};

typedef struct {
    char device[MESSAGE_ID_BYTES]; // ID устройства для Basic auth
    char token[TOKEN_BYTES]; // Пароль устройства, завершающий нуль включен
    char url[URL_BYTES]; // Адрес HTTPS API настроек
    char *ca; // Локальный доверенный сертификат PEM либо NULL
    char response[RESPONSE_BYTES]; // Байты временного JSON-ответа
    char payload[SNAPSHOT_JSON_BYTES]; // Байты снимка для HTTPS
    uint64_t job; // ID текущей удаленной команды либо 0
    uint32_t serial; // Номер команды в локальной очереди либо 0
    Setting_t setting; // Текущий параметр команды, SET_COUNT означает имя
    unsigned value; // Значение в единицах параметра
    char name[PET_NAME_BYTES]; // UTF-8 по позиции байта
    AlarmConfig_t alarm; // Снимок изменяемого расписания
    unsigned alarm_slot; // Номер будильника либо ALARM_COUNT без расписания
    RemotePlace_t place; // Место прогноза в текущей команде
    bool weather_change; // Команда передается владельцу прогноза
    bool supports_pet_name; // Сервер принимает имя в снимке
    bool supports_alarms; // Сервер принимает расписания в снимке
    bool supports_weather; // Сервер принимает место прогноза в снимке
    bool supports_background; // Сервер принимает цвет фона из палитры
    uint32_t reported_background; // Последний отправленный фон RGB888
    bool complete, saved; // Состояние локального изменения и записи NVS
    bool enabled_stored; // Последнее записанное положение переключателя
    int64_t report_at; // Срок следующего снимка, мс с запуска
    RemoteFirmware_t firmware; // Отчеты и опрос удаленного задания прошивки
} RemoteSettings_t;

static portMUX_TYPE pair_guard = portMUX_INITIALIZER_UNLOCKED;
static TaskHandle_t remote_task; // Задача получает уведомление от экрана
static const char *remote_url; // Неизменный адрес из конфигурации задачи
static bool remote_enabled; // Запрошенное положение переключателя
static RemotePairStatus_t pair_status; // Состояние запроса в снимке экрана
static unsigned pair_generation; // Номер запроса допускает отбрасывание позднего результата
static int64_t pair_requested_at; // Метка запроса кода, мс с запуска
static int64_t pair_until; // Время истечения кода, мс с запуска
static char pair_code[REMOTE_PAIR_CODE_BYTES]; // Код по позиции символа

bool RemoteSettings_Available(void)
{
    taskENTER_CRITICAL(&pair_guard);
    bool available = remote_task != NULL;
    taskEXIT_CRITICAL(&pair_guard);
    return available;
}

bool RemoteSettings_Enabled(void)
{
    taskENTER_CRITICAL(&pair_guard);
    bool enabled = remote_enabled;
    taskEXIT_CRITICAL(&pair_guard);
    return enabled;
}

void RemoteSettings_SetEnabled(bool enabled)
{
    taskENTER_CRITICAL(&pair_guard);
    TaskHandle_t notify = NULL;
    if (remote_task && remote_enabled != enabled) {
        remote_enabled = enabled;
        pair_status = enabled ? REMOTE_PAIR_IDLE : REMOTE_PAIR_DISABLED;
        ++pair_generation;
        memset(pair_code, 0, sizeof(pair_code));
        notify = remote_task;
    }
    taskEXIT_CRITICAL(&pair_guard);
    if (notify)
        xTaskNotifyGive(notify);
}

void RemoteSettings_RequestPair(void)
{
    int64_t now = esp_timer_get_time() / 1000;
    taskENTER_CRITICAL(&pair_guard);
    if (pair_status != REMOTE_PAIR_DISABLED && pair_status != REMOTE_PAIR_WAIT) {
        pair_status = REMOTE_PAIR_WAIT;
        ++pair_generation;
        pair_requested_at = now;
        memset(pair_code, 0, sizeof(pair_code));
    }
    TaskHandle_t notify = remote_task;
    taskEXIT_CRITICAL(&pair_guard);
    if (notify)
        xTaskNotifyGive(notify);
}

RemotePairStatus_t RemoteSettings_PairStatus(char code[REMOTE_PAIR_CODE_BYTES])
{
    int64_t now = esp_timer_get_time() / 1000;
    taskENTER_CRITICAL(&pair_guard);
    if (pair_status == REMOTE_PAIR_READY && now >= pair_until) {
        pair_status = REMOTE_PAIR_IDLE;
        memset(pair_code, 0, sizeof(pair_code));
    }
    RemotePairStatus_t status = pair_status;
    if (code)
        memcpy(code, pair_code, sizeof(pair_code));
    taskEXIT_CRITICAL(&pair_guard);
    return status;
}

bool RemoteSettings_PairLink(char *url, size_t capacity)
{
    if (!url || !capacity)
        return false;
    url[0] = '\0';
    char code[REMOTE_PAIR_CODE_BYTES]; // Код по позиции символа
    if (RemoteSettings_PairStatus(code) != REMOTE_PAIR_READY)
        return false;

    // Адрес неизменен с момента запуска задачи.
    size_t base = strlen(remote_url) - (sizeof("/api/device/settings") - 1);
    int bytes = snprintf(url, capacity, "%.*s/settings#pair=%s", (int)base, remote_url, code);
    if (bytes < 0 || (size_t)bytes >= capacity) {
        url[0] = '\0';
        return false;
    }
    return true;
}

/* Код становится видимым после подтверждения от сервера. */
static void RegisterPair(RemoteSettings_t *remote, const NetworkHttpsAuth_t *auth)
{
    taskENTER_CRITICAL(&pair_guard);
    bool requested = pair_status == REMOTE_PAIR_WAIT;
    unsigned generation = pair_generation;
    taskEXIT_CRITICAL(&pair_guard);
    if (!requested)
        return;
    static const char alphabet[] = "0123456789ABCDEFGHJKMNPQRSTVWXYZ";
    unsigned char random[12]; // Случайные биты по индексу символа
    char code[REMOTE_PAIR_CODE_BYTES] = {0}; // Код с двумя разделителями
    esp_fill_random(random, sizeof(random));
    for (unsigned index = 0; index < sizeof(random); ++index)
        code[index + index / 4] = alphabet[random[index] & 31];
    code[4] = code[9] = '-';
    char url[URL_BYTES]; // Адрес регистрации кода по позиции байта
    size_t base = strlen(remote->url) - sizeof("/api/device/settings") + 1;
    snprintf(url, sizeof(url), "%.*s/api/device/pair", (int)base, remote->url);
    char json[32]; // Тело запроса по позиции байта
    size_t length = snprintf(json, sizeof(json), "{\"code\":\"%s\"}", code);
    NetworkHttpsPayload_t payload = { .content_type = "application/json", .data = json, .data_size = length,
        .retry_connect = true };
    size_t received;
    int status;
    int64_t now = esp_timer_get_time() / 1000;
    NetworkHttpsResult_t reply = NetworkHttps_SendAuth(url, false, auth, &payload,
        remote->response, sizeof(remote->response), &received, &status);
    bool retry = reply == NETWORK_HTTPS_CLOCK_UNAVAILABLE || reply == NETWORK_HTTPS_TRANSPORT_ERROR ||
        reply == NETWORK_HTTPS_TIMEOUT || (reply == NETWORK_HTTPS_HTTP_ERROR && status >= 500);
    int64_t finished_at = esp_timer_get_time() / 1000;
    taskENTER_CRITICAL(&pair_guard);
    if (generation != pair_generation) {
        taskEXIT_CRITICAL(&pair_guard);
        return;
    }
    if (reply == NETWORK_HTTPS_OK) {
        memcpy(pair_code, code, sizeof(pair_code));
        pair_until = now + PAIR_LIFETIME_MS;
        pair_status = REMOTE_PAIR_READY;
    }
    else if (!retry || finished_at - pair_requested_at >= PAIR_RETRY_MS)
        pair_status = REMOTE_PAIR_FAILED;
    taskEXIT_CRITICAL(&pair_guard);
}

static bool CopyString(const cJSON *object, const char *key, char *out, size_t capacity)
{
    const cJSON *field = cJSON_GetObjectItemCaseSensitive(object, key);
    return cJSON_IsString(field) && field->valuestring[0] && strlcpy(out, field->valuestring, capacity) < capacity;
}

/* URL принимает только настроенный сервер и неизменный путь команды. */
static bool LoadConfig(RemoteSettings_t *remote, const char *json)
{
    cJSON *root = cJSON_ParseWithOpts(json, NULL, true);
    char base[URL_BYTES]; // Базовый HTTPS URL по позиции байта
    bool valid = CopyString(root, "device_id", remote->device, sizeof(remote->device)) &&
        CopyString(root, "api_token", remote->token, sizeof(remote->token)) &&
        CopyString(root, "https_base", base, sizeof(base));
    cJSON_Delete(root);
    if (!valid || !Messages_ValidId(remote->device, false) || strncmp(base, "https://", 8) ||
            !base[8] || strpbrk(base + 8, "?#@\r\n \t"))
        return false;
    size_t length = strlen(base);
    if (base[length - 1] == '/')
        base[length - 1] = '\0';
    int bytes = snprintf(remote->url, sizeof(remote->url), "%s/api/device/settings", base);
    return bytes > 0 && (size_t)bytes < sizeof(remote->url);
}

static bool AlarmField(const cJSON *object, const char *key, uint8_t *value)
{
    const cJSON *field = cJSON_GetObjectItemCaseSensitive(object, key);
    if (!cJSON_IsNumber(field) || field->valuedouble < 0 || field->valuedouble > UINT8_MAX ||
            (double)(uint8_t)field->valuedouble != field->valuedouble)
        return false;
    *value = (uint8_t)field->valuedouble;
    return true;
}

/* Расписание обновляется целиком по номеру будильника. */
static bool DecodeAlarm(RemoteSettings_t *remote, const char *key, const cJSON *value)
{
    AlarmConfig_t config;
    if (!remote->supports_alarms || !cJSON_IsObject(value) ||
            !AlarmField(value, "hour", &config.hour) || !AlarmField(value, "minute", &config.minute) ||
            !AlarmField(value, "days", &config.days) || !AlarmField(value, "volume", &config.volume) ||
            !AlarmField(value, "enabled", &config.enabled) || !Alarm_Valid(config))
        return false;
    for (unsigned slot = 0; slot < sizeof(alarm_keys) / sizeof(*alarm_keys); ++slot) {
        if (!strcmp(key, alarm_keys[slot])) {
            remote->alarm_slot = slot;
            remote->alarm = config;
            return true;
        }
    }
    return false;
}

static bool PlaceText(const char *text, size_t capacity)
{
    size_t size = strnlen(text, capacity);
    if (size == capacity)
        return false;
    for (size_t index = 0; index < size; ++index) {
        unsigned byte = (unsigned char)text[index];
        unsigned next = index + 1 < size ? (unsigned char)text[index + 1] : 0;
        if (byte < 32 || byte == 127 || (byte == 0xc2 && next >= 128 && next < 160))
            return false;
    }
    return true;
}

static bool PlaceCountry(const char *country)
{
    return !country[0] || (strnlen(country, WEATHER_COUNTRY_BYTES) == 2 &&
        country[0] >= 'A' && country[0] <= 'Z' && country[1] >= 'A' && country[1] <= 'Z');
}

static bool Coordinate(const cJSON *object, const char *key, int limit, int *out)
{
    const cJSON *value = cJSON_GetObjectItemCaseSensitive(object, key);
    if (!cJSON_IsNumber(value) || value->valuedouble < -limit || value->valuedouble > limit ||
            (double)(int)value->valuedouble != value->valuedouble)
        return false;
    *out = (int)value->valuedouble;
    return true;
}

static bool DecodePlace(RemotePlace_t *place, const cJSON *value)
{
    const cJSON *name = cJSON_GetObjectItemCaseSensitive(value, "name");
    const cJSON *country = cJSON_GetObjectItemCaseSensitive(value, "country");
    if (!cJSON_IsObject(value) || !cJSON_IsString(name) || !name->valuestring[0] ||
            !PlaceText(name->valuestring, sizeof(place->name)) || !cJSON_IsString(country) ||
            !PlaceCountry(country->valuestring) ||
            !Coordinate(value, "lat", WEATHER_LAT_LIMIT, &place->latitude) ||
            !Coordinate(value, "lon", WEATHER_LON_LIMIT, &place->longitude))
        return false;
    strlcpy(place->name, name->valuestring, sizeof(place->name));
    strlcpy(place->country, country->valuestring, sizeof(place->country));
    return true;
}

/* Сетевая команда использует тот же диапазон и сохранение, что локальная. */
static bool DecodeJob(RemoteSettings_t *remote, size_t size)
{
    cJSON *root = cJSON_ParseWithLengthOpts(remote->response, size + 1, NULL, true);
    if (cJSON_IsObject(root)) {
        bool supports_name = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(root, "supports_pet_name"));
        bool supports_alarms = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(root, "supports_alarms"));
        bool supports_weather = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(root, "supports_weather_place"));
        bool supports_background = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(root, "supports_face_background"));
        if (remote->report_at == INT64_MAX || supports_name != remote->supports_pet_name ||
                supports_alarms != remote->supports_alarms || supports_weather != remote->supports_weather ||
                supports_background != remote->supports_background) {
            remote->supports_pet_name = supports_name;
            remote->supports_alarms = supports_alarms;
            remote->supports_weather = supports_weather;
            remote->supports_background = supports_background;
            remote->report_at = 0;
        }
    }
    const cJSON *pending = cJSON_GetObjectItemCaseSensitive(root, "pending");
    const cJSON *id = cJSON_GetObjectItemCaseSensitive(pending, "id");
    const cJSON *name = cJSON_GetObjectItemCaseSensitive(pending, "setting");
    const cJSON *value = cJSON_GetObjectItemCaseSensitive(pending, "value");
    bool valid = cJSON_IsNumber(id) && id->valuedouble >= 1 && id->valuedouble <= 9007199254740991.0 &&
        (double)(uint64_t)id->valuedouble == id->valuedouble && cJSON_IsString(name);
    if (valid) {
        remote->job = (uint64_t)id->valuedouble;
        remote->complete = true;
        remote->saved = false;
        remote->alarm_slot = ALARM_COUNT;
        remote->weather_change = false;
        if (remote->supports_pet_name && !strcmp(name->valuestring, "pet_name") &&
                cJSON_IsString(value) && Settings_PetNameValid(value->valuestring)) {
            remote->setting = SET_COUNT;
            strlcpy(remote->name, value->valuestring, sizeof(remote->name));
            remote->complete = false;
        }
        else if (cJSON_IsNumber(value)) {
            for (size_t index = 0; index < sizeof(fields) / sizeof(*fields); ++index) {
                Setting_t setting = fields[index].id;
                if (!strcmp(fields[index].key, name->valuestring) && value->valuedouble >= Setting_Min(setting) &&
                        value->valuedouble <= Setting_Max(setting) &&
                        (double)(unsigned)value->valuedouble == value->valuedouble) {
                    remote->setting = setting;
                    remote->value = (unsigned)value->valuedouble;
                    remote->complete = false;
                    break;
                }
            }
        }
        else if (DecodeAlarm(remote, name->valuestring, value))
            remote->complete = false;
        else if (remote->supports_weather && !strcmp(name->valuestring, "weather_place") &&
                DecodePlace(&remote->place, value)) {
            remote->weather_change = true;
            remote->complete = false;
        }
    }
    cJSON_Delete(root);
    return valid;
}

static bool AppendJson(RemoteSettings_t *remote, size_t *offset, const char *format, ...)
{
    size_t available = sizeof(remote->payload) - *offset;
    va_list arguments;
    va_start(arguments, format);
    int length = vsnprintf(remote->payload + *offset, available, format, arguments);
    va_end(arguments);
    if (length < 0 || (size_t)length >= available)
        return false;
    *offset += length;
    return true;
}

static bool AlarmsJson(RemoteSettings_t *remote, size_t *offset, const AlarmConfig_t alarms[ALARM_COUNT])
{
    for (unsigned slot = 0; slot < sizeof(alarm_keys) / sizeof(*alarm_keys); ++slot) {
        const AlarmConfig_t *alarm = &alarms[slot];
        if (!AppendJson(remote, offset,
            ",\"%s\":{\"hour\":%u,\"minute\":%u,\"days\":%u,\"volume\":%u,\"enabled\":%u}",
            alarm_keys[slot], alarm->hour, alarm->minute, alarm->days, alarm->volume, alarm->enabled))
            return false;
    }
    return true;
}

static bool WeatherJson(RemoteSettings_t *remote, size_t *offset, const WeatherStatus_t *weather)
{
    if (!weather->configured)
        return AppendJson(remote, offset, ",\"weather_place\":null");
    if (!AppendJson(remote, offset, ",\"weather_place\":{\"lat\":%d,\"lon\":%d,\"name\":",
            weather->latitude_cdeg, weather->longitude_cdeg))
        return false;
    const char *name = PlaceText(weather->place, sizeof(weather->place)) ? weather->place : "";
    cJSON *string = cJSON_CreateString(name);
    bool encoded = string && cJSON_PrintPreallocated(string, remote->payload + *offset,
        sizeof(remote->payload) - *offset, false);
    cJSON_Delete(string);
    if (!encoded)
        return false;
    *offset += strlen(remote->payload + *offset);
    return AppendJson(remote, offset, ",\"country\":\"%s\"}",
        PlaceCountry(weather->country) ? weather->country : "");
}

static bool Report(RemoteSettings_t *remote, const NetworkHttpsAuth_t *auth, const Settings_t *settings,
    const WeatherStatus_t *weather)
{
    char id[24] = "null"; // ID подтверждения по позиции цифры либо null
    if (remote->job)
        snprintf(id, sizeof(id), "%" PRIu64, remote->job);
    size_t bytes = 0;
    if (!AppendJson(remote, &bytes, "{\"values\":{"))
        return false;
    for (size_t index = 0; index < sizeof(fields) / sizeof(*fields); ++index) {
        if (!AppendJson(remote, &bytes, "%s\"%s\":%u", index ? "," : "", fields[index].key,
                Setting_Value(settings, fields[index].id)))
            return false;
    }
    /* Допустимое имя питомца не содержит символов, экранируемых в JSON. */
    if (remote->supports_pet_name && Settings_PetNameValid(settings->pet_name) &&
            !AppendJson(remote, &bytes, ",\"pet_name\":\"%s\"", settings->pet_name))
        return false;
    if (remote->supports_alarms && !AlarmsJson(remote, &bytes, settings->alarms))
        return false;
    if (remote->supports_weather && !WeatherJson(remote, &bytes, weather))
        return false;
    if (remote->supports_background &&
            !AppendJson(remote, &bytes, ",\"face_background\":%" PRIu32, Settings_Color(settings, COLOR_BACKGROUND)))
        return false;
    if (!AppendJson(remote, &bytes, "},\"applied\":%s,\"saved\":%s}", id, remote->saved ? "true" : "false"))
        return false;
    int status;
    size_t size;
    NetworkHttpsPayload_t payload = { .content_type = "application/json", .data = remote->payload, .data_size = bytes };
    NetworkHttpsResult_t reply = NetworkHttps_SendAuth(remote->url, true, auth, &payload, remote->response,
        sizeof(remote->response), &size, &status);
    /* После сброса серверной очереди устройство заново читает ожидающую команду. */
    return reply == NETWORK_HTTPS_OK || (remote->job && status == 409);
}

static bool Matches(const RemoteSettings_t *remote, const Settings_t *settings, const WeatherStatus_t *weather)
{
    if (remote->weather_change)
        return weather->configured && weather->latitude_cdeg == remote->place.latitude &&
            weather->longitude_cdeg == remote->place.longitude && !strcmp(weather->place, remote->place.name) &&
            !strcmp(weather->country, remote->place.country);
    if (remote->alarm_slot < ALARM_COUNT)
        return !memcmp(&settings->alarms[remote->alarm_slot], &remote->alarm, sizeof(remote->alarm));
    if (remote->setting == SET_COUNT)
        return !strcmp(settings->pet_name, remote->name);
    return Setting_Value(settings, remote->setting) == remote->value;
}

static void Apply(RemoteSettings_t *remote, Settings_t *settings, const WeatherStatus_t *weather)
{
    if (!remote->serial) {
        if (remote->weather_change)
            Weather_SetNamedLocation(remote->place.latitude, remote->place.longitude, remote->place.name,
                remote->place.country, &remote->serial);
        else if (remote->alarm_slot < ALARM_COUNT)
            SettingsBrowser_RequestAlarm(remote->alarm_slot, remote->alarm, &remote->serial);
        else if (remote->setting == SET_COUNT)
            SettingsBrowser_RequestPetName(remote->name, &remote->serial);
        else
            SettingsBrowser_Request(remote->setting, remote->value, &remote->serial);
        return;
    }
    if (remote->weather_change) {
        if (!weather->location_serial || (int32_t)(weather->location_serial - remote->serial) < 0)
            return;
        remote->saved = weather->location_serial == remote->serial && weather->location_saved;
    }
    else {
        if (!SettingsBrowser_Result(remote->serial, &remote->saved))
            return;
        SettingsBrowser_Snapshot(settings);
    }
    remote->serial = 0;
    remote->complete = true;
}

static bool LoadEnabled(void)
{
    uint8_t enabled = 1; // Прежняя конфигурация сохраняет доступ по умолчанию.
    nvs_handle_t handle;
    if (nvs_open("petboxremote", NVS_READONLY, &handle) == ESP_OK) {
        nvs_get_u8(handle, "enabled", &enabled);
        nvs_close(handle);
    }
    return enabled != 0;
}

static bool StoreEnabled(bool enabled)
{
    nvs_handle_t handle;
    if (nvs_open("petboxremote", NVS_READWRITE, &handle) != ESP_OK)
        return false;
    bool saved = nvs_set_u8(handle, "enabled", enabled) == ESP_OK && nvs_commit(handle) == ESP_OK;
    nvs_close(handle);
    return saved;
}

static void RemoteTask(void *context)
{
    RemoteSettings_t *remote = context;
    NetworkHttpsAuth_t auth = { .username = remote->device, .password = remote->token, .ca_pem = remote->ca };
    // Задача начинает работу после публикации конфигурации для экрана.
    ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
    for (;;) {
        bool enabled = RemoteSettings_Enabled();
        if (enabled != remote->enabled_stored && StoreEnabled(enabled))
            remote->enabled_stored = enabled;
        if (!RemoteSettings_Enabled()) {
            ulTaskNotifyTake(pdTRUE, remote->enabled_stored ? pdMS_TO_TICKS(POLL_MS) : portMAX_DELAY);
            continue;
        }
        Settings_t settings;
        NetworkStatus_t network;
        Network_Status(&network);
        bool online = network.phase == NETWORK_ONLINE && !network.setup_active;
        if (RemoteSettings_PairStatus(NULL) == REMOTE_PAIR_WAIT) {
            if (online)
                RegisterPair(remote, &auth);
            else {
                taskENTER_CRITICAL(&pair_guard);
                if (pair_status == REMOTE_PAIR_WAIT)
                    pair_status = REMOTE_PAIR_FAILED;
                taskEXIT_CRITICAL(&pair_guard);
            }
        }
        if (online && RemoteSettings_Enabled() && SettingsBrowser_Snapshot(&settings)) {
            if (!remote->job || OtaUpdate_Busy())
                RemoteFirmware_Poll(&remote->firmware, remote->url, &auth);
            if (OtaUpdate_Busy()) {
                ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(1000));
                continue;
            }
            int64_t now = esp_timer_get_time() / 1000;
            WeatherStatus_t weather = {0};
            if (remote->supports_weather)
                Weather_Status(&weather);
            if (remote->job && !remote->complete && RemoteSettings_Enabled())
                Apply(remote, &settings, &weather);
            uint32_t background = Settings_Color(&settings, COLOR_BACKGROUND);
            bool theme_changed = remote->supports_background && background != remote->reported_background;
            if (RemoteSettings_Enabled() &&
                    (remote->complete || (!remote->job && (now >= remote->report_at || theme_changed)))) {
                if (remote->saved)
                    remote->saved = Matches(remote, &settings, &weather);
                bool sent = Report(remote, &auth, &settings, &weather);
                if (sent) {
                    remote->reported_background = background;
                    remote->job = 0;
                    remote->complete = false;
                    remote->saved = false;
                }
                remote->report_at = now + (sent ? SNAPSHOT_MS : POLL_MS);
            }
            if (!remote->job && RemoteSettings_Enabled()) {
                int status;
                size_t size;
                if (NetworkHttps_GetAuth(remote->url, &auth, remote->response, sizeof(remote->response),
                        &size, &status) == NETWORK_HTTPS_OK)
                    DecodeJob(remote, size);
            }
        }
        ulTaskNotifyTake(pdTRUE,
            pdMS_TO_TICKS(online && remote->job && !remote->complete ? SAVE_POLL_MS : POLL_MS));
    }
}

bool RemoteSettings_Configure(const char *json, const char *ca_pem)
{
    if (!json || RemoteSettings_Available())
        return false;
    RemoteSettings_t *remote = heap_caps_calloc(1, sizeof(*remote), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!remote)
        return false;
    remote->report_at = INT64_MAX; /* Первый ответ сервера сообщает состав снимка. */
    remote->enabled_stored = LoadEnabled();
    if (ca_pem) {
        size_t length = strlen(ca_pem) + 1;
        remote->ca = heap_caps_malloc(length, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (remote->ca)
            memcpy(remote->ca, ca_pem, length);
    }
    TaskHandle_t task;
    if ((!ca_pem || remote->ca) && LoadConfig(remote, json) &&
            xTaskCreateWithCaps(RemoteTask, "remote_settings", 6144, remote, 3, &task,
                MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) == pdPASS) {
        taskENTER_CRITICAL(&pair_guard);
        remote_url = remote->url;
        remote_task = task;
        remote_enabled = remote->enabled_stored;
        pair_status = remote_enabled ? REMOTE_PAIR_IDLE : REMOTE_PAIR_DISABLED;
        taskEXIT_CRITICAL(&pair_guard);
        xTaskNotifyGive(task);
        return true;
    }
    heap_caps_free(remote->ca);
    heap_caps_free(remote);
    return false;
}
