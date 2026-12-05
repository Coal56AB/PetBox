#include "hosted_music.h"

#include <inttypes.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include "cJSON.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "network_https.h"

enum { URL_BYTES = 256, KEY_BYTES = 129, RESPONSE_BYTES = 2048, POLL_MS = 5000, RETRY_MS = 30000 };

typedef struct {
    char url[URL_BYTES]; // Адрес управляющего HTTPS-ресурса по позиции байта
    char key[KEY_BYTES]; // Пароль устройства по позиции байта ASCII
    const char *ca; // Необязательный доверенный PEM на весь сеанс
} MusicSettings_t;

static QueueHandle_t selections;
static _Atomic(const MusicSettings_t *) active_settings; // Опубликованный профиль на весь сеанс

/* Поток воспроизведения открывает только подтверждённый адрес HTTPS. */
static bool ParseSelection(char *body, uint64_t *after, HostedMusicSelection_t *selection)
{
    cJSON *root = cJSON_ParseWithOpts(body, NULL, true);
    const cJSON *revision = cJSON_GetObjectItemCaseSensitive(root, "revision");
    const cJSON *link = cJSON_GetObjectItemCaseSensitive(root, "url");
    const cJSON *title = cJSON_GetObjectItemCaseSensitive(root, "title");
    const cJSON *duration = cJSON_GetObjectItemCaseSensitive(root, "duration_s");
    double id = cJSON_IsNumber(revision) ? revision->valuedouble : 0;
    bool valid = id > (double)*after && id <= 9007199254740991.0 && id == (double)(uint64_t)id &&
        cJSON_IsString(link) && !strncmp(link->valuestring, "https://", 8) && RadioStream_ValidUrl(link->valuestring) &&
        cJSON_IsString(title) && title->valuestring[0] && strlen(title->valuestring) < sizeof(selection->title);
    if (valid) {
        strlcpy(selection->url, link->valuestring, sizeof(selection->url));
        strlcpy(selection->title, title->valuestring, sizeof(selection->title));
        double seconds = cJSON_IsNumber(duration) ? duration->valuedouble : 0;
        selection->duration_s = seconds >= 1 && seconds <= UINT32_MAX ? (uint32_t)seconds : 0;
        selection->received_us = esp_timer_get_time();
        *after = (uint64_t)id;
    }
    cJSON_Delete(root);
    return valid;
}

/* Запросы к серверу владельца выполняются независимо от декодера и голосового шлюза. */
static void PollMusic(void *argument)
{
    const MusicSettings_t *settings = argument;
    const NetworkHttpsAuth_t auth = { .username = "petbox", .password = settings->key, .ca_pem = settings->ca };
    uint64_t after = 0;
    for (;;) {
        char url[URL_BYTES + 24]; // Адрес с десятичной меткой принятой команды
        char body[RESPONSE_BYTES]; // Ответ сервера UTF-8 с завершающим нулём
        size_t received;
        int status;
        snprintf(url, sizeof(url), "%s?after=%" PRIu64, settings->url, after);
        NetworkHttpsResult_t result = NetworkHttps_GetAuth(url, &auth, body, sizeof(body), &received, &status);
        if (result == NETWORK_HTTPS_OK && status == 200 && strlen(body) == received) {
            HostedMusicSelection_t selection;
            if (ParseSelection(body, &after, &selection)) {
                // Частный корень действует только для того же HTTPS-сервера и порта.
                size_t origin = 8 + strcspn(settings->url + 8, "/");
                bool same_origin = !strncmp(selection.url, settings->url, origin) &&
                    selection.url[origin] == '/';
                selection.ca_pem = same_origin ? settings->ca : NULL;
                xQueueOverwrite(selections, &selection);
            }
        }
        bool network_pending = result == NETWORK_HTTPS_OFFLINE || result == NETWORK_HTTPS_CLOCK_UNAVAILABLE;
        vTaskDelay(pdMS_TO_TICKS(result == NETWORK_HTTPS_OK || network_pending ? POLL_MS : RETRY_MS));
    }
}

bool HostedMusic_Start(const char *url, const char *key, const char *ca)
{
    const char alphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-._~";
    size_t key_length = key ? strnlen(key, KEY_BYTES) : 0;
    if (selections || !url || strnlen(url, URL_BYTES) == URL_BYTES || strchr(url, '?') ||
        strncmp(url, "https://", 8) || !RadioStream_ValidUrl(url) ||
        key_length < 32 || key_length == KEY_BYTES || strspn(key, alphabet) != key_length)
        return false;
    const unsigned caps = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
    MusicSettings_t *settings = heap_caps_malloc(sizeof(*settings), caps);
    if (!settings)
        return false;
    strlcpy(settings->url, url, sizeof(settings->url));
    strlcpy(settings->key, key, sizeof(settings->key));
    settings->ca = ca;
    selections = xQueueCreateWithCaps(1, sizeof(HostedMusicSelection_t), caps);
    if (selections && xTaskCreateWithCaps(PollMusic, "host_music", 8192, settings, 3, NULL, caps) == pdPASS) {
        atomic_store(&active_settings, settings);
        return true;
    }
    if (selections)
        vQueueDeleteWithCaps(selections);
    selections = NULL;
    heap_caps_free(settings);
    return false;
}

bool HostedMusic_PortalUrl(char *url, size_t capacity)
{
    static const char resource[] = "/device/selection";
    const MusicSettings_t *settings = atomic_load(&active_settings);
    if (!settings)
        return false;
    size_t url_length = strlen(settings->url);
    if (url_length <= sizeof(resource) - 1)
        return false;
    size_t length = url_length - (sizeof(resource) - 1);
    if (length + 2 > capacity || strcmp(settings->url + length, resource))
        return false;
    memcpy(url, settings->url, length);
    url[length] = '/';
    url[length + 1] = '\0';
    return true;
}

bool HostedMusic_Take(HostedMusicSelection_t *selection)
{
    return selections && xQueueReceive(selections, selection, 0) == pdTRUE;
}
