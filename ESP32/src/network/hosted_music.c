#include "hosted_music.h"

#include <inttypes.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "cJSON.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "network_https.h"

enum { URL_BYTES = 256, KEY_BYTES = 129, RESPONSE_BYTES = 2048, COMMAND_BODY_BYTES = 32, COMMAND_QUEUE_SIZE = 6,
    POLL_MS = 5000, RETRY_MS = 30000, ACTIVE_POLL_MS = 1000, ACTIVE_WAIT_MS = 90000 };

typedef struct {
    char url[URL_BYTES]; // Адрес управляющего HTTPS-ресурса по позиции байта
    char key[KEY_BYTES]; // Пароль устройства по позиции байта ASCII
    const char *ca; // Необязательный доверенный PEM на весь сеанс
    char *response; // Общий буфер ответа по позиции байта, принадлежит сетевому потоку
} MusicSettings_t;

typedef enum { HOSTED_TRACKS, HOSTED_PLAY_INDEX, HOSTED_PLAY_STEP, HOSTED_PLAY_SEEK } HostedMusicCommandKind_t;
typedef struct {
    HostedMusicCommandKind_t kind; // Запрос страницы или выбор композиции
    int64_t number; // Номер строки или трека, шаг смены либо позиция в секундах
} HostedMusicCommand_t;
typedef struct {
    AudioTrackPage_t page; // Последняя полученная страница
    unsigned selected; // Номер выбранной композиции от 1 либо ноль
} HostedMusicTracks_t;

static QueueHandle_t selections;
static QueueHandle_t commands; // Графика передает запросы и действия сетевой задаче
static QueueHandle_t tracks; // Одноэлементный снимок страницы каталога
static TaskHandle_t music_task; // Владелец запросов плеера и обложки
static _Atomic(const MusicSettings_t *) active_settings; // Опубликованный профиль на весь сеанс
static SemaphoreHandle_t cover_lock; // Графика копирует последний полученный снимок
static char *cover_pixels; // Пиксели RGB565 по порядку строк в PSRAM
static uint64_t cover_revision; // Номер команды, которой принадлежит снимок
static const char selection_path[] = "/device/selection"; // Суффикс управляющего ресурса

/* Соседние маршруты используют тот же префикс портала и те же учетные данные. */
static size_t PortalRootLength(const MusicSettings_t *settings)
{
    size_t length = strlen(settings->url);
    if (length <= sizeof(selection_path) - 1)
        return 0;
    length -= sizeof(selection_path) - 1;
    return strcmp(settings->url + length, selection_path) ? 0 : length;
}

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
        const cJSON *position = cJSON_GetObjectItemCaseSensitive(root, "position_s");
        double start = cJSON_IsNumber(position) ? position->valuedouble : 0;
        selection->position_s = start >= 0 && start <= UINT32_MAX && start == (uint32_t)start ? (uint32_t)start : 0;
        selection->seekable = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(root, "seekable"));
        const cJSON *cover = cJSON_GetObjectItemCaseSensitive(root, "has_cover");
        selection->cover_revision = cJSON_IsTrue(cover) ? (uint64_t)id : 0;
        selection->preserve_state = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(root, "preserve_state"));
        selection->received_us = esp_timer_get_time();
        *after = (uint64_t)id;
    }
    cJSON_Delete(root);
    return valid;
}

/* Обложка берется с того же HTTPS-сервера и не задерживает публикацию команды. */
static void FetchCover(const MusicSettings_t *settings, const NetworkHttpsAuth_t *auth, uint64_t revision)
{
    size_t root_length = PortalRootLength(settings);
    if (!cover_lock || !revision || !root_length)
        return;
    char url[URL_BYTES + 24]; // Адрес обложки с номером команды по позиции байта
    int url_length = snprintf(url, sizeof(url), "%.*s/device/cover?revision=%" PRIu64,
        (int)root_length, settings->url, revision);
    if (url_length < 0 || (size_t)url_length >= sizeof(url))
        return;
    char *pixels = heap_caps_malloc(HOSTED_MUSIC_COVER_BYTES + 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!pixels)
        return;
    size_t received;
    int status;
    if (NetworkHttps_GetAuth(url, auth, pixels, HOSTED_MUSIC_COVER_BYTES + 1, &received, &status) == NETWORK_HTTPS_OK &&
        status == 200 && received == HOSTED_MUSIC_COVER_BYTES) {
        xSemaphoreTake(cover_lock, portMAX_DELAY);
        char *previous = cover_pixels;
        cover_pixels = pixels;
        cover_revision = revision;
        xSemaphoreGive(cover_lock);
        pixels = previous;
    }
    free(pixels);
}

static bool TrackNumber(const cJSON *item, unsigned maximum, unsigned *number)
{
    if (!cJSON_IsNumber(item) || !(item->valuedouble >= 0 && item->valuedouble <= maximum) ||
        item->valuedouble != (unsigned)item->valuedouble)
        return false;
    *number = (unsigned)item->valuedouble;
    return true;
}

/* Полная страница заменяет снимок лишь после проверки границ и строк. */
static bool ParseTracks(char *body, unsigned first, HostedMusicTracks_t *result)
{
    cJSON *root = cJSON_ParseWithOpts(body, NULL, true);
    const cJSON *titles = cJSON_GetObjectItemCaseSensitive(root, "titles");
    bool valid = TrackNumber(cJSON_GetObjectItemCaseSensitive(root, "first"), HOSTED_MUSIC_TRACK_LIMIT,
        &result->page.first) && result->page.first == first &&
        TrackNumber(cJSON_GetObjectItemCaseSensitive(root, "total"), HOSTED_MUSIC_TRACK_LIMIT, &result->page.total) &&
        TrackNumber(cJSON_GetObjectItemCaseSensitive(root, "selected"), result->page.total, &result->selected) &&
        cJSON_IsArray(titles);
    unsigned count = first <= result->page.total ? result->page.total - first + 1 : 0;
    if (count > AUDIO_TRACK_PAGE_SIZE)
        count = AUDIO_TRACK_PAGE_SIZE;
    valid = valid && cJSON_GetArraySize(titles) == (int)count;
    for (unsigned index = 0; index < count && valid; index++) {
        const cJSON *title = cJSON_GetArrayItem(titles, index);
        valid = cJSON_IsString(title) && title->valuestring[0] &&
            strlen(title->valuestring) < sizeof(result->page.titles[index]);
        if (valid)
            strlcpy(result->page.titles[index], title->valuestring, sizeof(result->page.titles[index]));
    }
    cJSON_Delete(root);
    return valid;
}

static void FetchTracks(const MusicSettings_t *settings, const NetworkHttpsAuth_t *auth, unsigned first)
{
    size_t root_length = PortalRootLength(settings);
    if (!root_length)
        return;
    char url[URL_BYTES + 24]; // Адрес страницы с номером первой строки по позиции байта
    char *body = settings->response;
    size_t received;
    int status;
    snprintf(url, sizeof(url), "%.*s/device/tracks?first=%u", (int)root_length, settings->url, first);
    HostedMusicTracks_t result = {0};
    if (NetworkHttps_GetAuth(url, auth, body, RESPONSE_BYTES, &received, &status) == NETWORK_HTTPS_OK &&
        status == 200 && strlen(body) == received && ParseTracks(body, first, &result))
        xQueueOverwrite(tracks, &result);
}

static bool PlayTrack(const MusicSettings_t *settings, const NetworkHttpsAuth_t *auth, HostedMusicCommand_t command)
{
    size_t root_length = PortalRootLength(settings);
    if (!root_length)
        return false;
    char url[URL_BYTES]; // Адрес команд плеера по позиции байта
    char body[COMMAND_BODY_BYTES]; // JSON команды по позиции байта
    char reply[128]; // Подтверждение приема команды сервера по позиции байта
    size_t received;
    int status;
    snprintf(url, sizeof(url), "%.*s/device/play", (int)root_length, settings->url);
    const char *field = command.kind == HOSTED_PLAY_INDEX ? "index" :
        command.kind == HOSTED_PLAY_STEP ? "step" : "seek";
    int length = snprintf(body, sizeof(body), "{\"%s\":%" PRId64 "}", field, command.number);
    NetworkHttpsPayload_t payload = {
        .content_type = "application/json", .data = body, .data_size = (size_t)length
    };
    return NetworkHttps_SendAuth(url, false, auth, &payload, reply, sizeof(reply), &received, &status) ==
        NETWORK_HTTPS_OK && status >= 200 && status < 300;
}

/* Команда попадает в аудиозадачу до обращения за обложкой. */
static NetworkHttpsResult_t PollSelection(const MusicSettings_t *settings, const NetworkHttpsAuth_t *auth,
    uint64_t *after)
{
    char url[URL_BYTES + 24]; // Адрес с десятичной меткой принятой команды
    char *body = settings->response;
    size_t received;
    int status;
    snprintf(url, sizeof(url), "%s?after=%" PRIu64, settings->url, *after);
    NetworkHttpsResult_t result = NetworkHttps_GetAuth(url, auth, body, RESPONSE_BYTES, &received, &status);
    if (result == NETWORK_HTTPS_OK && status == 200 && strlen(body) == received) {
        HostedMusicSelection_t selection;
        if (ParseSelection(body, after, &selection)) {
            // Частный корень действует только для того же HTTPS-сервера и порта.
            size_t origin = 8 + strcspn(settings->url + 8, "/");
            bool same_origin = !strncmp(selection.url, settings->url, origin) &&
                selection.url[origin] == '/';
            selection.ca_pem = same_origin ? settings->ca : NULL;
            xQueueOverwrite(selections, &selection);
            FetchCover(settings, auth, selection.cover_revision);
        }
    }
    return result;
}

/* Очередь будит владельца между опросами. Принятая команда ускоряет опрос выбора. */
static void PollMusic(void *argument)
{
    const MusicSettings_t *settings = argument;
    const NetworkHttpsAuth_t auth = { .username = "petbox", .password = settings->key, .ca_pem = settings->ca };
    uint64_t after = 0; // Номер последней опубликованной команды
    int64_t poll_at = 0, active_until = 0; // Сроки следующего и учащенного опроса, мкс
    for (;;) {
        HostedMusicCommand_t command;
        if (commands && xQueueReceive(commands, &command, 0) == pdTRUE) {
            if (command.kind == HOSTED_TRACKS)
                FetchTracks(settings, &auth, command.number);
            else if (PlayTrack(settings, &auth, command)) {
                poll_at = 0;
                active_until = esp_timer_get_time() + ACTIVE_WAIT_MS * 1000LL;
            }
        }
        if (esp_timer_get_time() >= poll_at) {
            uint64_t previous = after;
            NetworkHttpsResult_t result = PollSelection(settings, &auth, &after);
            if (after != previous && active_until) {
                HostedMusicTracks_t current;
                active_until = 0;
                if (tracks && xQueuePeek(tracks, &current, 0) == pdTRUE && !uxQueueMessagesWaiting(commands))
                    FetchTracks(settings, &auth, current.page.first);
            }
            int64_t now = esp_timer_get_time();
            bool ready = result == NETWORK_HTTPS_OK || result == NETWORK_HTTPS_OFFLINE ||
                result == NETWORK_HTTPS_CLOCK_UNAVAILABLE;
            unsigned interval = now < active_until && ready ? ACTIVE_POLL_MS : ready ? POLL_MS : RETRY_MS;
            poll_at = now + interval * 1000LL;
        }
        int64_t remaining = poll_at - esp_timer_get_time();
        if (remaining > 0 && (!commands || !uxQueueMessagesWaiting(commands))) {
            TickType_t wait = pdMS_TO_TICKS((remaining + 999) / 1000);
            ulTaskNotifyTake(pdTRUE, wait ? wait : 1);
        }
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
    MusicSettings_t *settings = heap_caps_malloc(sizeof(*settings) + RESPONSE_BYTES, caps);
    if (!settings)
        return false;
    strlcpy(settings->url, url, sizeof(settings->url));
    strlcpy(settings->key, key, sizeof(settings->key));
    settings->ca = ca;
    settings->response = (char *)(settings + 1);
    selections = xQueueCreateWithCaps(1, sizeof(HostedMusicSelection_t), caps);
    if (PortalRootLength(settings)) {
        commands = xQueueCreateWithCaps(COMMAND_QUEUE_SIZE, sizeof(HostedMusicCommand_t), caps);
        tracks = xQueueCreateWithCaps(1, sizeof(HostedMusicTracks_t), caps);
    }
    cover_lock = xSemaphoreCreateMutex();
    if (selections && xTaskCreateWithCaps(PollMusic, "host_music", 12288, settings, 3, &music_task, caps) == pdPASS) {
        atomic_store(&active_settings, settings);
        return true;
    }
    if (selections)
        vQueueDeleteWithCaps(selections);
    if (commands)
        vQueueDeleteWithCaps(commands);
    if (tracks)
        vQueueDeleteWithCaps(tracks);
    if (cover_lock)
        vSemaphoreDelete(cover_lock);
    cover_lock = NULL;
    selections = commands = tracks = NULL;
    heap_caps_free(settings);
    return false;
}

bool HostedMusic_PortalUrl(char *url, size_t capacity)
{
    const MusicSettings_t *settings = atomic_load(&active_settings);
    if (!settings)
        return false;
    size_t length = PortalRootLength(settings);
    if (!length || length + 2 > capacity)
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

bool HostedMusic_CopyCover(uint64_t revision, void *pixels)
{
    if (!revision || !pixels || !atomic_load(&active_settings) || !cover_lock || xSemaphoreTake(cover_lock, 0) != pdTRUE)
        return false;
    bool ready = revision == cover_revision;
    if (ready)
        memcpy(pixels, cover_pixels, HOSTED_MUSIC_COVER_BYTES);
    xSemaphoreGive(cover_lock);
    return ready;
}

static bool SendCommand(HostedMusicCommandKind_t kind, int64_t number)
{
    HostedMusicCommand_t command = {kind, number};
    if (!atomic_load(&active_settings) || !commands || xQueueSend(commands, &command, 0) != pdTRUE)
        return false;
    xTaskNotifyGive(music_task);
    return true;
}

bool HostedMusic_RequestTracks(unsigned first)
{
    return first >= 1 && first <= HOSTED_MUSIC_TRACK_LIMIT && atomic_load(&active_settings) && tracks &&
        SendCommand(HOSTED_TRACKS, first);
}

bool HostedMusic_PlayIndex(unsigned index)
{
    return index >= 1 && index <= HOSTED_MUSIC_TRACK_LIMIT && SendCommand(HOSTED_PLAY_INDEX, index);
}

bool HostedMusic_Step(int step)
{
    return step >= -1 && step <= 1 && SendCommand(HOSTED_PLAY_STEP, step);
}

bool HostedMusic_Seek(uint32_t seconds)
{
    return SendCommand(HOSTED_PLAY_SEEK, seconds);
}

bool HostedMusic_CopyTracks(AudioTrackPage_t *page, unsigned *selected)
{
    HostedMusicTracks_t result;
    if (!page || !selected || !atomic_load(&active_settings) || !tracks || xQueuePeek(tracks, &result, 0) != pdTRUE)
        return false;
    *page = result.page;
    *selected = result.selected;
    return true;
}
