#include "remote_settings.h"

#include <inttypes.h>
#include <stdatomic.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include "app/messages.h"
#include "app/settings_browser.h"
#include "audio/audio.h"
#include "display/emoji_asset.h"
#include "cJSON.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "mbedtls/sha256.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/task.h"
#include "network.h"
#include "network_https.h"
#include "nvs.h"
#include "remote_firmware.h"
#include "speech_gateway.h"
#include "weather_service.h"

enum { URL_BYTES = 272, TOKEN_BYTES = 97, RESPONSE_BYTES = 768, POLL_MS = 4000, SAVE_POLL_MS = 100,
    REPORT_RETRY_MS = 500, SNAPSHOT_MS = 30000, SETTINGS_HTTP_MS = 3500 };
enum { PAIR_LIFETIME_MS = 300000, PAIR_RETRY_MS = 20000 };
enum { SNAPSHOT_JSON_BYTES = 4096 };
enum { EMOJI_DOWNLOAD_BYTES = 32768, EMOJI_RETRY_MS = 15000, EMOJI_OLD_SERVER_MS = 300000 };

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
static const char *const palette_keys[PET_COLOR_COUNT] = { // Ключ по роли палитры
    [COLOR_EYES] = "eyes", [COLOR_EXPRESSION] = "expression", [COLOR_CHEEKS] = "cheeks",
    [COLOR_BACKGROUND] = "background", [COLOR_BROWS] = "brows"
};

typedef enum { REMOTE_SPECIAL_NONE, REMOTE_SPECIAL_PALETTE, REMOTE_SPECIAL_CLOCK, REMOTE_SPECIAL_CLOCK_TIME } RemoteSpecial_t;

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
    uint32_t alarm_date; // Дата ГГГГММДД либо 0
    bool alarm_used; // Созданное расписание, false при удалении
    RemoteSpecial_t special; // Дополнительная команда настройки
    uint32_t palette[PET_COLOR_COUNT]; // RGB888 по роли палитры
    int clock_quarters; // Смещение UTC в четвертях часа
    bool clock_auto, clock_by_city; // Синхронизация по сети и смещение по городу
    struct tm clock_time; // Запрошенная местная дата и время
    RemotePlace_t place; // Место прогноза в текущей команде
    bool weather_change; // Команда передается владельцу прогноза
    bool supports_pet_name; // Сервер принимает имя в снимке
    bool supports_pet_gender; // Сервер принимает пол питомца для веб-диалога
    bool supports_alarms; // Сервер принимает расписания в снимке
    bool supports_weather; // Сервер принимает место прогноза в снимке
    bool supports_background; // Сервер принимает цвет фона из палитры
    bool supports_alarm_slots, supports_clock, supports_palette; // Поддержка новых полей снимка
    uint32_t reported_background; // Последний отправленный фон RGB888
    uint32_t reported_palette[PET_COLOR_COUNT]; // Последняя отправленная палитра по роли
    bool reported_male; // Последний отправленный пол питомца
    bool complete, saved; // Состояние локального изменения и записи NVS
    bool enabled_stored; // Последнее записанное положение переключателя
    int64_t pair_check_at; // Срок следующей проверки кода, мс с запуска
    int64_t report_at; // Срок следующего снимка, мс с запуска
    RemoteFirmware_t firmware; // Отчеты и опрос удаленного задания прошивки
    uint8_t *emoji_download; // Неизменяемый ресурс после завершения скачивания
    size_t emoji_offset; // Принятые байты проверяемого ресурса
    int64_t emoji_retry_at; // Срок следующей попытки скачивания, мс с запуска
} RemoteSettings_t;

static portMUX_TYPE pair_guard = portMUX_INITIALIZER_UNLOCKED;
static TaskHandle_t remote_task; // Задача получает уведомление от экрана
static atomic_bool queue_hint; // MQTT сообщил о возможном изменении очереди
static bool remote_enabled; // Запрошенное положение переключателя
static RemotePairStatus_t pair_status; // Состояние запроса в снимке экрана
static unsigned pair_generation; // Номер запроса допускает отбрасывание позднего результата
static int64_t pair_requested_at; // Метка запроса кода, мс с запуска
static int64_t pair_until; // Время истечения кода, мс с запуска
static char pair_code[REMOTE_PAIR_CODE_BYTES]; // Код по позиции символа
static char pair_link[REMOTE_PAIR_LINK_BYTES]; // Ссылка подтвержденного кода по позиции байта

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

/* Отключение доступа отменяет текущий сетевой запрос настроек. */
static bool SettingsDisabled(void *context)
{
    (void)context;
    return !RemoteSettings_Enabled();
}

void RemoteSettings_Notify(void)
{
    taskENTER_CRITICAL(&pair_guard);
    TaskHandle_t task = remote_enabled ? remote_task : NULL;
    taskEXIT_CRITICAL(&pair_guard);
    if (task) {
        atomic_store(&queue_hint, true);
        xTaskNotifyGive(task);
    }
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
    RemoteSettings_PairStatus(NULL);
    taskENTER_CRITICAL(&pair_guard);
    bool ready = pair_status == REMOTE_PAIR_READY && strlcpy(url, pair_link, capacity) < capacity;
    taskEXIT_CRITICAL(&pair_guard);
    if (!ready) {
        url[0] = '\0';
        return false;
    }
    return true;
}

/* Сервер сообщает публичный адрес, прежний сервер использует адрес из конфигурации. */
static bool PairLink(const RemoteSettings_t *remote, const char *code, char *link)
{
    cJSON *root = cJSON_ParseWithOpts(remote->response, NULL, true);
    const cJSON *origin = cJSON_GetObjectItemCaseSensitive(root, "origin");
    const char *base = remote->url;
    size_t length = strlen(base) - (sizeof("/api/device/settings") - 1);
    if (origin) {
        if (!cJSON_IsString(origin) || strncmp(origin->valuestring, "https://", 8) ||
                !origin->valuestring[8] || strpbrk(origin->valuestring + 8, "/?#@\r\n \t")) {
            cJSON_Delete(root);
            return false;
        }
        base = origin->valuestring;
        length = strlen(base);
    }
    int bytes = snprintf(link, REMOTE_PAIR_LINK_BYTES, "%.*s/settings#pair=%s", (int)length, base, code);
    cJSON_Delete(root);
    return bytes > 0 && bytes < REMOTE_PAIR_LINK_BYTES;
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
    char link[REMOTE_PAIR_LINK_BYTES]; // Ссылка для текущего кода по позиции байта
    bool ready = reply == NETWORK_HTTPS_OK && PairLink(remote, code, link);
    bool retry = reply == NETWORK_HTTPS_CLOCK_UNAVAILABLE || reply == NETWORK_HTTPS_TRANSPORT_ERROR ||
        reply == NETWORK_HTTPS_TIMEOUT || (reply == NETWORK_HTTPS_HTTP_ERROR && status >= 500);
    int64_t finished_at = esp_timer_get_time() / 1000;
    taskENTER_CRITICAL(&pair_guard);
    if (generation != pair_generation) {
        taskEXIT_CRITICAL(&pair_guard);
        return;
    }
    if (ready) {
        memcpy(pair_code, code, sizeof(pair_code));
        strlcpy(pair_link, link, sizeof(pair_link));
        pair_until = now + PAIR_LIFETIME_MS;
        pair_status = REMOTE_PAIR_READY;
        remote->pair_check_at = 0;
    }
    else if (!retry || finished_at - pair_requested_at >= PAIR_RETRY_MS)
        pair_status = REMOTE_PAIR_FAILED;
    taskEXIT_CRITICAL(&pair_guard);
}

/* Пароль устройства и отпечаток кода ограничивают проверку собственной привязкой. */
static void CheckPair(RemoteSettings_t *remote, const NetworkHttpsAuth_t *auth)
{
    char code[REMOTE_PAIR_CODE_BYTES]; // Код текущей регистрации
    taskENTER_CRITICAL(&pair_guard);
    bool checking = pair_status == REMOTE_PAIR_READY;
    unsigned generation = pair_generation;
    memcpy(code, pair_code, sizeof(code));
    taskEXIT_CRITICAL(&pair_guard);
    if (!checking)
        return;

    int64_t now = esp_timer_get_time() / 1000;
    if (now < remote->pair_check_at)
        return;
    remote->pair_check_at = now + POLL_MS;
    unsigned char hash[32]; // Двоичный SHA256 кода
    if (mbedtls_sha256((const unsigned char *)code, strlen(code), hash, 0))
        return;
    char digest[65]; // Шестнадцатеричные символы SHA256
    for (unsigned index = 0; index < sizeof(hash); ++index)
        snprintf(digest + index * 2, 3, "%02x", hash[index]);
    char url[URL_BYTES + sizeof(digest) + 10]; // Адрес запроса с отпечатком
    size_t base = strlen(remote->url) - sizeof("/api/device/settings") + 1;
    snprintf(url, sizeof(url), "%.*s/api/device/pair?digest=%s", (int)base, remote->url, digest);
    size_t received;
    int status = 0;
    NetworkHttpsResult_t reply = NetworkHttps_GetAuthCancelable(url, auth, remote->response, sizeof(remote->response),
        &received, &status, SETTINGS_HTTP_MS, SettingsDisabled, NULL);
    if (reply != NETWORK_HTTPS_OK) {
        if (reply != NETWORK_HTTPS_CANCELED)
            ESP_LOGW("remote", "Pair check failed result=%d http=%d", reply, status);
        return;
    }
    cJSON *root = cJSON_ParseWithOpts(remote->response, NULL, true);
    bool bound = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(root, "bound"));
    cJSON_Delete(root);
    if (!bound)
        return;

    taskENTER_CRITICAL(&pair_guard);
    bool accepted = generation == pair_generation && pair_status == REMOTE_PAIR_READY && !strcmp(pair_code, code);
    if (accepted) {
        pair_status = REMOTE_PAIR_BOUND;
        memset(pair_code, 0, sizeof(pair_code));
    }
    taskEXIT_CRITICAL(&pair_guard);
    if (accepted)
        ESP_LOGI("remote", "Pair confirmed");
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

static bool IntegerField(const cJSON *object, const char *key, int minimum, int maximum, int *value)
{
    const cJSON *field = cJSON_GetObjectItemCaseSensitive(object, key);
    if (!cJSON_IsNumber(field) || field->valuedouble < minimum || field->valuedouble > maximum ||
            (double)(int)field->valuedouble != field->valuedouble)
        return false;
    *value = (int)field->valuedouble;
    return true;
}

/* Расписание обновляется целиком по номеру будильника. */
static bool DecodeAlarm(RemoteSettings_t *remote, const char *key, const cJSON *value)
{
    if (!remote->supports_alarms)
        return false;
    unsigned count = remote->supports_alarm_slots ? ALARM_COUNT : SETTINGS_LEGACY_ALARM_COUNT;
    unsigned slot;
    for (slot = 0; slot < count; ++slot) {
        char expected[16]; // Имя слота по номеру
        snprintf(expected, sizeof(expected), "alarm_%u", slot + 1);
        if (!strcmp(key, expected))
            break;
    }
    if (slot == count)
        return false;
    remote->alarm_date = 0;
    remote->alarm_used = !cJSON_IsNull(value);
    if (!remote->alarm_used && remote->supports_alarm_slots) {
        remote->alarm_slot = slot;
        remote->alarm = (AlarmConfig_t){0};
        return true;
    }
    AlarmConfig_t config;
    if (!cJSON_IsObject(value) ||
            !AlarmField(value, "hour", &config.hour) || !AlarmField(value, "minute", &config.minute) ||
            !AlarmField(value, "days", &config.days) || !AlarmField(value, "volume", &config.volume) ||
            !AlarmField(value, "enabled", &config.enabled) || !Alarm_Valid(config))
        return false;
    if (remote->supports_alarm_slots) {
        int date;
        if (!IntegerField(value, "date", 0, 20991231, &date) ||
                (date && (!config.enabled || config.days || !Alarm_DateValid(date))))
            return false;
        remote->alarm_date = date;
    }
    remote->alarm_slot = slot;
    remote->alarm = config;
    return true;
}

/* Настройки палитры и часов передаются целиком одним заданием. */
static bool DecodeSpecial(RemoteSettings_t *remote, const char *key, const cJSON *value)
{
    if (!cJSON_IsObject(value))
        return false;
    if (remote->supports_palette && !strcmp(key, "face_palette")) {
        for (unsigned role = 0; role < PET_COLOR_COUNT; ++role) {
            int color;
            if (!IntegerField(value, palette_keys[role], 0, 0xffffff, &color))
                return false;
            remote->palette[role] = color;
        }
        remote->special = REMOTE_SPECIAL_PALETTE;
        return true;
    }
    if (remote->supports_clock && !strcmp(key, "clock")) {
        int automatic, by_city;
        if (!IntegerField(value, "quarters", -CLOCK_ZONE_ZERO, CLOCK_ZONE_MAX - CLOCK_ZONE_ZERO, &remote->clock_quarters) ||
                !IntegerField(value, "auto", 0, 1, &automatic) || !IntegerField(value, "by_city", 0, 1, &by_city))
            return false;
        remote->clock_auto = automatic;
        remote->clock_by_city = by_city;
        remote->special = REMOTE_SPECIAL_CLOCK;
        return true;
    }
    if (remote->supports_clock && !strcmp(key, "clock_time")) {
        int year, month;
        struct tm date = { .tm_isdst = -1 };
        if (!IntegerField(value, "year", 2000, 2099, &year) || !IntegerField(value, "month", 1, 12, &month) ||
                !IntegerField(value, "day", 1, 31, &date.tm_mday) || !IntegerField(value, "hour", 0, 23, &date.tm_hour) ||
                !IntegerField(value, "minute", 0, 59, &date.tm_min))
            return false;
        date.tm_year = year - 1900;
        date.tm_mon = month - 1;
        if (!Alarm_Date(&date, false))
            return false;
        remote->clock_time = date;
        remote->special = REMOTE_SPECIAL_CLOCK_TIME;
        return true;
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
        bool supports_gender = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(root, "supports_pet_gender"));
        bool supports_alarms = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(root, "supports_alarms"));
        bool supports_weather = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(root, "supports_weather_place"));
        bool supports_background = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(root, "supports_face_background"));
        bool supports_alarm_slots = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(root, "supports_alarm_slots"));
        bool supports_clock = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(root, "supports_clock"));
        bool supports_palette = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(root, "supports_face_palette"));
        if (remote->report_at == INT64_MAX || supports_name != remote->supports_pet_name ||
                supports_alarms != remote->supports_alarms || supports_weather != remote->supports_weather ||
                supports_background != remote->supports_background || supports_alarm_slots != remote->supports_alarm_slots ||
                supports_clock != remote->supports_clock || supports_palette != remote->supports_palette ||
                supports_gender != remote->supports_pet_gender) {
            remote->supports_pet_name = supports_name;
            remote->supports_pet_gender = supports_gender;
            remote->supports_alarms = supports_alarms;
            remote->supports_weather = supports_weather;
            remote->supports_background = supports_background;
            remote->supports_alarm_slots = supports_alarm_slots;
            remote->supports_clock = supports_clock;
            remote->supports_palette = supports_palette;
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
        remote->special = REMOTE_SPECIAL_NONE;
        if (remote->supports_pet_name && !strcmp(name->valuestring, "pet_name") &&
                cJSON_IsString(value) && Settings_PetNameEditValid(value->valuestring)) {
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
        else if (DecodeSpecial(remote, name->valuestring, value))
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

static bool AlarmsJson(RemoteSettings_t *remote, size_t *offset, const Settings_t *settings)
{
    unsigned count = remote->supports_alarm_slots ? ALARM_COUNT : SETTINGS_LEGACY_ALARM_COUNT;
    for (unsigned slot = 0; slot < count; ++slot) {
        const AlarmConfig_t *alarm = &settings->alarms[slot];
        if (remote->supports_alarm_slots && !(settings->alarm_slots & (1u << slot))) {
            if (!AppendJson(remote, offset, ",\"alarm_%u\":null", slot + 1))
                return false;
            continue;
        }
        if (!AppendJson(remote, offset,
            ",\"alarm_%u\":{\"hour\":%u,\"minute\":%u,\"days\":%u,\"volume\":%u,\"enabled\":%u",
            slot + 1, alarm->hour, alarm->minute, alarm->days, alarm->volume, alarm->enabled))
            return false;
        if (remote->supports_alarm_slots && !AppendJson(remote, offset, ",\"date\":%" PRIu32, settings->alarm_dates[slot]))
            return false;
        if (!AppendJson(remote, offset, "}"))
            return false;
    }
    return true;
}

static bool ClockJson(RemoteSettings_t *remote, size_t *offset, const Settings_t *settings, const Sensors_t *sensors)
{
    if (!AppendJson(remote, offset, ",\"clock\":{\"auto\":%u,\"by_city\":%u,\"quarters\":%d}",
            Setting_ClockAuto(settings), Setting_ClockZoneByCity(settings), Setting_ClockZone(settings)))
        return false;
    const struct tm *date = &sensors->date;
    if (!sensors->clock_valid || !Alarm_Date(date, false))
        return AppendJson(remote, offset, ",\"clock_time\":null");
    return AppendJson(remote, offset,
        ",\"clock_time\":{\"year\":%d,\"month\":%d,\"day\":%d,\"hour\":%d,\"minute\":%d}",
        date->tm_year + 1900, date->tm_mon + 1, date->tm_mday, date->tm_hour, date->tm_min);
}

static bool PaletteJson(RemoteSettings_t *remote, size_t *offset, const Settings_t *settings)
{
#ifdef PETBOX_FACE_GIFT
    const char *shape = "gift";
#else
    const char *shape = "standard";
#endif
    if (!AppendJson(remote, offset, ",\"pet_shape\":\"%s\",\"face_palette\":{", shape))
        return false;
    for (unsigned role = 0; role < PET_COLOR_COUNT; ++role)
        if (!AppendJson(remote, offset, "%s\"%s\":%" PRIu32, role ? "," : "", palette_keys[role], Settings_Color(settings, role)))
            return false;
    return AppendJson(remote, offset, "}");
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
    const WeatherStatus_t *weather, const Sensors_t *sensors)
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
    if (remote->supports_pet_gender &&
            !AppendJson(remote, &bytes, ",\"pet_gender\":\"%s\"", settings->pet_male ? "male" : "female"))
        return false;
    if (remote->supports_alarms && !AlarmsJson(remote, &bytes, settings))
        return false;
    if (remote->supports_weather && !WeatherJson(remote, &bytes, weather))
        return false;
    if (remote->supports_background &&
            !AppendJson(remote, &bytes, ",\"face_background\":%" PRIu32, Settings_Color(settings, COLOR_BACKGROUND)))
        return false;
    if (remote->supports_clock && !ClockJson(remote, &bytes, settings, sensors))
        return false;
    if (remote->supports_palette && !PaletteJson(remote, &bytes, settings))
        return false;
    if (!AppendJson(remote, &bytes, "},\"applied\":%s,\"saved\":%s}", id, remote->saved ? "true" : "false"))
        return false;
    int status;
    size_t size;
    NetworkHttpsPayload_t payload = { .content_type = "application/json", .data = remote->payload, .data_size = bytes,
        .connect_timeout_ms = 1800, .response_wait_ms = 2000, .retry_connect = true };
    NetworkHttpsResult_t reply = NetworkHttps_SendAuth(remote->url, true, auth, &payload, remote->response,
        sizeof(remote->response), &size, &status);
    /* После сброса серверной очереди устройство заново читает ожидающую команду. */
    return reply == NETWORK_HTTPS_OK || (remote->job && status == 409);
}

static bool Matches(const RemoteSettings_t *remote, const Settings_t *settings, const WeatherStatus_t *weather, const Sensors_t *sensors)
{
    if (remote->weather_change)
        return weather->configured && weather->latitude_cdeg == remote->place.latitude &&
            weather->longitude_cdeg == remote->place.longitude && !strcmp(weather->place, remote->place.name) &&
            !strcmp(weather->country, remote->place.country);
    if (remote->alarm_slot < ALARM_COUNT) {
        if (remote->supports_alarm_slots) {
            if (((settings->alarm_slots >> remote->alarm_slot) & 1u) != remote->alarm_used)
                return false;
            if (!remote->alarm_used)
                return true;
            if (settings->alarm_dates[remote->alarm_slot] != remote->alarm_date)
                return false;
        }
        return !memcmp(&settings->alarms[remote->alarm_slot], &remote->alarm, sizeof(remote->alarm));
    }
    if (remote->special == REMOTE_SPECIAL_PALETTE) {
        uint32_t colors[PET_COLOR_COUNT]; // RGB888 по роли палитры
        Settings_GetPalette(settings, colors);
        return !memcmp(colors, remote->palette, sizeof(colors));
    }
    if (remote->special == REMOTE_SPECIAL_CLOCK)
        return Setting_ClockZone(settings) == remote->clock_quarters && Setting_ClockAuto(settings) == remote->clock_auto &&
            Setting_ClockZoneByCity(settings) == remote->clock_by_city;
    if (remote->special == REMOTE_SPECIAL_CLOCK_TIME)
        return sensors->clock_valid && SettingsBrowser_ClockMatches(&sensors->date, &remote->clock_time);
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
        else if (remote->alarm_slot < ALARM_COUNT) {
            if (remote->supports_alarm_slots)
                SettingsBrowser_RequestAlarmSlot(remote->alarm_slot, remote->alarm_used, remote->alarm, remote->alarm_date, &remote->serial);
            else
                SettingsBrowser_RequestAlarm(remote->alarm_slot, remote->alarm, &remote->serial);
        }
        else if (remote->special == REMOTE_SPECIAL_PALETTE)
            SettingsBrowser_RequestPalette(remote->palette, &remote->serial);
        else if (remote->special == REMOTE_SPECIAL_CLOCK)
            SettingsBrowser_RequestClock(remote->clock_quarters, remote->clock_auto, remote->clock_by_city, &remote->serial);
        else if (remote->special == REMOTE_SPECIAL_CLOCK_TIME)
            SettingsBrowser_RequestClockTime(remote->clock_time, &remote->serial);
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

static void ResetEmojiDownload(RemoteSettings_t *remote)
{
    heap_caps_free(remote->emoji_download);
    remote->emoji_download = NULL;
    remote->emoji_offset = 0;
}

/* Настройки, прошивка и звуковой тракт прерывают фоновую передачу ресурса. */
static bool SettingsPriority(void *context)
{
    return SettingsDisabled(context) || atomic_load(&queue_hint);
}

static bool EmojiDownloadCanceled(void *context)
{
    RemoteSettings_t *remote = context;
    AudioStatus_t audio = {0};
    Audio_Status(&audio);
    return !RemoteSettings_Enabled() || remote->job || atomic_load(&queue_hint) || SettingsBrowser_Busy() ||
        OtaUpdate_Busy() || !audio.card || !audio.startup_ready || audio.mode != AUDIO_QUIET ||
        audio.speech_reply || audio.speech_playing || audio.speech_action_pending || SpeechGateway_Busy();
}

/* Каждая HTTPS-порция уступает очереди команд, повторяется только неполная порция. */
static bool DownloadEmoji(RemoteSettings_t *remote, const NetworkHttpsAuth_t *auth, int64_t now)
{
    if (!EmojiAsset_NeedsDownload()) {
        ResetEmojiDownload(remote);
        return false;
    }
    if (now < remote->emoji_retry_at || EmojiDownloadCanceled(remote))
        return false;
    size_t size = EmojiAsset_Size();
    if (!remote->emoji_download) {
        remote->emoji_download = heap_caps_malloc(size + 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!remote->emoji_download) {
            remote->emoji_retry_at = now + EMOJI_RETRY_MS;
            return false;
        }
    }
    size_t bytes = size - remote->emoji_offset;
    if (bytes > EMOJI_DOWNLOAD_BYTES)
        bytes = EMOJI_DOWNLOAD_BYTES;
    char url[URL_BYTES + 48]; // Адрес порции ресурса по позиции байта
    size_t base = strlen(remote->url) - strlen("settings");
    int length = snprintf(url, sizeof(url), "%.*semoji?offset=%u&length=%u", (int)base, remote->url,
        (unsigned)remote->emoji_offset, (unsigned)bytes);
    if (length <= 0 || (size_t)length >= sizeof(url)) {
        ResetEmojiDownload(remote);
        return false;
    }
    size_t received = 0;
    int status = 0;
    NetworkHttpsResult_t reply = NetworkHttps_GetAuthCancelable(url, auth,
        (char *)remote->emoji_download + remote->emoji_offset, bytes + 1, &received, &status,
        3000, EmojiDownloadCanceled, remote);
    if (reply == NETWORK_HTTPS_CANCELED)
        return false;
    if (reply != NETWORK_HTTPS_OK || received != bytes) {
        if (status == 404 || status == 400 || status == 416) {
            ResetEmojiDownload(remote);
            remote->emoji_retry_at = now + EMOJI_OLD_SERVER_MS;
        } else
            remote->emoji_retry_at = now + EMOJI_RETRY_MS;
        return false;
    }
    remote->emoji_offset += received;
    if (remote->emoji_offset < size)
        return true;
    if (EmojiAsset_Submit(remote->emoji_download, size))
        remote->emoji_download = NULL;
    else
        remote->emoji_retry_at = now + EMOJI_OLD_SERVER_MS;
    ResetEmojiDownload(remote);
    return false;
}

static void RemoteTask(void *context)
{
    RemoteSettings_t *remote = context;
    NetworkHttpsSession_t session = {0}; // TLS-билет авторизованных запросов этого устройства
    NetworkHttpsAuth_t auth = { .username = remote->device, .password = remote->token,
        .ca_pem = remote->ca, .session = &session, .persistent = true };
    // Задача начинает работу после публикации конфигурации для экрана.
    ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
    for (;;) {
        bool enabled = RemoteSettings_Enabled();
        if (enabled != remote->enabled_stored && StoreEnabled(enabled))
            remote->enabled_stored = enabled;
        if (!RemoteSettings_Enabled()) {
            ResetEmojiDownload(remote);
            NetworkHttps_ClearSession(&session);
            ulTaskNotifyTake(pdTRUE, remote->enabled_stored ? pdMS_TO_TICKS(POLL_MS) : portMAX_DELAY);
            continue;
        }
        Settings_t settings;
        NetworkStatus_t network;
        Network_Status(&network);
        bool online = network.phase == NETWORK_ONLINE && !network.setup_active;
        bool emoji_more = false; // Следующая порция после проверки очереди
        if (!online)
            NetworkHttps_ClearSession(&session);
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
            bool notified = atomic_exchange(&queue_hint, false);
            if (OtaUpdate_Busy()) {
                ResetEmojiDownload(remote);
                RemoteFirmware_Poll(&remote->firmware, remote->url, &auth, NULL);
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
            uint32_t colors[PET_COLOR_COUNT]; // Текущая палитра по роли
            Settings_GetPalette(&settings, colors);
            bool theme_changed = (remote->supports_background && background != remote->reported_background) ||
                (remote->supports_palette && memcmp(colors, remote->reported_palette, sizeof(colors))) ||
                (remote->supports_pet_gender && settings.pet_male != remote->reported_male);
            if (RemoteSettings_Enabled() &&
                    (remote->complete || (!remote->job && !notified && (now >= remote->report_at || theme_changed)))) {
                Sensors_t sensors;
                Services_Read(&sensors);
                if (remote->saved)
                    remote->saved = Matches(remote, &settings, &weather, &sensors);
                bool sent = Report(remote, &auth, &settings, &weather, &sensors);
                if (sent) {
                    remote->reported_background = background;
                    memcpy(remote->reported_palette, colors, sizeof(colors));
                    remote->reported_male = settings.pet_male;
                    remote->job = 0;
                    remote->complete = false;
                    remote->saved = false;
                }
                remote->report_at = now + (sent ? SNAPSHOT_MS : POLL_MS);
            }
            if (!remote->job && RemoteSettings_Enabled()) {
                int status;
                size_t size;
                if (NetworkHttps_GetAuthCancelable(remote->url, &auth, remote->response, sizeof(remote->response),
                        &size, &status, SETTINGS_HTTP_MS, SettingsDisabled, NULL) == NETWORK_HTTPS_OK)
                    DecodeJob(remote, size);
            }
            if (RemoteSettings_PairStatus(NULL) == REMOTE_PAIR_READY && !remote->job)
                CheckPair(remote, &auth);
            // Сначала очередь настроек, затем фоновая проверка прошивки.
            if (!remote->job && !notified && !atomic_load(&queue_hint)) {
                RemoteFirmware_Poll(&remote->firmware, remote->url, &auth, SettingsPriority);
                emoji_more = DownloadEmoji(remote, &auth, now);
            }
        }
        ulTaskNotifyTake(pdTRUE,
            pdMS_TO_TICKS(online && remote->job ? (remote->complete ? REPORT_RETRY_MS : SAVE_POLL_MS) :
                emoji_more ? SAVE_POLL_MS : POLL_MS));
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
            xTaskCreateWithCaps(RemoteTask, "remote_settings", 8192, remote, 3, &task,
                MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) == pdPASS) {
        taskENTER_CRITICAL(&pair_guard);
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
