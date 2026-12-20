#include "remote_firmware.h"

#include <stdio.h>
#include <string.h>
#include "cJSON.h"
#include "esp_app_desc.h"
#include "esp_timer.h"

enum { IDLE_POLL_MS = 30000, WAIT_POLL_MS = 4000, ACTIVE_POLL_MS = 1000 };

static const char *const phases[] = { // Состояние по фазе удаленного задания
    [OTA_REMOTE_NONE] = "waiting", [OTA_REMOTE_DOWNLOADING] = "downloading",
    [OTA_REMOTE_RESTARTING] = "restarting", [OTA_REMOTE_INSTALLED] = "installed",
    [OTA_REMOTE_FAILED] = "failed", [OTA_REMOTE_ROLLBACK] = "rollback"
};
static const char *const failures[] = { // Причина отказа по коду обновления
    [OTA_FAILURE_NONE] = "", [OTA_FAILURE_OFFLINE] = "offline", [OTA_FAILURE_CLOCK] = "clock",
    [OTA_FAILURE_TIMEOUT] = "timeout", [OTA_FAILURE_DOWNLOAD] = "download", [OTA_FAILURE_VARIANT] = "variant",
    [OTA_FAILURE_IMAGE] = "image", [OTA_FAILURE_STORAGE] = "storage", [OTA_FAILURE_ROLLBACK] = "rollback"
};

/* Внутри общего HTTPS узла учетные данные относятся только к API устройства. */
static bool FirmwareUrl(const char *settings_url, char url[REMOTE_FIRMWARE_URL_BYTES])
{
    size_t length = strlen(settings_url);
    const char suffix[] = "/api/device/settings";
    size_t suffix_length = sizeof(suffix) - 1;
    if (length <= suffix_length || strcmp(settings_url + length - suffix_length, suffix))
        return false;
    int bytes = snprintf(url, REMOTE_FIRMWARE_URL_BYTES, "%.*s/api/device/firmware", (int)(length - suffix_length), settings_url);
    return bytes > 0 && bytes < REMOTE_FIRMWARE_URL_BYTES;
}

static bool SameReport(OtaRemoteSnapshot_t first, OtaRemoteSnapshot_t second)
{
    return first.id == second.id && first.status == second.status && first.failure == second.failure &&
        first.progress == second.progress;
}

/* Отпечаток ELF различает сборки даже при сохраненном времени компиляции. */
static bool Report(RemoteFirmware_t *firmware, const NetworkHttpsAuth_t *auth, OtaRemoteSnapshot_t snapshot)
{
    const esp_app_desc_t *app = esp_app_get_description();
    char version[80]; // Версия, время и короткий отпечаток сборки по индексу байта
    snprintf(version, sizeof(version), "%s (%s %s, %02x%02x%02x%02x)", app->version, app->date, app->time,
        (unsigned)app->app_elf_sha256[0], (unsigned)app->app_elf_sha256[1],
        (unsigned)app->app_elf_sha256[2], (unsigned)app->app_elf_sha256[3]);
    cJSON *root = cJSON_CreateObject();
    bool encoded = root && cJSON_AddNumberToObject(root, "id", snapshot.id) &&
        cJSON_AddStringToObject(root, "status", phases[snapshot.status]) &&
        cJSON_AddNumberToObject(root, "progress", snapshot.progress) &&
        cJSON_AddStringToObject(root, "version", version) &&
        cJSON_AddStringToObject(root, "variant", app->project_name) &&
        cJSON_AddStringToObject(root, "failure", failures[snapshot.failure]) &&
        cJSON_PrintPreallocated(root, firmware->payload, sizeof(firmware->payload), false);
    cJSON_Delete(root);
    if (!encoded)
        return false;
    NetworkHttpsPayload_t payload = { .content_type = "application/json", .data = firmware->payload,
        .data_size = strlen(firmware->payload) };
    size_t received;
    int status;
    return NetworkHttps_SendAuth(firmware->url, false, auth, &payload, firmware->response,
        sizeof(firmware->response), &received, &status) == NETWORK_HTTPS_OK;
}

/* Номер задания укладывается в uint32_t и целиком представим в JSON. */
static bool ReadJob(const cJSON *root, uint32_t *id, const char **download_url)
{
    const cJSON *number = cJSON_GetObjectItemCaseSensitive(root, "id");
    if (!cJSON_IsNumber(number) || number->valuedouble < 0 || number->valuedouble > UINT32_MAX ||
        (double)(uint32_t)number->valuedouble != number->valuedouble)
        return false;
    *id = (uint32_t)number->valuedouble;
    const cJSON *url = cJSON_GetObjectItemCaseSensitive(root, "url");
    *download_url = cJSON_IsString(url) ? url->valuestring : NULL;
    return !*id || (*download_url && !strncmp(*download_url, "https://", 8));
}

void RemoteFirmware_Poll(RemoteFirmware_t *firmware, const char *settings_url, const NetworkHttpsAuth_t *auth,
    bool (*settings_priority)(void *context))
{
    int64_t now = esp_timer_get_time() / 1000;
    if (!OtaUpdate_AutoAvailable() || now < firmware->next_poll)
        return;
    if (!FirmwareUrl(settings_url, firmware->url))
        return;
    OtaRemoteSnapshot_t snapshot = OtaUpdate_RemoteSnapshot();
    bool active = snapshot.status == OTA_REMOTE_DOWNLOADING || snapshot.status == OTA_REMOTE_RESTARTING;
    firmware->next_poll = now + (active ? ACTIVE_POLL_MS : WAIT_POLL_MS);
    /* Сохраненный итог после перезапуска отправляется даже при снятом задании. */
    if (snapshot.id && !SameReport(snapshot, firmware->reported)) {
        if (!Report(firmware, auth, snapshot))
            return;
        firmware->reported = snapshot;
    }
    if (active || OtaUpdate_Busy())
        return;

    size_t received;
    int status;
    NetworkHttpsResult_t result = settings_priority ? NetworkHttps_GetAuthCancelable(firmware->url, auth,
        firmware->response, sizeof(firmware->response), &received, &status, 3500, settings_priority, NULL) :
        NetworkHttps_GetAuth(firmware->url, auth, firmware->response, sizeof(firmware->response), &received, &status);
    if (result != NETWORK_HTTPS_OK) {
        if (result == NETWORK_HTTPS_CANCELED)
            firmware->next_poll = now + WAIT_POLL_MS;
        else
            firmware->next_poll = now + IDLE_POLL_MS;
        return;
    }
    cJSON *root = cJSON_ParseWithLengthOpts(firmware->response, received + 1, NULL, true);
    uint32_t id;
    const char *download_url;
    if (ReadJob(root, &id, &download_url)) {
        if (!id) {
            if (now >= firmware->heartbeat_at && Report(firmware, auth, (OtaRemoteSnapshot_t){0}))
                firmware->heartbeat_at = now + IDLE_POLL_MS;
            firmware->waiting = 0;
            firmware->next_poll = now + IDLE_POLL_MS;
        }
        else if (id != snapshot.id) {
            // Загрузка начинается только после публикации задания и разрешения от приложения.
            OtaRemoteSnapshot_t waiting = { .id = id };
            if (id == firmware->waiting || Report(firmware, auth, waiting)) {
                firmware->waiting = id;
                if (OtaUpdate_StartRemote(id, download_url))
                    firmware->next_poll = now + ACTIVE_POLL_MS;
            }
        }
        else if (now >= firmware->heartbeat_at && Report(firmware, auth, snapshot))
            firmware->heartbeat_at = now + IDLE_POLL_MS;
    }
    cJSON_Delete(root);
}
