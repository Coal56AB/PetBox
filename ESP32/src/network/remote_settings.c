#include "remote_settings.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>
#include "app/messages.h"
#include "app/settings_browser.h"
#include "cJSON.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/task.h"
#include "network.h"
#include "network_https.h"

enum { URL_BYTES = 272, TOKEN_BYTES = 97, RESPONSE_BYTES = 384, POLL_MS = 4000, SAVE_POLL_MS = 250, SNAPSHOT_MS = 30000 };

typedef struct {
    const char *key; // Имя настройки в HTTPS
    Setting_t id; // Параметр общей очереди настроек
} RemoteField_t;

static const RemoteField_t fields[] = { // Порядок значений снимка
    {"brightness", SET_LIGHT}, {"volume", SET_VOLUME}, {"sensitivity", SET_SENSE},
    {"sleep", SET_SLEEP}, {"sounds", SET_SOUNDS}, {"dnd", SET_DND}, {"temperament", SET_TEMPERAMENT}
};

typedef struct {
    char device[MESSAGE_ID_BYTES]; // ID устройства для Basic auth
    char token[TOKEN_BYTES]; // Пароль устройства, завершающий нуль включен
    char url[URL_BYTES]; // Адрес HTTPS API настроек
    char *ca; // Локальный доверенный сертификат PEM либо NULL
    char response[RESPONSE_BYTES]; // Байты временного JSON-ответа
    uint64_t job; // ID текущей удаленной команды либо 0
    uint32_t serial; // Номер команды в локальной очереди либо 0
    Setting_t setting; // Текущий параметр команды
    unsigned value; // Значение в единицах параметра
    bool complete, saved; // Состояние локального изменения и записи NVS
    int64_t report_at; // Срок следующего снимка, мс с запуска
} RemoteSettings_t;

static bool configured; // Карта передает конфигурацию один раз при запуске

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

/* Сетевая команда использует тот же диапазон и сохранение, что локальная. */
static bool DecodeJob(RemoteSettings_t *remote, size_t size)
{
    cJSON *root = cJSON_ParseWithLengthOpts(remote->response, size + 1, NULL, true);
    const cJSON *pending = cJSON_GetObjectItemCaseSensitive(root, "pending");
    const cJSON *id = cJSON_GetObjectItemCaseSensitive(pending, "id");
    const cJSON *name = cJSON_GetObjectItemCaseSensitive(pending, "setting");
    const cJSON *value = cJSON_GetObjectItemCaseSensitive(pending, "value");
    bool valid = cJSON_IsNumber(id) && id->valuedouble >= 1 && id->valuedouble <= 9007199254740991.0 &&
        (double)(uint64_t)id->valuedouble == id->valuedouble && cJSON_IsString(name) && cJSON_IsNumber(value);
    if (valid) {
        remote->job = (uint64_t)id->valuedouble;
        remote->complete = true;
        remote->saved = false;
        for (size_t index = 0; index < sizeof(fields) / sizeof(*fields); ++index) {
            Setting_t setting = fields[index].id;
            if (!strcmp(fields[index].key, name->valuestring) && value->valuedouble >= Setting_Min(setting) &&
                    value->valuedouble <= Setting_Max(setting) && (double)(unsigned)value->valuedouble == value->valuedouble) {
                remote->setting = setting;
                remote->value = (unsigned)value->valuedouble;
                remote->complete = false;
                break;
            }
        }
    }
    cJSON_Delete(root);
    return valid;
}

static bool Report(RemoteSettings_t *remote, const NetworkHttpsAuth_t *auth, const Settings_t *settings)
{
    char id[24] = "null"; // ID подтверждения по позиции цифры либо null
    if (remote->job)
        snprintf(id, sizeof(id), "%" PRIu64, remote->job);
    char json[256]; // Снимок полей по позиции байта JSON
    int bytes = snprintf(json, sizeof(json), "{\"values\":{\"brightness\":%u,\"volume\":%u,\"sensitivity\":%u,"
        "\"sleep\":%u,\"sounds\":%u,\"dnd\":%u,\"temperament\":%u},\"applied\":%s,\"saved\":%s}",
        Setting_Value(settings, SET_LIGHT), Setting_Value(settings, SET_VOLUME), Setting_Value(settings, SET_SENSE),
        Setting_Value(settings, SET_SLEEP), Setting_Value(settings, SET_SOUNDS), Setting_Value(settings, SET_DND),
        Setting_Value(settings, SET_TEMPERAMENT), id, remote->saved ? "true" : "false");
    if (bytes < 0 || (size_t)bytes >= sizeof(json))
        return false;
    int status;
    size_t size;
    NetworkHttpsPayload_t payload = { .content_type = "application/json", .data = json, .data_size = (size_t)bytes };
    NetworkHttpsResult_t reply = NetworkHttps_SendAuth(remote->url, true, auth, &payload, remote->response,
        sizeof(remote->response), &size, &status);
    /* После сброса серверной очереди устройство заново читает ожидающую команду. */
    return reply == NETWORK_HTTPS_OK || (remote->job && status == 409);
}

static void RemoteTask(void *context)
{
    RemoteSettings_t *remote = context;
    NetworkHttpsAuth_t auth = {remote->device, remote->token, remote->ca};
    for (;;) {
        Settings_t settings;
        NetworkStatus_t network;
        Network_Status(&network);
        bool online = network.phase == NETWORK_ONLINE && !network.setup_active;
        if (online && SettingsBrowser_Snapshot(&settings)) {
            int64_t now = esp_timer_get_time() / 1000;
            if (remote->job && !remote->complete) {
                if (!remote->serial)
                    SettingsBrowser_Request(remote->setting, remote->value, &remote->serial);
                else if (SettingsBrowser_Result(remote->serial, &remote->saved)) {
                    SettingsBrowser_Snapshot(&settings);
                    remote->serial = 0;
                    remote->complete = true;
                }
            }
            if (remote->complete || (!remote->job && now >= remote->report_at)) {
                if (remote->saved && Setting_Value(&settings, remote->setting) != remote->value)
                    remote->saved = false;
                bool sent = Report(remote, &auth, &settings);
                if (sent) {
                    remote->job = 0;
                    remote->complete = false;
                    remote->saved = false;
                }
                remote->report_at = now + (sent ? SNAPSHOT_MS : POLL_MS);
            }
            if (!remote->job) {
                int status;
                size_t size;
                if (NetworkHttps_GetAuth(remote->url, &auth, remote->response, sizeof(remote->response),
                        &size, &status) == NETWORK_HTTPS_OK)
                    DecodeJob(remote, size);
            }
        }
        vTaskDelay(pdMS_TO_TICKS(online && remote->job && !remote->complete ? SAVE_POLL_MS : POLL_MS));
    }
}

bool RemoteSettings_Configure(const char *json, const char *ca_pem)
{
    if (!json || configured)
        return false;
    RemoteSettings_t *remote = heap_caps_calloc(1, sizeof(*remote), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!remote)
        return false;
    if (ca_pem) {
        size_t length = strlen(ca_pem) + 1;
        remote->ca = heap_caps_malloc(length, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (remote->ca)
            memcpy(remote->ca, ca_pem, length);
    }
    if ((!ca_pem || remote->ca) && LoadConfig(remote, json) &&
            xTaskCreateWithCaps(RemoteTask, "remote_settings", 6144, remote, 3, NULL,
                MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) == pdPASS) {
        configured = true;
        return true;
    }
    heap_caps_free(remote->ca);
    heap_caps_free(remote);
    return false;
}
