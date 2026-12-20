#include "hosted_music.h"

#include <inttypes.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "cJSON.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "network_https.h"

enum { URL_BYTES = 256, KEY_BYTES = 129, RESPONSE_BYTES = 2048, COMMAND_BODY_BYTES = 96, COMMAND_QUEUE_SIZE = 6,
    POLL_MS = 5000, RETRY_MS = 30000, ACTIVE_POLL_MS = 300, ACTIVE_RETRY_MS = 1500,
    COMMAND_STATUS_MS = 1200, ACTIVE_WAIT_MS = 90000, ACCOUNTS_POLL_MS = 30000 };
enum { COVER_TRIES = 3, COVER_BUSY_MS = 250, COVER_RETRY_MS = 1500 };
enum { STARTUP_NETWORK_WAIT_MS = 8000, STARTUP_NETWORK_POLL_MS = 250 }; // Срок ускоренного ожидания Wi-Fi и UTC, мс
enum { TRACK_PAGE_FRESH_US = 60000000 }; // Срок повторного использования страницы, мкс
enum { TRACK_BACKGROUND_TIMEOUT_MS = 2500, TRACK_STARTUP_TIMEOUT_MS = 11000,
    TRACK_FOREGROUND_TIMEOUT_MS = 10000 }; // Общие пределы чтения страницы, мс
enum { LOGIN_POLL_MS = 5000, LOGIN_RESPONSE_MS = 10000, LOGIN_PREPARE_SECONDS = 30,
    LOGIN_MAX_SECONDS = 900, LOGIN_ORIGIN_BITS = 2,
    LOGIN_ORIGIN_MASK = (1u << LOGIN_ORIGIN_BITS) - 1, LOGIN_DISCONNECT = 1u << LOGIN_ORIGIN_BITS,
    LOGIN_CANCEL = LOGIN_DISCONNECT << 1, LOGIN_SUBMIT = LOGIN_CANCEL << 1,
    LOGIN_REQUEST_MASK = LOGIN_ORIGIN_MASK | LOGIN_DISCONNECT | LOGIN_CANCEL | LOGIN_SUBMIT };
_Static_assert(MUSIC_ORIGIN_COUNT - 1 <= LOGIN_ORIGIN_MASK, "Music origin must fit login request");

typedef struct {
    char url[URL_BYTES]; // Адрес управляющего HTTPS-ресурса по позиции байта
    char key[KEY_BYTES]; // Пароль устройства по позиции байта ASCII
    const char *ca; // Необязательный доверенный PEM на весь сеанс
    char *response; // Общий буфер ответа по позиции байта, принадлежит сетевому потоку
} MusicSettings_t;

typedef enum { HOSTED_TRACKS, HOSTED_PLAY_INDEX, HOSTED_PLAY_STEP, HOSTED_PLAY_SEEK, HOSTED_SHUFFLE,
    HOSTED_PLAY_FOUND, HOSTED_PLAY_ADVANCE } HostedMusicCommandKind_t;
typedef struct {
    HostedMusicCommandKind_t kind; // Запрос страницы или выбор композиции
    int64_t number; // Номер строки или трека, шаг смены либо позиция в секундах
    unsigned playlist; // Ноль для избранного либо номер плейлиста от 1
    MusicOrigin_t origin; // Источник при отправке запроса
    bool idle; // Выбор первой позиции завершённого списка без пуска
    uint32_t request_id; // Номер запроса страницы
    unsigned catalog_epoch; // Редакция источника и аккаунта в момент запроса страницы
    uint64_t revision; // Номер завершающегося выбора при продолжении очереди
    char found[MUSIC_TICKET_BYTES]; // Разрешение запуска найденного трека по позиции байта
} HostedMusicCommand_t;
typedef struct {
    AudioTrackPage_t page; // Последняя полученная страница
    unsigned selected; // Номер выбранной композиции от 1 либо ноль
    unsigned playlist; // Плейлист либо обозначение каталога плейлистов
    MusicOrigin_t origin; // Сервис, которому принадлежит страница
    uint32_t request_id; // Номер запроса страницы
    unsigned catalog_epoch; // Редакция источника и аккаунта страницы
    int64_t fetched_us; // Момент получения пригодной страницы, мкс
    HostedTracksStatus_t status; // Результат запроса
    bool prepared; // Портал подготовил адрес сохранённой композиции
} HostedMusicTracks_t;

typedef struct {
    uint64_t revision; // Запрошенная версия обложки
    MusicOrigin_t origin; // Источник композиции
} HostedCoverRequest_t;

typedef struct {
    unsigned request; // Поколение в старших битах, источник в младших
    HostedMusicLoginStatus_t status; // Состояние входа из ответа сервера
    char url[HOSTED_MUSIC_LOGIN_URL_BYTES]; // HTTPS-адрес подтверждения по позиции байта
    char code[HOSTED_MUSIC_LOGIN_CODE_BYTES]; // Код подтверждения по позиции байта ASCII
} HostedMusicLogin_t;

typedef struct {
    unsigned request; // Последний запрос, принятый сетевой задачей
    int64_t next_at; // Срок следующей проверки, мкс, ноль по завершении
    int64_t expires_at; // Локальная граница опроса, мкс
    bool qr_ready; // Сервер уже выдал QR с собственным сроком действия
    bool code_window; // Сервер открыл шаг цифрового кода
    bool retry_start; // Один повтор первого запроса при обрыве связи
    bool retried_start; // Повтор первого запроса уже отправлен
} HostedMusicLoginPoll_t;

static QueueHandle_t selections;
static QueueHandle_t commands; // Графика передает запросы и действия сетевой задаче
static QueueHandle_t tracks; // Одноэлементный снимок страницы каталога
static TaskHandle_t music_task; // Владелец запросов плеера
static _Atomic(const MusicSettings_t *) active_settings; // Опубликованный профиль на весь сеанс
static QueueHandle_t cover_requests; // Последняя обложка для отдельной сетевой задачи
static SemaphoreHandle_t cover_lock; // Графика копирует последний полученный снимок
static char *cover_pixels; // Пиксели RGB565 по порядку строк в PSRAM
static uint64_t cover_revision; // Версия полученной обложки
static const char selection_path[] = "/device/selection"; // Суффикс управляющего ресурса
static atomic_uint selected_origin; // Фильтр сетевых команд по выбранному источнику
static atomic_uint status_snapshot; // Состояние команды для графического потока
static atomic_uint accounts; // Биты известных состояний сверху, подключенных снизу
static atomic_bool startup_ready; // Первый снимок выбора и аккаунтов получен
static bool startup_play_requested; // Сетевая задача уже приняла прикладную команду плеера
static atomic_uint last_tracks_request; // Счётчик запросов страниц
static atomic_uint last_tracks_epoch; // Редакция каталога последнего принятого запроса
static atomic_uint last_tracks_first, last_tracks_playlist; // Границы последнего принятого запроса
static atomic_uint catalog_epoch; // Смена источника или аккаунта отменяет старые страницы
static QueueHandle_t login_snapshot; // Одноэлементный снимок сетевого входа
static atomic_uint login_request; // Владелец запроса — графический поток
static atomic_uint login_code_value; // Код из шести цифр плюс один до отправки

static const char *ProviderName(MusicOrigin_t origin)
{
    return origin == MUSIC_ORIGIN_VK ? "vk" : origin == MUSIC_ORIGIN_YANDEX ? "yandex" : "all";
}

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
    const cJSON *provider = cJSON_GetObjectItemCaseSensitive(root, "provider");
    bool remembered = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(root, "remembered"));
    bool failed = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(root, "failed"));
    bool prepared = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(root, "prepared"));
    const cJSON *ttl = cJSON_GetObjectItemCaseSensitive(root, "prepared_ttl_s");
    double prepared_ttl = cJSON_IsNumber(ttl) ? ttl->valuedouble : 0;
    bool yandex = cJSON_IsString(provider) && !strcmp(provider->valuestring, "yandex");
    bool vk = cJSON_IsString(provider) && !strcmp(provider->valuestring, "vk");
    bool valid_url = cJSON_IsString(link) && !strncmp(link->valuestring, "https://", 8) &&
        RadioStream_ValidUrl(link->valuestring);
    double id = cJSON_IsNumber(revision) ? revision->valuedouble : 0;
    bool valid = id > (double)*after && id <= 9007199254740991.0 && id == (double)(uint64_t)id &&
        ((remembered || failed) ? (yandex || vk) && !link && !(remembered && failed) : valid_url) &&
        (!prepared || (!remembered && !failed && prepared_ttl >= 1 && prepared_ttl <= 60 &&
            prepared_ttl == (unsigned)prepared_ttl &&
            cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(root, "preserve_state")))) &&
        cJSON_IsString(title) && title->valuestring[0] && strlen(title->valuestring) < sizeof(selection->title);
    if (valid) {
        if (remembered || failed)
            selection->url[0] = 0;
        else
            strlcpy(selection->url, link->valuestring, sizeof(selection->url));
        strlcpy(selection->title, title->valuestring, sizeof(selection->title));
        double seconds = cJSON_IsNumber(duration) ? duration->valuedouble : 0;
        selection->duration_s = seconds >= 1 && seconds <= UINT32_MAX ? (uint32_t)seconds : 0;
        const cJSON *position = cJSON_GetObjectItemCaseSensitive(root, "position_s");
        double start = cJSON_IsNumber(position) ? position->valuedouble : 0;
        selection->position_s = start >= 0 && start <= UINT32_MAX && start == (uint32_t)start ? (uint32_t)start : 0;
        selection->seekable = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(root, "seekable"));
        selection->origin = vk ? MUSIC_ORIGIN_VK : MUSIC_ORIGIN_YANDEX;
        const cJSON *playlist = cJSON_GetObjectItemCaseSensitive(root, "playlist");
        double list_id = cJSON_IsNumber(playlist) ? playlist->valuedouble : -1;
        selection->playlist = !playlist || cJSON_IsNull(playlist) ? 0 :
            list_id >= 0 && list_id <= HOSTED_MUSIC_TRACK_LIMIT && list_id == (unsigned)list_id ?
            (unsigned)list_id : HOSTED_MUSIC_PLAYLISTS;
        selection->revision = (uint64_t)id;
        const cJSON *cover = cJSON_GetObjectItemCaseSensitive(root, "has_cover");
        const cJSON *cover_id = cJSON_GetObjectItemCaseSensitive(root, "cover_revision");
        double image = cJSON_IsNumber(cover_id) ? cover_id->valuedouble : id;
        if (!(image >= 1 && image <= id && image == (double)(uint64_t)image))
            image = id;
        selection->cover_revision = cJSON_IsTrue(cover) ? (uint64_t)image : 0;
        selection->preserve_state = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(root, "preserve_state"));
        selection->remembered = remembered;
        selection->prepared = prepared;
        selection->prepared_ttl_s = prepared ? (unsigned)prepared_ttl : 0;
        selection->failed = failed;
        selection->queue_reset = remembered && cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(root, "queue_reset"));
        const cJSON *queue_size = cJSON_GetObjectItemCaseSensitive(root, "queue_total");
        int tracks = cJSON_IsNumber(queue_size) ? queue_size->valueint : 0;
        selection->queue_total = tracks > 0 && tracks <= HOSTED_MUSIC_TRACK_LIMIT ? (unsigned)tracks : 0;
        selection->received_us = esp_timer_get_time();
        *after = (uint64_t)id;
    }
    cJSON_Delete(root);
    return valid;
}

/* Отсутствие обложки завершает запрос, временный сетевой сбой оставляет повтор. */
static bool FetchCover(const MusicSettings_t *settings, const NetworkHttpsAuth_t *auth, uint64_t revision)
{
    size_t root_length = PortalRootLength(settings);
    if (!cover_lock || !revision || !root_length || cover_revision == revision)
        return true;
    char url[URL_BYTES + 24]; // Адрес с версией обложки по позиции байта
    int url_length = snprintf(url, sizeof(url), "%.*s/device/cover?revision=%" PRIu64,
        (int)root_length, settings->url, revision);
    if (url_length < 0 || (size_t)url_length >= sizeof(url))
        return true;
    char *pixels = heap_caps_malloc(HOSTED_MUSIC_COVER_BYTES + 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!pixels)
        return false;
    size_t received;
    int status;
    NetworkHttpsResult_t result = NetworkHttps_GetAuth(url, auth, pixels, HOSTED_MUSIC_COVER_BYTES + 1,
        &received, &status);
    bool ready = result == NETWORK_HTTPS_OK && status == 200 && received == HOSTED_MUSIC_COVER_BYTES;
    if (ready) {
        xSemaphoreTake(cover_lock, portMAX_DELAY);
        char *previous = cover_pixels;
        cover_pixels = pixels;
        cover_revision = revision;
        xSemaphoreGive(cover_lock);
        pixels = previous;
    }
    free(pixels);
    return ready || (result == NETWORK_HTTPS_HTTP_ERROR && (status == 401 || status == 403 || status == 404));
}

static void QueueCover(MusicOrigin_t origin, uint64_t revision)
{
    HostedCoverRequest_t request = { .revision = revision, .origin = origin };
    if (cover_requests)
        xQueueOverwrite(cover_requests, &request);
}

/* Запрос картинки не занимает очередь команд, смена выбора прерывает ожидание повтора. */
static void CoverTask(void *argument)
{
    const MusicSettings_t *settings = argument;
    const NetworkHttpsAuth_t auth = { .username = "petbox", .password = settings->key, .ca_pem = settings->ca };
    for (;;) {
        HostedCoverRequest_t request;
        if (xQueueReceive(cover_requests, &request, portMAX_DELAY) != pdTRUE)
            continue;
        unsigned attempts = 0;
        while (request.revision && request.origin == atomic_load(&selected_origin)) {
            unsigned delay = COVER_BUSY_MS;
            if (atomic_load_explicit(&startup_ready, memory_order_acquire) &&
                atomic_load(&status_snapshot) != HOSTED_MUSIC_PENDING && !uxQueueMessagesWaiting(commands)) {
                if (FetchCover(settings, &auth, request.revision) || ++attempts >= COVER_TRIES)
                    break;
                delay = COVER_RETRY_MS;
            }
            HostedCoverRequest_t next;
            if (xQueueReceive(cover_requests, &next, pdMS_TO_TICKS(delay)) == pdTRUE &&
                (next.revision != request.revision || next.origin != request.origin)) {
                request = next;
                attempts = 0;
            }
        }
    }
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
    const cJSON *warm = cJSON_GetObjectItemCaseSensitive(root, "warm_ready");
    result->prepared = valid && cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(root, "prepared_ready"));
    if (valid && cJSON_IsBool(warm))
        ESP_LOGI("music", "Startup stream ready=%u prepared=%u", (unsigned)cJSON_IsTrue(warm),
            (unsigned)result->prepared);
    cJSON_Delete(root);
    return valid;
}

/* Открытие уже загружаемой страницы использует её результат. Другие команды отменяют чтение. */
static bool CancelTrackRead(void *context)
{
    const HostedMusicTracks_t *page = context;
    if (page->origin != atomic_load(&selected_origin) || page->catalog_epoch != atomic_load(&catalog_epoch))
        return true;
    HostedMusicCommand_t next;
    return xQueuePeek(commands, &next, 0) == pdTRUE && (next.kind != HOSTED_TRACKS ||
        next.origin != page->origin || next.catalog_epoch != page->catalog_epoch ||
        next.number != page->page.first || next.playlist != page->playlist);
}

/* Открытая страница уступает принятой команде воспроизведения или более новой странице. */
static bool CancelVisibleTrackRead(void *context)
{
    const HostedMusicTracks_t *page = context;
    return page->origin != atomic_load(&selected_origin) || page->catalog_epoch != atomic_load(&catalog_epoch) ||
        (page->request_id && page->request_id != atomic_load(&last_tracks_request)) ||
        (atomic_load(&status_snapshot) == HOSTED_MUSIC_PENDING && uxQueueMessagesWaiting(commands));
}

/* Опрос уступает воспроизведению и смене источника. Страница использует уже открываемый сеанс. */
static bool CancelMusicPoll(void *context)
{
    const MusicOrigin_t *origin = context;
    return *origin != (MusicOrigin_t)atomic_load(&selected_origin) ||
        (atomic_load(&status_snapshot) == HOSTED_MUSIC_PENDING && uxQueueMessagesWaiting(commands));
}

static HostedTracksStatus_t ReadTrackPage(const MusicSettings_t *settings, const NetworkHttpsAuth_t *auth,
    HostedMusicTracks_t *result, bool advance, bool background)
{
    unsigned first = result->page.first, playlist = result->playlist;
    MusicOrigin_t origin = result->origin;
    size_t root_length = PortalRootLength(settings);
    if (!root_length)
        return HOSTED_TRACKS_FAILED;
    char url[URL_BYTES + 64]; // Адрес страницы с номером первой строки и сервисом по позиции байта
    char *body = settings->response;
    size_t received;
    int status;
    const char *route = playlist == HOSTED_MUSIC_PLAYLISTS ? "playlists" : "tracks";
    int size = snprintf(url, sizeof(url), "%.*s/device/%s?first=%u&provider=%s",
        (int)root_length, settings->url, route, first, ProviderName(origin));
    if (size <= 0 || (size_t)size >= sizeof(url))
        return HOSTED_TRACKS_FAILED;
    if (playlist && playlist != HOSTED_MUSIC_PLAYLISTS)
        snprintf(url + size, sizeof(url) - size, "&playlist=%u", playlist);
    bool warm = background && !result->request_id && origin == MUSIC_ORIGIN_YANDEX && first == 1 && !playlist &&
        !startup_play_requested && !atomic_load(&startup_ready);
    if (warm)
        strlcat(url, "&warm=1", sizeof(url));
    unsigned timeout = background ? (result->request_id ? TRACK_BACKGROUND_TIMEOUT_MS : TRACK_STARTUP_TIMEOUT_MS) :
        TRACK_FOREGROUND_TIMEOUT_MS;
#ifdef PETBOX_AUDIO_DIAG
    int64_t request_at = esp_timer_get_time();
    ESP_LOGI("music_latency", "t_us=%" PRId64 " event=page_start provider=%s first=%u playlist=%u",
        request_at, ProviderName(origin), first, playlist);
#endif
    NetworkHttpsResult_t network = !advance ?
        NetworkHttps_GetAuthCancelable(url, auth, body, RESPONSE_BYTES, &received, &status, timeout,
            background ? CancelTrackRead : CancelVisibleTrackRead, result) :
        NetworkHttps_GetAuth(url, auth, body, RESPONSE_BYTES, &received, &status);
    // Портал прежней версии поддерживает получение списка без необязательного прогрева.
    if (warm && network == NETWORK_HTTPS_HTTP_ERROR && status == 400) {
        url[size] = 0;
        network = NetworkHttps_GetAuthCancelable(url, auth, body, RESPONSE_BYTES, &received, &status, timeout,
            CancelTrackRead, result);
    }
    bool retry = network == NETWORK_HTTPS_TIMEOUT || network == NETWORK_HTTPS_TRANSPORT_ERROR ||
        (network == NETWORK_HTTPS_HTTP_ERROR && (status == 502 || status == 503 || status == 504));
    if (advance && retry && origin == atomic_load(&selected_origin)) {
        /* Повтор чтения списка предшествует команде запуска следующего трека. */
        ESP_LOGI("host_music", "Retry tracks for next track: source=%s https=%d http=%d",
            ProviderName(origin), network, status);
        network = NetworkHttps_GetAuth(url, auth, body, RESPONSE_BYTES, &received, &status);
    }
    if (network != NETWORK_HTTPS_OK) {
        if (network == NETWORK_HTTPS_CANCELED) {
#ifdef PETBOX_AUDIO_DIAG
            ESP_LOGI("music_latency", "t_us=%" PRId64 " event=page_cancel provider=%s elapsed_us=%" PRId64,
                esp_timer_get_time(), ProviderName(origin), esp_timer_get_time() - request_at);
#endif
            return HOSTED_TRACKS_PENDING;
        }
#ifdef PETBOX_AUDIO_DIAG
        ESP_LOGI("music_latency", "t_us=%" PRId64 " event=page_fail provider=%s elapsed_us=%" PRId64
            " https=%d http=%d", esp_timer_get_time(), ProviderName(origin), esp_timer_get_time() - request_at,
            network, status);
#endif
        ESP_LOGW("host_music", "Tracks request: source=%s first=%u playlist=%u https=%d http=%d",
            ProviderName(origin), first, playlist, network, status);
        return network == NETWORK_HTTPS_OFFLINE ? HOSTED_TRACKS_OFFLINE : HOSTED_TRACKS_FAILED;
    }
    if (status == 200 && strlen(body) == received && ParseTracks(body, first, result)) {
#ifdef PETBOX_AUDIO_DIAG
        ESP_LOGI("music_latency", "t_us=%" PRId64 " event=page_ready provider=%s elapsed_us=%" PRId64
            " prepared=%u", esp_timer_get_time(), ProviderName(origin), esp_timer_get_time() - request_at,
            (unsigned)result->prepared);
#endif
        return HOSTED_TRACKS_READY;
    }
#ifdef PETBOX_AUDIO_DIAG
    ESP_LOGI("music_latency", "t_us=%" PRId64 " event=page_fail provider=%s elapsed_us=%" PRId64
        " https=%d http=%d parse=1", esp_timer_get_time(), ProviderName(origin), esp_timer_get_time() - request_at,
        network, status);
#endif
    ESP_LOGW("host_music", "Tracks reply: source=%s first=%u playlist=%u http=%d bytes=%u",
        ProviderName(origin), first, playlist, status, (unsigned)received);
    return HOSTED_TRACKS_FAILED;
}

static bool SameTrackPage(const HostedMusicTracks_t *page, MusicOrigin_t origin, unsigned epoch, unsigned first, unsigned playlist)
{
    return page->origin == origin && page->catalog_epoch == epoch && page->page.first == first && page->playlist == playlist;
}

static bool FreshTrackPage(const HostedMusicTracks_t *page)
{
    return page->status == HOSTED_TRACKS_READY && esp_timer_get_time() - page->fetched_us < TRACK_PAGE_FRESH_US;
}

/* Неудачное обновление сохраняет ещё пригодную страницу того же каталога. */
static HostedTracksStatus_t FetchTracks(const MusicSettings_t *settings, const NetworkHttpsAuth_t *auth, unsigned first,
    MusicOrigin_t origin, unsigned playlist, uint32_t request_id, unsigned epoch, bool refreshing)
{
    HostedMusicTracks_t result = { .origin = origin, .playlist = playlist, .page.first = first,
        .request_id = request_id, .catalog_epoch = epoch };
    result.status = ReadTrackPage(settings, auth, &result, false, refreshing || !request_id);
    result.page.first = first;
    if (result.status == HOSTED_TRACKS_READY)
        result.fetched_us = esp_timer_get_time();
    if (result.status == HOSTED_TRACKS_PENDING || origin != atomic_load(&selected_origin) || epoch != atomic_load(&catalog_epoch))
        return HOSTED_TRACKS_PENDING;
    HostedMusicTracks_t previous;
    bool keep = refreshing && result.status != HOSTED_TRACKS_READY && xQueuePeek(tracks, &previous, 0) == pdTRUE &&
        SameTrackPage(&previous, origin, epoch, first, playlist) && FreshTrackPage(&previous);
    if (!keep)
        xQueueOverwrite(tracks, &result);
    return result.status;
}

static bool PlayTrack(const MusicSettings_t *settings, const NetworkHttpsAuth_t *auth,
    HostedMusicCommand_t command, unsigned *ticket)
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
    int length;
    if (command.kind == HOSTED_SHUFFLE)
        length = snprintf(body, sizeof(body), "{\"shuffle\":true,\"provider\":\"%s\"}", ProviderName(command.origin));
    else if (command.kind == HOSTED_PLAY_FOUND)
        length = snprintf(body, sizeof(body), "{\"provider\":\"%s\",\"ticket\":\"%s\"}",
            ProviderName(command.origin), command.found);
    else if (command.playlist)
        length = snprintf(body, sizeof(body), "{\"%s\":%" PRId64 ",\"provider\":\"%s\",\"playlist\":%u%s}",
            field, command.number, ProviderName(command.origin), command.playlist, command.idle ? ",\"idle\":true" : "");
    else
        length = snprintf(body, sizeof(body), "{\"%s\":%" PRId64 ",\"provider\":\"%s\"%s}",
            field, command.number, ProviderName(command.origin), command.idle ? ",\"idle\":true" : "");
    if (length < 0 || (size_t)length >= sizeof(body))
        return false;
    NetworkHttpsPayload_t payload = {
        .content_type = "application/json", .data = body, .data_size = (size_t)length, .retry_connect = true
    };
#ifdef PETBOX_AUDIO_DIAG
    int64_t request_at = esp_timer_get_time();
    ESP_LOGI("music_latency", "t_us=%" PRId64 " event=play_post_start provider=%s", request_at,
        ProviderName(command.origin));
#endif
    NetworkHttpsResult_t network = NetworkHttps_SendAuth(url, false, auth, &payload, reply, sizeof(reply), &received,
        &status);
    if (network != NETWORK_HTTPS_OK || status != 202) {
#ifdef PETBOX_AUDIO_DIAG
        ESP_LOGI("music_latency", "t_us=%" PRId64 " event=play_post_fail provider=%s elapsed_us=%" PRId64
            " https=%d http=%d", esp_timer_get_time(), ProviderName(command.origin), esp_timer_get_time() - request_at,
            network, status);
#endif
        return false;
    }
    cJSON *root = cJSON_ParseWithOpts(reply, NULL, true);
    *ticket = 0;
    TrackNumber(cJSON_GetObjectItemCaseSensitive(root, "command"), UINT32_MAX, ticket);
    cJSON_Delete(root);
#ifdef PETBOX_AUDIO_DIAG
    ESP_LOGI("music_latency", "t_us=%" PRId64 " event=play_post_ready provider=%s elapsed_us=%" PRId64,
        esp_timer_get_time(), ProviderName(command.origin), esp_timer_get_time() - request_at);
#endif
    return true;
}

/* Индекс продолжения относится к выбранному плейлисту, шаг сервера зациклен. */
static HostedMusicStatus_t FindQueueNext(const MusicSettings_t *settings, const NetworkHttpsAuth_t *auth,
    HostedMusicCommand_t *command, uint64_t revision)
{
    if (command->revision != revision)
        return HOSTED_MUSIC_QUEUE_END;
    HostedMusicTracks_t current = { .origin = command->origin, .playlist = command->playlist,
        .page.first = 1 };
    if (ReadTrackPage(settings, auth, &current, true, false) != HOSTED_TRACKS_READY)
        return HOSTED_MUSIC_FAILED;
    if (!current.page.total ||
        command->origin != atomic_load(&selected_origin))
        return HOSTED_MUSIC_QUEUE_END;
    command->kind = HOSTED_PLAY_INDEX;
    command->idle = !current.selected || current.selected >= current.page.total;
    command->number = command->idle ? 1 : current.selected + 1;
    return HOSTED_MUSIC_PENDING;
}

static HostedMusicStatus_t CommandStatus(const MusicSettings_t *settings, const NetworkHttpsAuth_t *auth, unsigned ticket)
{
    char url[URL_BYTES + 24]; // Адрес проверки команды по позиции байта
    snprintf(url, sizeof(url), "%.*s/device/play?command=%u", (int)PortalRootLength(settings), settings->url, ticket);
    size_t received;
    int status;
    NetworkHttpsResult_t network = NetworkHttps_GetAuth(url, auth, settings->response, RESPONSE_BYTES, &received, &status);
    if (network == NETWORK_HTTPS_HTTP_ERROR && status == 404)
        return HOSTED_MUSIC_FAILED;
    if (network != NETWORK_HTTPS_OK)
        return HOSTED_MUSIC_PENDING;
    cJSON *reply = status == 200 ? cJSON_ParseWithOpts(settings->response, NULL, true) : NULL;
    const cJSON *state = cJSON_GetObjectItemCaseSensitive(reply, "state");
    HostedMusicStatus_t result = HOSTED_MUSIC_PENDING;
    if (cJSON_IsString(state) && !strcmp(state->valuestring, "error")) {
        const cJSON *reason = cJSON_GetObjectItemCaseSensitive(reply, "error");
        bool unavailable = cJSON_IsString(reason) && (!strcmp(reason->valuestring, "yandex_track_unavailable") ||
            !strcmp(reason->valuestring, "full_mp3_not_available") || !strcmp(reason->valuestring, "track_not_found"));
        result = unavailable ? HOSTED_MUSIC_TRACK_UNAVAILABLE : HOSTED_MUSIC_FAILED;
    }
    cJSON_Delete(reply);
    return result;
}

/* Неудачный ответ сохраняет прежний снимок аккаунтов. */
static bool FetchAccounts(const MusicSettings_t *settings, const NetworkHttpsAuth_t *auth, MusicOrigin_t selected_origin_now)
{
    size_t length = PortalRootLength(settings);
    if (!length)
        return false;
    char url[URL_BYTES]; // Адрес состояния аккаунтов по позиции байта
    snprintf(url, sizeof(url), "%.*s/device/providers", (int)length, settings->url);
    size_t received;
    int status;
    if (NetworkHttps_GetAuthCancelable(url, auth, settings->response, RESPONSE_BYTES, &received, &status,
        TRACK_FOREGROUND_TIMEOUT_MS, CancelMusicPoll, &selected_origin_now) != NETWORK_HTTPS_OK ||
        status != 200)
        return false;
    cJSON *root = cJSON_ParseWithOpts(settings->response, NULL, true);
    unsigned mask = 0; // Биты состояния для каждого сервиса
    for (MusicOrigin_t origin = MUSIC_ORIGIN_YANDEX; origin < MUSIC_ORIGIN_COUNT; ++origin) {
        const cJSON *account = cJSON_GetObjectItemCaseSensitive(root, ProviderName(origin));
        if (cJSON_IsBool(account))
            mask |= (1u << (origin + MUSIC_ORIGIN_COUNT)) | (cJSON_IsTrue(account) ? 1u << origin : 0);
    }
    cJSON_Delete(root);
    if (!mask)
        return false;
    unsigned previous = atomic_exchange(&accounts, mask);
    MusicOrigin_t selected = atomic_load(&selected_origin);
    if ((previous & (1u << (selected + MUSIC_ORIGIN_COUNT))) &&
        ((previous ^ mask) & (1u << selected)))
        atomic_fetch_add(&catalog_epoch, 1);
    return true;
}

/* Код рисуется на устройстве только для ожидающего HTTPS-входа. */
static unsigned ParseLogin(const char *body, HostedMusicLogin_t *login)
{
    unsigned seconds = 0;
    cJSON *root = cJSON_ParseWithOpts(body, NULL, true);
    const cJSON *state = cJSON_GetObjectItemCaseSensitive(root, "state");
    const char *name = cJSON_IsString(state) ? state->valuestring : "";
    if (!strcmp(name, "connected")) {
        login->status = HOSTED_LOGIN_CONNECTED;
    } else if (!strcmp(name, "loading")) {
        login->status = HOSTED_LOGIN_LOADING;
    } else if (!strcmp(name, "disconnected")) {
        login->status = HOSTED_LOGIN_DISCONNECTED;
    } else if (!strcmp(name, "expired")) {
        login->status = HOSTED_LOGIN_EXPIRED;
    } else if (!strcmp(name, "unavailable")) {
        login->status = HOSTED_LOGIN_UNAVAILABLE;
    } else if (!strcmp(name, "code_required") || !strcmp(name, "code_submitted")) {
        const cJSON *expiry = cJSON_GetObjectItemCaseSensitive(root, "expires_in");
        double remaining = cJSON_IsNumber(expiry) ? expiry->valuedouble : 0;
        if (remaining >= 1 && remaining <= LOGIN_MAX_SECONDS && remaining == (unsigned)remaining) {
            seconds = (unsigned)remaining;
            if (!strcmp(name, "code_submitted"))
                login->status = HOSTED_LOGIN_CODE_SUBMITTING;
            else if (cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(root, "incorrect_code")))
                login->status = HOSTED_LOGIN_CODE_WRONG;
            else
                login->status = HOSTED_LOGIN_CODE_REQUIRED;
        }
    } else if (!strcmp(name, "pending")) {
        const cJSON *url = cJSON_GetObjectItemCaseSensitive(root, "verification_url");
        const cJSON *code = cJSON_GetObjectItemCaseSensitive(root, "user_code");
        const cJSON *expiry = cJSON_GetObjectItemCaseSensitive(root, "expires_in");
        double remaining = cJSON_IsNumber(expiry) ? expiry->valuedouble : 0;
        if (cJSON_IsNumber(expiry) && remaining == 0) {
            login->status = HOSTED_LOGIN_EXPIRED;
        } else if (cJSON_IsString(url) && !strncmp(url->valuestring, "https://", 8) &&
            strlen(url->valuestring) < sizeof(login->url) && RadioStream_ValidUrl(url->valuestring) &&
            cJSON_IsString(code) && strlen(code->valuestring) < sizeof(login->code) &&
            strspn(code->valuestring, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789- ") ==
                strlen(code->valuestring) &&
            remaining >= 1 && remaining <= LOGIN_MAX_SECONDS && remaining == (unsigned)remaining) {
            strlcpy(login->url, url->valuestring, sizeof(login->url));
            strlcpy(login->code, code->valuestring, sizeof(login->code));
            seconds = (unsigned)remaining;
            login->status = HOSTED_LOGIN_WAITING;
        }
    }
    cJSON_Delete(root);
    return seconds;
}

static bool LoginCanceled(void *context)
{
    const unsigned *request = context;
    return *request != atomic_load(&login_request);
}

static bool LoginCodeStep(HostedMusicLoginStatus_t status)
{
    return status == HOSTED_LOGIN_CODE_REQUIRED || status == HOSTED_LOGIN_CODE_WRONG ||
        status == HOSTED_LOGIN_CODE_SUBMITTING;
}

static void PollLogin(const MusicSettings_t *settings, const NetworkHttpsAuth_t *auth, HostedMusicLoginPoll_t *poll)
{
    unsigned request = atomic_load(&login_request);
    bool changed = request != poll->request;
    if (changed)
        *poll = (HostedMusicLoginPoll_t){ .request = request };
    MusicOrigin_t origin = request & LOGIN_ORIGIN_MASK;
    bool disconnect = (request & LOGIN_DISCONNECT) != 0;
    bool cancel = (request & LOGIN_CANCEL) != 0;
    int64_t now = esp_timer_get_time();
    if (origin == MUSIC_ORIGIN_LOCAL || (!changed && (!poll->next_at || now < poll->next_at)))
        return;
    bool start = changed || poll->retry_start;
    bool submit = start && (request & LOGIN_SUBMIT);
    poll->retry_start = false;

    HostedMusicLogin_t login = { .request = request, .status = HOSTED_LOGIN_FAILED };
    if (!start && now >= poll->expires_at) {
        login.status = HOSTED_LOGIN_EXPIRED;
    } else {
        char url[URL_BYTES + 32]; // Адрес запуска или опроса входа по позиции байта
        char body[COMMAND_BODY_BYTES]; // Поставщик и при необходимости цифровой код
        const char *endpoint = cancel ? "logincancel" : disconnect ? "disconnect" : submit ? "logincode" : "login";
        int length = snprintf(url, sizeof(url), "%.*s/device/%s%s%s", (int)PortalRootLength(settings),
            settings->url, endpoint, start ? "" : "?provider=",
            start ? "" : ProviderName(origin));
        unsigned value = submit ? atomic_exchange(&login_code_value, 0) : 0;
        if (submit && !value)
            return;
        int body_length = submit ? snprintf(body, sizeof(body), "{\"provider\":\"vk\",\"code\":\"%06u\"}", value - 1) :
            snprintf(body, sizeof(body), "{\"provider\":\"%s\"}", ProviderName(origin));
        NetworkHttpsPayload_t payload = {
            .content_type = "application/json", .data = body, .data_size = (size_t)body_length,
            .canceled = LoginCanceled, .context = &request, .response_wait_ms = LOGIN_RESPONSE_MS
        };
        size_t received;
        int status = 0;
        if (length <= 0 || (size_t)length >= sizeof(url))
            return;
        NetworkHttpsResult_t network = start ?
            NetworkHttps_SendAuth(url, false, auth, &payload, settings->response, RESPONSE_BYTES, &received, &status) :
            NetworkHttps_GetAuth(url, auth, settings->response, RESPONSE_BYTES, &received, &status);
        if (submit)
            explicit_bzero(body, sizeof(body));
        now = esp_timer_get_time();
        if (cancel || request != atomic_load(&login_request))
            return;
        if (network == NETWORK_HTTPS_OK && status == 200 && strlen(settings->response) == received) {
            unsigned seconds = ParseLogin(settings->response, &login);
            if (seconds || login.status == HOSTED_LOGIN_LOADING) {
                bool code_window = LoginCodeStep(login.status);
                int64_t expiry = now + (seconds ? seconds : LOGIN_PREPARE_SECONDS) * 1000000LL;
                if (start || (seconds && (!poll->qr_ready || code_window != poll->code_window ||
                        expiry < poll->expires_at)))
                    poll->expires_at = expiry;
                if (seconds)
                    poll->code_window = code_window;
                poll->qr_ready |= seconds != 0;
                poll->next_at = now + LOGIN_POLL_MS * 1000LL;
                if (poll->expires_at < poll->next_at)
                    poll->next_at = poll->expires_at;
            }
        } else if (start && origin == MUSIC_ORIGIN_YANDEX && !disconnect && !submit && !poll->retried_start &&
            (network == NETWORK_HTTPS_TIMEOUT || network == NETWORK_HTTPS_TRANSPORT_ERROR ||
                network == NETWORK_HTTPS_OFFLINE)) {
            // Повторный запуск Яндекс возвращает тот же код, если сервер успел его выдать.
            login.status = HOSTED_LOGIN_LOADING;
            poll->retry_start = true;
            poll->retried_start = true;
            poll->next_at = now + ACTIVE_RETRY_MS * 1000LL;
        } else if (submit && (network != NETWORK_HTTPS_HTTP_ERROR || status == 409 || status >= 500)) {
            // Повторный опрос показывает результат, даже если ответ на отправку потерян.
            login.status = HOSTED_LOGIN_CODE_SUBMITTING;
            poll->expires_at = now + LOGIN_PREPARE_SECONDS * 1000000LL;
            poll->next_at = now + LOGIN_POLL_MS * 1000LL;
        } else if (network == NETWORK_HTTPS_HTTP_ERROR && (status == 404 || status == 405)) {
            login.status = HOSTED_LOGIN_UNAVAILABLE;
        } else if (!start && now < poll->expires_at && (network != NETWORK_HTTPS_HTTP_ERROR || status >= 500)) {
            // Сбой связи после выдачи QR сохраняет экран и допускает повтор опроса.
            poll->next_at = now + LOGIN_POLL_MS * 1000LL;
            return;
        }
    }
    if (login.status != HOSTED_LOGIN_WAITING && login.status != HOSTED_LOGIN_LOADING &&
        !LoginCodeStep(login.status))
        poll->next_at = 0;
    if (login.status == HOSTED_LOGIN_CONNECTED)
        atomic_fetch_or(&accounts, (1u << origin) | (1u << (origin + MUSIC_ORIGIN_COUNT)));
    else if (login.status == HOSTED_LOGIN_DISCONNECTED) {
        atomic_fetch_and(&accounts, ~(1u << origin));
        atomic_fetch_or(&accounts, 1u << (origin + MUSIC_ORIGIN_COUNT));
    }
    if ((login.status == HOSTED_LOGIN_CONNECTED || login.status == HOSTED_LOGIN_DISCONNECTED) &&
        origin == atomic_load(&selected_origin))
        atomic_fetch_add(&catalog_epoch, 1);
    xQueueOverwrite(login_snapshot, &login);
}

static NetworkHttpsResult_t ReadSelection(const char *url, const NetworkHttpsAuth_t *auth, char *body,
    size_t *received, int *status, MusicOrigin_t origin, bool awaiting_play)
{
    if (awaiting_play)
        return NetworkHttps_GetAuth(url, auth, body, RESPONSE_BYTES, received, status);
    return NetworkHttps_GetAuthCancelable(url, auth, body, RESPONSE_BYTES, received, status,
        TRACK_FOREGROUND_TIMEOUT_MS, CancelMusicPoll, &origin);
}

/* Команда попадает в аудиозадачу до обращения за обложкой. */
static NetworkHttpsResult_t PollSelection(const MusicSettings_t *settings, const NetworkHttpsAuth_t *auth,
    uint64_t *after, uint64_t *live_revision, uint64_t covers[MUSIC_ORIGIN_COUNT], MusicOrigin_t origin,
    bool awaiting_play, bool *restoring)
{
    char url[URL_BYTES + 56]; // Адрес опроса выбора по позиции байта
    char *body = settings->response;
    size_t received;
    int status;
    snprintf(url, sizeof(url), "%s?after=%" PRIu64 "&provider=%s%s", settings->url, *after, ProviderName(origin),
        awaiting_play ? "&pending=1" : "");
#ifdef PETBOX_AUDIO_DIAG
    bool trace_poll = *restoring || awaiting_play || !atomic_load(&startup_ready);
    int64_t request_at = esp_timer_get_time();
    if (trace_poll)
        ESP_LOGI("music_latency", "t_us=%" PRId64 " event=selection_poll_start provider=%s restoring=%u active=%u",
            request_at, ProviderName(origin), (unsigned)*restoring, (unsigned)awaiting_play);
#endif
    NetworkHttpsResult_t result = ReadSelection(url, auth, body, &received, &status, origin, awaiting_play);
    if (result == NETWORK_HTTPS_HTTP_ERROR && status == 400 && awaiting_play) {
        snprintf(url, sizeof(url), "%s?after=%" PRIu64 "&provider=%s", settings->url, *after, ProviderName(origin));
        result = ReadSelection(url, auth, body, &received, &status, origin, awaiting_play);
    }
    if (result == NETWORK_HTTPS_HTTP_ERROR && status == 400 && origin != MUSIC_ORIGIN_VK) {
        snprintf(url, sizeof(url), "%s?after=%" PRIu64, settings->url, *after);
        result = ReadSelection(url, auth, body, &received, &status, origin, awaiting_play);
    }
#ifdef PETBOX_AUDIO_DIAG
    if (trace_poll)
        ESP_LOGI("music_latency", "t_us=%" PRId64 " event=selection_poll_done provider=%s restoring=%u active=%u"
            " elapsed_us=%" PRId64 " https=%d http=%d", esp_timer_get_time(), ProviderName(origin),
            (unsigned)*restoring, (unsigned)awaiting_play, esp_timer_get_time() - request_at, result, status);
#endif
    if (result != NETWORK_HTTPS_OK || origin != atomic_load(&selected_origin))
        return result;
    if (status == 204)
        *restoring = false;
    if (status == 200 && strlen(body) == received) {
        HostedMusicSelection_t selection;
        uint64_t received_revision = *after;
        if (ParseSelection(body, &received_revision, &selection) &&
            (origin == MUSIC_ORIGIN_LOCAL || origin == selection.origin) &&
            (!selection.remembered || !awaiting_play || selection.queue_reset) && (!selection.failed || awaiting_play)) {
#ifdef PETBOX_AUDIO_DIAG
            if (received_revision != *after)
                ESP_LOGI("music_latency", "t_us=%" PRId64 " event=selection_ready provider=%s prepared=%u failed=%u",
                    esp_timer_get_time(), ProviderName(origin), (unsigned)selection.prepared, (unsigned)selection.failed);
#endif
            bool metadata_only = *restoring && !awaiting_play && !selection.failed && !selection.prepared &&
                selection.origin != MUSIC_ORIGIN_LOCAL;
            *after = received_revision;
            *restoring = false;
            if (!selection.remembered || selection.queue_reset) {
                if (!metadata_only && received_revision <= *live_revision)
                    return result;
                if (received_revision > *live_revision)
                    *live_revision = received_revision;
                if (metadata_only) {
                    selection.remembered = true;
                    selection.url[0] = 0;
                }
            }
            // Частный корень действует только для того же HTTPS-сервера и порта.
            size_t origin = 8 + strcspn(settings->url + 8, "/");
            bool same_origin = selection.url[0] && !strncmp(selection.url, settings->url, origin) &&
                selection.url[origin] == '/';
            selection.ca_pem = same_origin ? settings->ca : NULL;
            xQueueOverwrite(selections, &selection);
            covers[selection.origin] = selection.cover_revision;
            QueueCover(selection.origin, selection.cover_revision);
        }
    }
    return result;
}

/* Очередь будит владельца между опросами. Принятая команда ускоряет опрос выбора. */
static void PollMusic(void *argument)
{
    const MusicSettings_t *settings = argument;
    NetworkHttpsSession_t session = {0}; // TLS клиента принадлежит этой сетевой задаче
    const NetworkHttpsAuth_t auth = { .username = "petbox", .password = settings->key, .ca_pem = settings->ca,
        .session = &session };
    uint64_t revisions[MUSIC_ORIGIN_COUNT] = {0}; // Последняя команда по источнику
    uint64_t covers[MUSIC_ORIGIN_COUNT] = {0}; // Последняя обложка по источнику
    uint64_t live_revision = 0; // Прежняя команда воспроизведения не повторяется при смене источника
    int64_t poll_at = 0, active_until = 0, accounts_at = 0; // Сроки опроса, мкс
    int64_t status_at = 0; // Срок следующей проверки ошибки команды, мкс
    int64_t startup_until = esp_timer_get_time() + STARTUP_NETWORK_WAIT_MS * 1000LL; // Предел ускоренного опроса, мкс
    unsigned ticket = 0; // Номер принятой сервером команды
    MusicOrigin_t last_origin = MUSIC_ORIGIN_COUNT;
    unsigned prefetch_epoch = atomic_load(&catalog_epoch); // Редакция попытки предварительного чтения
    bool prefetched = false;
    bool restoring = true; // Первый снимок сервиса содержит выбранный трек без пуска
    HostedMusicLoginPoll_t login = {0}; // Сроки и поколение отдельного сеанса входа
    for (;;) {
        HostedMusicCommand_t command;
        // Пока сервер готовит принятую команду, запрос страницы ждёт результата выбора.
        bool defer_page = active_until && atomic_load(&selected_origin) == last_origin && commands &&
            xQueuePeek(commands, &command, 0) == pdTRUE && command.kind == HOSTED_TRACKS;
        // Смена источника предшествует постановке команды. Снимок после приёма видит новый источник.
        bool queued = !defer_page && commands && xQueueReceive(commands, &command, 0) == pdTRUE;
        MusicOrigin_t origin = atomic_load(&selected_origin);
        unsigned epoch = atomic_load(&catalog_epoch);
        if (epoch != prefetch_epoch) {
            prefetch_epoch = epoch;
            prefetched = false;
        }
        if (origin != last_origin) {
            active_until = 0;
            ticket = 0;
            accounts_at = poll_at = 0;
            last_origin = origin;
            restoring = true;
            prefetched = false;
            QueueCover(origin, covers[origin]);
        }
        uint64_t *after = &revisions[origin];
        if (queued && command.origin == origin) {
            if (command.kind == HOSTED_TRACKS) {
                if (command.catalog_epoch == epoch) {
                    HostedMusicTracks_t current;
                    bool cached = xQueuePeek(tracks, &current, 0) == pdTRUE &&
                        SameTrackPage(&current, origin, epoch, command.number, command.playlist) && FreshTrackPage(&current);
                    HostedTracksStatus_t fetched = HOSTED_TRACKS_READY;
                    if (cached) {
                        current.request_id = command.request_id;
                        xQueueOverwrite(tracks, &current);
                    } else
                        fetched = FetchTracks(settings, &auth, command.number, origin,
                            command.playlist, command.request_id, epoch, false);
                    // Отменённая видимая страница сохраняет запрос за принятой командой Play.
                    if (fetched == HOSTED_TRACKS_PENDING && !cached && command.request_id &&
                        command.request_id == atomic_load(&last_tracks_request) && origin == atomic_load(&selected_origin) &&
                        epoch == atomic_load(&catalog_epoch) && atomic_load(&status_snapshot) == HOSTED_MUSIC_PENDING)
                        xQueueSend(commands, &command, 0);
                }
            } else {
                startup_play_requested = true;
                HostedMusicStatus_t status = command.kind == HOSTED_PLAY_ADVANCE ?
                    FindQueueNext(settings, &auth, &command, live_revision) : HOSTED_MUSIC_PENDING;
                if (status == HOSTED_MUSIC_PENDING && PlayTrack(settings, &auth, command, &ticket)) {
                    poll_at = status_at = 0;
                    active_until = esp_timer_get_time() + ACTIVE_WAIT_MS * 1000LL;
                } else if (origin == atomic_load(&selected_origin))
                    atomic_store(&status_snapshot, status == HOSTED_MUSIC_PENDING ? HOSTED_MUSIC_FAILED : status);
            }
        }
        if (!active_until && uxQueueMessagesWaiting(commands))
            continue;
        if (login_snapshot)
            PollLogin(settings, &auth, &login);
        if (esp_timer_get_time() >= poll_at) {
            uint64_t previous = live_revision;
            NetworkHttpsResult_t result = PollSelection(settings, &auth, after, &live_revision, covers, origin,
                active_until != 0, &restoring);
            if (live_revision != previous && active_until) {
                HostedMusicTracks_t current;
                active_until = 0;
                if (origin == atomic_load(&selected_origin))
                    atomic_store(&status_snapshot, HOSTED_MUSIC_IDLE);
                if (tracks && xQueuePeek(tracks, &current, 0) == pdTRUE && current.origin == origin &&
                    current.catalog_epoch == epoch && current.status == HOSTED_TRACKS_READY && !uxQueueMessagesWaiting(commands))
                    FetchTracks(settings, &auth, current.page.first, origin, current.playlist, current.request_id, epoch, true);
            } else if (active_until) {
                int64_t now = esp_timer_get_time();
                HostedMusicStatus_t status = now >= active_until ? HOSTED_MUSIC_FAILED : HOSTED_MUSIC_PENDING;
                if (status == HOSTED_MUSIC_PENDING && ticket && now >= status_at) {
                    status = CommandStatus(settings, &auth, ticket);
                    status_at = esp_timer_get_time() + COMMAND_STATUS_MS * 1000LL;
                }
                if (status != HOSTED_MUSIC_PENDING) {
                    active_until = 0;
                    if (origin == atomic_load(&selected_origin))
                        atomic_store(&status_snapshot, status);
                }
            }
            int64_t now = esp_timer_get_time();
            if (!active_until && result == NETWORK_HTTPS_OK && now >= accounts_at && !uxQueueMessagesWaiting(commands)) {
                // После сбоя опрос аккаунтов повторяется вместе со следующим опросом выбора.
#ifdef PETBOX_AUDIO_DIAG
                bool trace_accounts = !atomic_load(&startup_ready);
                int64_t accounts_at_start = esp_timer_get_time();
                if (trace_accounts)
                    ESP_LOGI("music_latency", "t_us=%" PRId64 " event=accounts_read_start provider=%s",
                        accounts_at_start, ProviderName(origin));
#endif
                bool updated = FetchAccounts(settings, &auth, origin);
#ifdef PETBOX_AUDIO_DIAG
                if (trace_accounts)
                    ESP_LOGI("music_latency", "t_us=%" PRId64 " event=accounts_read_done provider=%s result=%u"
                        " elapsed_us=%" PRId64, esp_timer_get_time(), ProviderName(origin), (unsigned)updated,
                        esp_timer_get_time() - accounts_at_start);
#endif
                accounts_at = esp_timer_get_time() + (updated ? ACCOUNTS_POLL_MS : POLL_MS) * 1000LL;
                if (updated && !restoring && origin == atomic_load(&selected_origin)) {
                    epoch = atomic_load(&catalog_epoch);
                    if (epoch != prefetch_epoch) {
                        prefetch_epoch = epoch;
                        prefetched = false;
                    }
                    if (!prefetched && tracks && origin != MUSIC_ORIGIN_LOCAL && !uxQueueMessagesWaiting(commands)) {
                        bool connected;
                        HostedMusicTracks_t current;
                        if (HostedMusic_Account(origin, &connected) && connected) {
                            prefetched = xQueuePeek(tracks, &current, 0) == pdTRUE &&
                                current.origin == origin && current.catalog_epoch == epoch && FreshTrackPage(&current);
                            if (!prefetched) {
                                HostedTracksStatus_t preload = FetchTracks(settings, &auth, 1, origin, 0, 0, epoch, false);
                                prefetched = preload == HOSTED_TRACKS_READY;
                                // После неудачного первого прогрева ближайший фоновый опрос повторяет попытку.
                                if (!prefetched && !atomic_load(&startup_ready))
                                    accounts_at = esp_timer_get_time() + POLL_MS * 1000LL;
                                // Готовый выбор получает прежний маршрут, пока экран ещё показывает подготовку.
                                if (prefetched && xQueuePeek(tracks, &current, 0) == pdTRUE && current.prepared &&
                                    current.origin == origin && current.catalog_epoch == epoch &&
                                    !uxQueueMessagesWaiting(commands))
                                    PollSelection(settings, &auth, after, &live_revision, covers, origin, false, &restoring);
                                ESP_LOGI("music", "Startup catalog source=%s status=%u at %u ms", ProviderName(origin),
                                    (unsigned)preload, (unsigned)(esp_timer_get_time() / 1000));
                            }
                        } else
                            prefetched = true;
                    }
                    if (origin == atomic_load(&selected_origin) && epoch == atomic_load(&catalog_epoch) &&
                        !atomic_exchange_explicit(&startup_ready, true, memory_order_acq_rel))
                        ESP_LOGI("music", "Startup metadata ready at %u ms", (unsigned)(esp_timer_get_time() / 1000));
                }
            }
            bool ready = result == NETWORK_HTTPS_OK || result == NETWORK_HTTPS_OFFLINE ||
                result == NETWORK_HTTPS_CLOCK_UNAVAILABLE || result == NETWORK_HTTPS_CANCELED;
            unsigned interval = now < active_until ? (ready ? ACTIVE_POLL_MS : ACTIVE_RETRY_MS) :
                (ready ? POLL_MS : RETRY_MS);
            if (!active_until && now < startup_until &&
                (result == NETWORK_HTTPS_OFFLINE || result == NETWORK_HTTPS_CLOCK_UNAVAILABLE))
                interval = STARTUP_NETWORK_POLL_MS;
            poll_at = now + interval * 1000LL;
        }
        int64_t wake_at = login.next_at && login.next_at < poll_at ? login.next_at : poll_at;
        int64_t remaining = wake_at - esp_timer_get_time();
        if (remaining > 0 && (!commands || !uxQueueMessagesWaiting(commands) || active_until)) {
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
        login_snapshot = xQueueCreateWithCaps(1, sizeof(HostedMusicLogin_t), caps);
    }
    cover_lock = xSemaphoreCreateMutex();
    if (cover_lock && commands)
        cover_requests = xQueueCreateWithCaps(1, sizeof(HostedCoverRequest_t), caps);
    if (selections && xTaskCreateWithCaps(PollMusic, "host_music", 12288, settings, 3, &music_task, caps) == pdPASS) {
        if (cover_requests)
            xTaskCreateWithCaps(CoverTask, "music_cover", 12288, settings, 2, NULL, caps);
        atomic_store(&active_settings, settings);
        return true;
    }
    if (selections)
        vQueueDeleteWithCaps(selections);
    if (commands)
        vQueueDeleteWithCaps(commands);
    if (tracks)
        vQueueDeleteWithCaps(tracks);
    if (cover_requests)
        vQueueDeleteWithCaps(cover_requests);
    if (login_snapshot)
        vQueueDeleteWithCaps(login_snapshot);
    if (cover_lock)
        vSemaphoreDelete(cover_lock);
    cover_lock = NULL;
    selections = commands = tracks = cover_requests = NULL;
    login_snapshot = NULL;
    heap_caps_free(settings);
    return false;
}

/* Профиль опубликован после запуска задач портала. */
bool HostedMusic_Configured(void)
{
    return atomic_load(&active_settings) != NULL;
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

static bool SendCommand(HostedMusicCommand_t command)
{
    MusicOrigin_t origin = atomic_load(&selected_origin);
    if ((command.kind == HOSTED_PLAY_ADVANCE || command.kind == HOSTED_PLAY_FOUND) && command.origin != origin)
        return false;
    command.origin = origin;
    if (!atomic_load(&active_settings) || !commands || command.origin == MUSIC_ORIGIN_LOCAL)
        return false;
    if (command.kind != HOSTED_TRACKS) {
        unsigned previous = atomic_load(&status_snapshot);
        if (previous == HOSTED_MUSIC_PENDING ||
            !atomic_compare_exchange_strong(&status_snapshot, &previous, HOSTED_MUSIC_PENDING))
            return false;
    }
    BaseType_t queued = command.kind == HOSTED_TRACKS ? xQueueSend(commands, &command, 0) :
        xQueueSendToFront(commands, &command, 0);
    if (queued != pdTRUE) {
        if (command.kind != HOSTED_TRACKS)
            atomic_store(&status_snapshot, HOSTED_MUSIC_FAILED);
        return false;
    }
    xTaskNotifyGive(music_task);
    return true;
}

bool HostedMusic_RequestTracks(unsigned first, unsigned playlist, uint32_t *request_id)
{
    if (!request_id || !first || first > HOSTED_MUSIC_TRACK_LIMIT || playlist > HOSTED_MUSIC_PLAYLISTS || !tracks)
        return false;
    uint32_t id = atomic_fetch_add(&last_tracks_request, 1) + 1;
    if (!id)
        id = atomic_fetch_add(&last_tracks_request, 1) + 1;
    unsigned epoch = atomic_load(&catalog_epoch);
    if (!SendCommand((HostedMusicCommand_t){ .kind = HOSTED_TRACKS, .number = first, .playlist = playlist,
        .request_id = id, .catalog_epoch = epoch }))
        return false;
    atomic_store(&last_tracks_epoch, epoch);
    atomic_store(&last_tracks_first, first);
    atomic_store(&last_tracks_playlist, playlist);
    *request_id = id;
    return true;
}

bool HostedMusic_PlayIndex(unsigned index, unsigned playlist)
{
    return index >= 1 && index <= HOSTED_MUSIC_TRACK_LIMIT && playlist <= HOSTED_MUSIC_TRACK_LIMIT &&
        SendCommand((HostedMusicCommand_t){ .kind = HOSTED_PLAY_INDEX, .number = index, .playlist = playlist });
}

bool HostedMusic_PlayFound(MusicOrigin_t origin, const char *ticket)
{
    size_t length = strspn(ticket, "0123456789abcdef");
    if (length != MUSIC_TICKET_BYTES - 1 || ticket[length])
        return false;
    HostedMusicCommand_t command = { .kind = HOSTED_PLAY_FOUND, .origin = origin };
    memcpy(command.found, ticket, sizeof(command.found));
    return SendCommand(command);
}

bool HostedMusic_Step(int step)
{
    return step >= -1 && step <= 1 && SendCommand((HostedMusicCommand_t){ .kind = HOSTED_PLAY_STEP, .number = step });
}

bool HostedMusic_Advance(const HostedMusicSelection_t *current)
{
    return current->revision && current->playlist <= HOSTED_MUSIC_TRACK_LIMIT &&
        SendCommand((HostedMusicCommand_t){ .kind = HOSTED_PLAY_ADVANCE, .origin = current->origin,
            .playlist = current->playlist, .revision = current->revision });
}

bool HostedMusic_Seek(uint32_t seconds)
{
    return SendCommand((HostedMusicCommand_t){ .kind = HOSTED_PLAY_SEEK, .number = seconds });
}

bool HostedMusic_Shuffle(void)
{
    return SendCommand((HostedMusicCommand_t){ .kind = HOSTED_SHUFFLE });
}

HostedTracksStatus_t HostedMusic_CopyTracks(AudioTrackPage_t *page, unsigned *selected, unsigned first,
    unsigned playlist, uint32_t request_id)
{
    HostedMusicTracks_t result;
    unsigned epoch = atomic_load(&catalog_epoch);
    MusicOrigin_t origin = atomic_load(&selected_origin);
    if (!request_id || !page || !selected || !atomic_load(&active_settings) || !tracks)
        return HOSTED_TRACKS_PENDING;
    if (request_id == atomic_load(&last_tracks_request) && atomic_load(&last_tracks_epoch) != epoch)
        return HOSTED_TRACKS_FAILED;
    if (xQueuePeek(tracks, &result, 0) != pdTRUE ||
        !SameTrackPage(&result, origin, epoch, first, playlist) || origin != atomic_load(&selected_origin) ||
        epoch != atomic_load(&catalog_epoch))
        return HOSTED_TRACKS_PENDING;
    // Предварительная или предыдущая страница годится для нового запроса до конца срока, пока сетевой владелец обновляет её.
    if (result.request_id != request_id && (request_id != atomic_load(&last_tracks_request) ||
        first != atomic_load(&last_tracks_first) || playlist != atomic_load(&last_tracks_playlist) || !FreshTrackPage(&result)))
        return HOSTED_TRACKS_PENDING;
    if (result.status == HOSTED_TRACKS_READY) {
        *page = result.page;
        *selected = result.selected;
    }
    return result.status;
}

void HostedMusic_SetOrigin(MusicOrigin_t origin)
{
    if ((unsigned)origin >= MUSIC_ORIGIN_COUNT || atomic_exchange(&selected_origin, origin) == origin)
        return;
    atomic_fetch_add(&catalog_epoch, 1);
    atomic_store(&status_snapshot, HOSTED_MUSIC_IDLE);
    if (atomic_load(&active_settings))
        xTaskNotifyGive(music_task);
}

HostedMusicStatus_t HostedMusic_Status(void)
{
    return atomic_load(&status_snapshot);
}

bool HostedMusic_StartupReady(void)
{
    return atomic_load_explicit(&startup_ready, memory_order_acquire);
}

bool HostedMusic_Account(MusicOrigin_t origin, bool *connected)
{
    if (!connected || origin <= MUSIC_ORIGIN_LOCAL || origin >= MUSIC_ORIGIN_COUNT)
        return false;
    unsigned mask = atomic_load(&accounts);
    *connected = (mask & (1u << origin)) != 0;
    return (mask & (1u << (origin + MUSIC_ORIGIN_COUNT))) != 0;
}

/* Новый запрос делает предыдущий снимок недоступным до сетевого ответа. */
static void SetLoginRequest(MusicOrigin_t origin, unsigned action)
{
    unsigned next = (atomic_load(&login_request) & ~LOGIN_REQUEST_MASK) + LOGIN_REQUEST_MASK + 1u;
    atomic_store(&login_request, next | origin | action);
    xTaskNotifyGive(music_task);
}

bool HostedMusic_LoginStart(MusicOrigin_t origin)
{
    if (origin <= MUSIC_ORIGIN_LOCAL || origin >= MUSIC_ORIGIN_COUNT || !atomic_load(&active_settings) ||
        !login_snapshot)
        return false;
    SetLoginRequest(origin, 0);
    return true;
}

bool HostedMusic_LoginSubmitCode(const char *code)
{
    if (!code || strlen(code) != 6 || strspn(code, "0123456789") != 6 ||
        (atomic_load(&login_request) & LOGIN_ORIGIN_MASK) != MUSIC_ORIGIN_VK)
        return false;
    HostedMusicLoginStatus_t status = HostedMusic_LoginCopy(NULL, 0, NULL, 0);
    if (status != HOSTED_LOGIN_CODE_REQUIRED && status != HOSTED_LOGIN_CODE_WRONG)
        return false;
    atomic_store(&login_code_value, (unsigned)strtoul(code, NULL, 10) + 1);
    SetLoginRequest(MUSIC_ORIGIN_VK, LOGIN_SUBMIT);
    return true;
}

bool HostedMusic_Disconnect(MusicOrigin_t origin)
{
    if (origin <= MUSIC_ORIGIN_LOCAL || origin >= MUSIC_ORIGIN_COUNT || !atomic_load(&active_settings) ||
        !login_snapshot)
        return false;
    SetLoginRequest(origin, LOGIN_DISCONNECT);
    return true;
}

HostedMusicLoginStatus_t HostedMusic_LoginCopy(char *url, size_t capacity, char *code, size_t code_capacity)
{
    if (url && capacity)
        url[0] = 0;
    if (code && code_capacity)
        code[0] = 0;
    unsigned request = atomic_load(&login_request);
    if (!atomic_load(&active_settings) || !login_snapshot || !(request & LOGIN_ORIGIN_MASK) ||
        (request & LOGIN_CANCEL))
        return HOSTED_LOGIN_IDLE;
    HostedMusicLogin_t login;
    if (xQueuePeek(login_snapshot, &login, 0) != pdTRUE || login.request != request)
        return request & LOGIN_SUBMIT ? HOSTED_LOGIN_CODE_SUBMITTING : HOSTED_LOGIN_LOADING;
    if (login.status == HOSTED_LOGIN_WAITING) {
        if (url && strlen(login.url) < capacity)
            strlcpy(url, login.url, capacity);
        if (code && strlen(login.code) < code_capacity)
            strlcpy(code, login.code, code_capacity);
    }
    return login.status;
}

void HostedMusic_LoginCancel(void)
{
    unsigned request = atomic_load(&login_request);
    if (!atomic_load(&active_settings) || (request & LOGIN_CANCEL))
        return;
    MusicOrigin_t origin = request & LOGIN_ORIGIN_MASK;
    if (origin != MUSIC_ORIGIN_LOCAL) {
        HostedMusicLoginStatus_t status = HostedMusic_LoginCopy(NULL, 0, NULL, 0);
        bool pending_vk = origin == MUSIC_ORIGIN_VK && !(request & LOGIN_DISCONNECT) &&
            (status == HOSTED_LOGIN_LOADING || status == HOSTED_LOGIN_WAITING || LoginCodeStep(status));
        SetLoginRequest(pending_vk ? origin : MUSIC_ORIGIN_LOCAL, pending_vk ? LOGIN_CANCEL : 0);
        atomic_store(&login_code_value, 0);
    }
}
