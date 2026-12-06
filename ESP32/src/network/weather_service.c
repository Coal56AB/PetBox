#include "weather_service.h"
#include "network.h"
#include "network_clock.h"
#include "network_https.h"

#include <string.h>
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "nvs.h"

enum { CACHE_VERSION = 3, CACHE_PREVIOUS = 2, COUNTRY_MARKER = 0xc3, REFRESH_MS = 30 * 60000, RETRY_MS = 2 * 60000 };

typedef struct {
    uint32_t version;          // Версия сохраненного прогноза
    int32_t latitude_cdeg;     // Широта, сотые доли градуса
    int32_t longitude_cdeg;    // Долгота, сотые доли градуса
    int64_t received_utc;      // Получение прогноза, секунды UTC или 0
    WeatherData_t forecast;    // Снимок для названного места
} WeatherCache_t;

typedef struct {
    WeatherCache_t cache;          // Данные прогноза в прежнем размещении
    char place[WEATHER_PLACE_BYTES]; // Байт имени по позиции
    uint8_t country_marker;          // Признак кода страны в конце снимка
    char country[2];                 // Буква кода страны по позиции
} NamedWeatherCache_t;

/* Код занимает прежнее выравнивание, размер снимка для отката сохраняется. */
_Static_assert(sizeof(NamedWeatherCache_t) ==
    (sizeof(WeatherCache_t) + WEATHER_PLACE_BYTES + _Alignof(WeatherCache_t) - 1) /
        _Alignof(WeatherCache_t) * _Alignof(WeatherCache_t), "Weather cache size");

typedef struct {
    bool location;            // Вместе с обновлением выбрано новое место
    int latitude_cdeg;        // Широта, сотые доли градуса
    int longitude_cdeg;       // Долгота, сотые доли градуса
    uint32_t serial;          // Номер команды для подтверждения места
    char place[WEATHER_PLACE_BYTES]; // Байт имени по позиции
    char country[WEATHER_COUNTRY_BYTES]; // Байт кода страны по позиции
} WeatherRequest_t;

static QueueHandle_t requests, snapshots;
static SemaphoreHandle_t submit_lock;
static WeatherStatus_t status;
static bool worker_started;
static uint32_t location_sequence;

static bool CountryLetters(const char *country)
{
    return country[0] >= 'A' && country[0] <= 'Z' && country[1] >= 'A' && country[1] <= 'Z';
}

static void Load(void)
{
    nvs_handle_t handle;
    if (nvs_open("petboxweather", NVS_READONLY, &handle) != ESP_OK)
        return;
    NamedWeatherCache_t data = {0};
    size_t size = sizeof(data);
    esp_err_t read = nvs_get_blob(handle, "forecast", &data, &size);
    nvs_close(handle);
    WeatherCache_t cache = data.cache;
    bool legacy = size == sizeof(cache) && cache.version == 1;
    bool named = size == sizeof(data) && (cache.version == CACHE_VERSION || cache.version == CACHE_PREVIOUS) &&
        memchr(data.place, '\0', sizeof(data.place));
    if (read != ESP_OK || (!legacy && !named) ||
        !WeatherData_ValidLocation(cache.latitude_cdeg, cache.longitude_cdeg))
        return;
    status.latitude_cdeg = cache.latitude_cdeg;
    status.longitude_cdeg = cache.longitude_cdeg;
    status.received_utc = cache.received_utc;
    status.forecast = cache.forecast;
    if (cache.version != CACHE_VERSION)
        status.forecast.apparent_valid = false;
    status.configured = true;
    status.available = cache.received_utc > 0;
    if (named)
        memcpy(status.place, data.place, sizeof(status.place));
    if (named && data.country_marker == COUNTRY_MARKER && CountryLetters(data.country))
        memcpy(status.country, data.country, sizeof(data.country));
}

/* Место и его прогноз сохраняются одним снимком */
static bool Save(void)
{
    nvs_handle_t handle;
    if (nvs_open("petboxweather", NVS_READWRITE, &handle) != ESP_OK)
        return false;
    NamedWeatherCache_t data = {.cache = {
        .version = CACHE_VERSION, .latitude_cdeg = status.latitude_cdeg,
        .longitude_cdeg = status.longitude_cdeg, .received_utc = status.received_utc,
        .forecast = status.forecast
    }};
    memcpy(data.place, status.place, sizeof(data.place));
    if (*status.country) {
        data.country_marker = COUNTRY_MARKER;
        memcpy(data.country, status.country, sizeof(data.country));
    }
    bool ok = nvs_set_blob(handle, "forecast", &data, sizeof(data)) == ESP_OK && nvs_commit(handle) == ESP_OK;
    nvs_close(handle);
    return ok;
}

/* Прежний прогноз остается доступен при недоступности сервиса */
static bool Fetch(void)
{
    char url[WEATHER_URL_CAPACITY];
    if (!WeatherData_Url(url, sizeof(url), status.latitude_cdeg, status.longitude_cdeg))
        return false;
    char *body = heap_caps_malloc(WEATHER_BODY_MAX + 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!body)
        return false;

    size_t received = 0;
    int http_status = 0;
    WeatherData_t parsed;
    bool ok = NetworkHttps_Get(url, body, WEATHER_BODY_MAX + 1, &received, &http_status) == NETWORK_HTTPS_OK &&
        WeatherData_Parse(&parsed, body, received);
    heap_caps_free(body);
    time_t received_at;
    uint32_t serial;
    if (!ok || !NetworkClock_Now(&received_at, &serial))
        return false;
    status.forecast = parsed;
    status.received_utc = received_at;
    status.available = true;
    return Save();
}

/* Фоновый владелец выполняет по одному запросу без участия интерфейса и звука */
static void WeatherTask(void *unused)
{
    int64_t fetch_at = 0;
    for (;;) {
        WeatherRequest_t request;
        if (xQueueReceive(requests, &request, status.configured ? pdMS_TO_TICKS(1000) : portMAX_DELAY) == pdTRUE) {
            if (request.location) {
                bool changed = !status.configured || status.latitude_cdeg != request.latitude_cdeg ||
                    status.longitude_cdeg != request.longitude_cdeg;
                WeatherStatus_t previous = status;
                bool saved = true;
                if (changed || strcmp(status.place, request.place) != 0 || strcmp(status.country, request.country) != 0) {
                    status.configured = true;
                    status.latitude_cdeg = request.latitude_cdeg;
                    status.longitude_cdeg = request.longitude_cdeg;
                    memcpy(status.place, request.place, sizeof(status.place));
                    memcpy(status.country, request.country, sizeof(status.country));
                    if (changed) {
                        status.available = false;
                        status.received_utc = 0;
                        status.forecast = (WeatherData_t){0};
                    }
                    saved = Save();
                }
                if (!saved) {
                    status = previous;
                    status.phase = WEATHER_ERROR;
                }
                status.location_serial = request.serial;
                status.location_saved = saved;
                xQueueOverwrite(snapshots, &status);
                if (!saved)
                    continue;
            }
            fetch_at = 0;
        }
        if (!status.configured)
            continue;

        NetworkStatus_t network;
        Network_Status(&network);
        time_t utc;
        uint32_t serial;
        int64_t now = esp_timer_get_time() / 1000;
        if (network.phase != NETWORK_ONLINE)
            status.phase = WEATHER_OFFLINE;
        else if (!NetworkClock_Now(&utc, &serial))
            status.phase = WEATHER_WAIT_CLOCK;
        else if (now >= fetch_at) {
            status.phase = WEATHER_FETCHING;
            xQueueOverwrite(snapshots, &status);
            bool ok = Fetch();
            status.phase = ok ? WEATHER_READY : WEATHER_ERROR;
            fetch_at = esp_timer_get_time() / 1000 + (ok ? REFRESH_MS : RETRY_MS);
        }
        else if (status.phase == WEATHER_OFFLINE || status.phase == WEATHER_WAIT_CLOCK)
            status.phase = status.available ? WEATHER_READY : WEATHER_ERROR;
        xQueueOverwrite(snapshots, &status);
    }
}

static bool Start(void)
{
    if (!requests || !snapshots)
        return false;
    if (!worker_started)
        worker_started = xTaskCreate(WeatherTask, "weather", 6144, NULL, 3, NULL) == pdPASS;
    return worker_started;
}

bool Weather_Init(void)
{
    requests = xQueueCreate(4, sizeof(WeatherRequest_t));
    snapshots = xQueueCreate(1, sizeof(WeatherStatus_t));
    submit_lock = xSemaphoreCreateMutex();
    if (!requests || !snapshots || !submit_lock) {
        if (requests)
            vQueueDelete(requests);
        if (snapshots)
            vQueueDelete(snapshots);
        if (submit_lock)
            vSemaphoreDelete(submit_lock);
        requests = snapshots = NULL;
        submit_lock = NULL;
        return false;
    }
    Load();
    xQueueOverwrite(snapshots, &status);
    return !status.configured || Start();
}

bool Weather_SetLocation(int latitude_cdeg, int longitude_cdeg, uint32_t *serial)
{
    return Weather_SetNamedLocation(latitude_cdeg, longitude_cdeg, "", "", serial);
}

bool Weather_SetNamedLocation(int latitude_cdeg, int longitude_cdeg, const char *place, const char *country, uint32_t *serial)
{
    if (!WeatherData_ValidLocation(latitude_cdeg, longitude_cdeg) || strlen(place) >= WEATHER_PLACE_BYTES ||
        (*country && (strlen(country) != 2 || !CountryLetters(country))) ||
        !submit_lock || xSemaphoreTake(submit_lock, 0) != pdTRUE)
        return false;
    if (++location_sequence == 0)
        ++location_sequence;
    WeatherRequest_t request = {.location = true, .latitude_cdeg = latitude_cdeg,
        .longitude_cdeg = longitude_cdeg, .serial = location_sequence};
    strlcpy(request.place, place, sizeof(request.place));
    strlcpy(request.country, country, sizeof(request.country));
    bool queued = Start() && xQueueSend(requests, &request, 0) == pdTRUE;
    if (queued)
        *serial = request.serial;
    xSemaphoreGive(submit_lock);
    return queued;
}

bool Weather_Refresh(void)
{
    if (!submit_lock || xSemaphoreTake(submit_lock, 0) != pdTRUE)
        return false;
    WeatherRequest_t request = {0};
    bool queued = Start() && xQueueSend(requests, &request, 0) == pdTRUE;
    xSemaphoreGive(submit_lock);
    return queued;
}

void Weather_Status(WeatherStatus_t *snapshot)
{
    *snapshot = (WeatherStatus_t){0};
    if (snapshots)
        xQueuePeek(snapshots, snapshot, 0);
}
