#include "setup_portal.h"

#include <inttypes.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "app/settings_browser.h"
#include "app/settings_backup.h"
#include "audio/audio.h"
#include "cJSON.h"
#include "esp_app_desc.h"
#include "esp_heap_caps.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lwip/sockets.h"
#include "mbedtls/platform_util.h"
#include "mdns.h"
#include "hosted_music.h"
#include "message_service.h"
#include "network_clock.h"
#include "ota_update.h"
#include "setup_captive_dns.h"
#include "service_profile.h"
#include "sensors/services.h"
#include "weather_places.h"
#include "weather_service.h"

enum { PORTAL_PORT = 80, PORTAL_CONTROL_PORT = 32769 }; // Порты страницы и ее внутреннего сигнала
enum { FORM_BYTES = 340, QUERY_BYTES = 320, BODY_US = 2000000 }; // Буферы в байтах, срок чтения в мкс
extern const char setup_html[] asm("_binary_setup_portal_html_start");

static httpd_handle_t server;
static atomic_bool visible;
static atomic_bool completed; // Пользователь закончил браузерную настройку
static bool browser_ready; // Первый снимок отправлен браузеру в текущем сеансе
static atomic_uint staged_services; // Бит по ServiceProfileKind_t, профиль ждет запуска
static esp_netif_ip_info_t local;
static esp_netif_t *portal_transport;
static char portal_host[NETWORK_SETUP_HOST_BYTES]; // Адрес из заголовка Host
static bool portal_wifi, portal_mdns;
static bool portal_welcome; // Обычный адрес ведет в мастер текущего сеанса

/* Два семейства сокетов lwIP представляют тот же IPv4-адрес. */
static bool SocketIpv4(const struct sockaddr_storage *endpoint, uint32_t *address)
{
    if (endpoint->ss_family == AF_INET) {
        *address = ((const struct sockaddr_in *)endpoint)->sin_addr.s_addr;
        return true;
    }
#if LWIP_IPV6
    const struct in6_addr *ip = &((const struct sockaddr_in6 *)endpoint)->sin6_addr;
    if (endpoint->ss_family == AF_INET6 && IN6_IS_ADDR_V4MAPPED(ip)) {
        memcpy(address, &ip->s6_addr[12], sizeof(*address));
        return true;
    }
#endif
    return false;
}

/* HTTP-сеанс ограничен интерфейсом и подсетью настройки. */
static esp_err_t AcceptLocal(httpd_handle_t instance, int socket)
{
    if (!atomic_load_explicit(&visible, memory_order_acquire))
        return ESP_FAIL;
    struct sockaddr_storage endpoint;
    socklen_t size = sizeof(endpoint);
    uint32_t address;
    if (getsockname(socket, (struct sockaddr *)&endpoint, &size) != 0 ||
        !SocketIpv4(&endpoint, &address) || address != local.ip.addr)
        return ESP_FAIL;
    size = sizeof(endpoint);
    if (getpeername(socket, (struct sockaddr *)&endpoint, &size) != 0 ||
        !SocketIpv4(&endpoint, &address) || ((address ^ local.ip.addr) & local.netmask.addr))
        return ESP_FAIL;
    struct ifreq binding = {0};
    if (esp_netif_get_netif_impl_name(portal_transport, binding.ifr_name) != ESP_OK || !binding.ifr_name[0])
        return ESP_FAIL;
    return setsockopt(socket, SOL_SOCKET, SO_BINDTODEVICE, &binding, sizeof(binding)) == 0 ?
        ESP_OK : ESP_FAIL;
}

static esp_err_t Json(httpd_req_t *request, const char *status, const char *body)
{
    httpd_resp_set_status(request, status);
    httpd_resp_set_type(request, "application/json; charset=utf-8");
    return httpd_resp_sendstr(request, body);
}

/* Разрешенные Host и заголовки POST привязывают браузер к странице настройки. */
static bool Allow(httpd_req_t *request)
{
    httpd_resp_set_hdr(request, "Cache-Control", "no-store");
    httpd_resp_set_hdr(request, "X-Content-Type-Options", "nosniff");
    httpd_resp_set_hdr(request, "Referrer-Policy", "no-referrer");
    if (!atomic_load_explicit(&visible, memory_order_acquire)) {
        Json(request, "404 Not Found", "{\"error\":\"closed\"}");
        return false;
    }
    char host[NETWORK_SETUP_HOST_BYTES];
    bool allowed = httpd_req_get_hdr_value_str(request, "Host", host, sizeof(host)) == ESP_OK &&
        (!strcmp(host, portal_host) || !strcmp(host, NETWORK_SETUP_NAME));
    if (allowed && request->method == HTTP_POST) {
        char marker[2], origin[NETWORK_SETUP_HOST_BYTES + 7], expected[sizeof(origin)];
        snprintf(expected, sizeof(expected), "http://%s", host);
        allowed = httpd_req_get_hdr_value_str(request, "X-PetBox-Setup", marker, sizeof(marker)) == ESP_OK &&
            strcmp(marker, "1") == 0 && httpd_req_get_hdr_value_str(request, "Origin", origin, sizeof(origin)) == ESP_OK &&
            strcmp(origin, expected) == 0;
    }
    if (!allowed)
        Json(request, "403 Forbidden", "{\"error\":\"origin\"}");
    return allowed;
}

static esp_err_t ShowPage(httpd_req_t *request)
{
    if (!Allow(request))
        return ESP_FAIL;
    if (portal_welcome && strcmp(request->uri, "/setup")) {
        httpd_resp_set_status(request, "302 Found");
        httpd_resp_set_hdr(request, "Location", "/setup");
        return httpd_resp_sendstr(request, "PetBox");
    }
    httpd_resp_set_type(request, "text/html; charset=utf-8");
    httpd_resp_set_hdr(request, "Content-Security-Policy", "default-src 'none'; script-src 'self' 'unsafe-inline'; "
        "style-src 'unsafe-inline'; connect-src 'self' https://photon.komoot.io; img-src data:; "
        "form-action 'none'; base-uri 'none'; frame-ancestors 'none'");
    return httpd_resp_sendstr(request, setup_html);
}

/* Системная проверка получает ссылку на локальный портал только во временной сети Wi-Fi. */
static esp_err_t CaptiveProbe(httpd_req_t *request)
{
    if (!portal_wifi || !atomic_load_explicit(&visible, memory_order_acquire))
        return httpd_resp_send_err(request, HTTPD_404_NOT_FOUND, NULL);
    char host[64]; // Имя проверяемого узла по позиции символа
    if (httpd_req_get_hdr_value_str(request, "Host", host, sizeof(host)) != ESP_OK ||
            !SetupCaptiveDns_IsProbeHost(host))
        return httpd_resp_send_err(request, HTTPD_404_NOT_FOUND, NULL);
    char url[NETWORK_SETUP_HOST_BYTES + sizeof("http:///setup")]; // Локальный URL по позиции символа
    snprintf(url, sizeof(url), "http://%s/%s", portal_host, portal_welcome ? "setup" : "");
    httpd_resp_set_status(request, "302 Found");
    httpd_resp_set_hdr(request, "Location", url);
    httpd_resp_set_hdr(request, "Cache-Control", "no-store");
    httpd_resp_set_type(request, "text/plain; charset=utf-8");
    return httpd_resp_sendstr(request, "PetBox");
}

static esp_err_t DownloadBackup(httpd_req_t *request)
{
    if (!Allow(request))
        return ESP_FAIL;

    Settings_t snapshot;
    uint8_t bytes[SETTINGS_BACKUP_BYTES]; // Переносимый снимок по смещению байта
    if (!SettingsBrowser_Snapshot(&snapshot) || !SettingsBackup_Encode(&snapshot, bytes))
        return Json(request, "503 Service Unavailable", "{\"error\":\"backup\"}");

    httpd_resp_set_type(request, "application/octet-stream");
    httpd_resp_set_hdr(request, "Content-Disposition", "attachment; filename=\"SETTINGS.BAK\"");
    return httpd_resp_send(request, (const char *)bytes, sizeof(bytes));
}

static const struct {
    Setting_t setting;      // Номер параметра устройства
    const char *key;        // Имя поля формы и JSON
} portal_settings[] = {
    { SET_LIGHT, "brightness" },
    { SET_VOLUME, "volume" },
    { SET_SOUNDS, "sounds" },
    { SET_SENSE, "sensitivity" },
    { SET_SLEEP, "sleep" },
    { SET_DND, "dnd" },
    { SET_TEMPERAMENT, "temperament" }
};

static bool AddAlarms(cJSON *root, const Settings_t *settings)
{
    cJSON *entries = cJSON_AddArrayToObject(root, "alarms");
    if (!entries)
        return false;
    for (unsigned slot = 0; slot < ALARM_COUNT; ++slot) {
        cJSON *entry = cJSON_CreateObject();
        if (!entry || !cJSON_AddItemToArray(entries, entry)) {
            cJSON_Delete(entry);
            return false;
        }
        const AlarmConfig_t *alarm = &settings->alarms[slot];
        if (!cJSON_AddNumberToObject(entry, "hour", alarm->hour) ||
            !cJSON_AddNumberToObject(entry, "minute", alarm->minute) ||
            !cJSON_AddNumberToObject(entry, "days", alarm->days) ||
            !cJSON_AddNumberToObject(entry, "volume", alarm->volume) ||
            !cJSON_AddBoolToObject(entry, "enabled", alarm->enabled) ||
            !cJSON_AddBoolToObject(entry, "exists", (settings->alarm_slots >> slot) & 1u))
            return false;
    }
    return true;
}

/* Поля диагностики и калибровки остаются вне формы. */
static bool AddSettings(cJSON *root)
{
    Settings_t snapshot;
    if (!SettingsBrowser_Snapshot(&snapshot))
        return true;

    cJSON *settings = cJSON_AddObjectToObject(root, "settings");
    if (!settings || !cJSON_AddStringToObject(root, "petName", snapshot.pet_name) ||
            !cJSON_AddNumberToObject(root, "face_background", Settings_Color(&snapshot, COLOR_BACKGROUND)))
        return false;
    for (unsigned index = 0; index < sizeof(portal_settings) / sizeof(*portal_settings); ++index) {
        Setting_t setting = portal_settings[index].setting;
        cJSON *field = cJSON_AddObjectToObject(settings, portal_settings[index].key);
        if (!field || !cJSON_AddNumberToObject(field, "value", Setting_Value(&snapshot, setting)) ||
            !cJSON_AddNumberToObject(field, "min", Setting_Min(setting)) ||
            !cJSON_AddNumberToObject(field, "max", Setting_Max(setting)))
            return false;
    }
    return AddAlarms(root, &snapshot);
}

static bool AddMusic(cJSON *root, const AudioStatus_t *audio)
{
    const char *state = "stopped";
    if (!audio->ready)
        state = "unavailable";
    else if (audio->mode == AUDIO_MUSIC)
        state = audio->music_seeking || audio->music_buffering ? "loading" : "playing";
    else if (audio->mode == AUDIO_RECORD || audio->mode == AUDIO_REPLAY || audio->mode == AUDIO_SPEECH)
        state = "occupied";
    else if (audio->music_paused)
        state = "paused";

    cJSON *music = cJSON_AddObjectToObject(root, "music");
    return music && cJSON_AddStringToObject(music, "title", audio->title) &&
        cJSON_AddStringToObject(music, "state", state) &&
        cJSON_AddBoolToObject(music, "paused", audio->music_paused) &&
        cJSON_AddBoolToObject(music, "multiple", audio->track_total > 1);
}

static bool AddFreeMemory(cJSON *diagnostics, const char *key, uint32_t caps)
{
    if (!heap_caps_get_total_size(caps))
        return cJSON_AddNullToObject(diagnostics, key) != NULL;
    return cJSON_AddNumberToObject(diagnostics, key, heap_caps_get_free_size(caps) / 1024) != NULL;
}

/* Пулы и единицы совпадают с подробным видом экрана устройства. */
static bool AddDiagnostics(cJSON *root, int battery_mv)
{
    cJSON *diagnostics = cJSON_AddObjectToObject(root, "diagnostics");
    return diagnostics && cJSON_AddStringToObject(diagnostics, "version", esp_app_get_description()->version) &&
        (battery_mv < 0 || cJSON_AddNumberToObject(diagnostics, "batteryMv", battery_mv)) &&
        AddFreeMemory(diagnostics, "sramKb", MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) &&
        AddFreeMemory(diagnostics, "dmaKb", MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA) &&
        AddFreeMemory(diagnostics, "psramKb", MALLOC_CAP_SPIRAM);
}

static bool AddHomeNetworks(cJSON *root, const NetworkStatus_t *network)
{
    cJSON *entries = cJSON_AddArrayToObject(root, "homeNetworks");
    if (!entries)
        return false;
    for (unsigned slot = 0; slot < NETWORK_HOME_SLOTS; ++slot) {
        cJSON *name = cJSON_CreateString(network->home_networks[slot]);
        if (!name || !cJSON_AddItemToArray(entries, name)) {
            cJSON_Delete(name);
            return false;
        }
    }
    return true;
}

static bool AddUpdate(cJSON *root)
{
    bool stable = OtaUpdate_Available(OTA_STABLE);
    bool test = OtaUpdate_Available(OTA_TEST);
    OtaUpdateSnapshot_t update = OtaUpdate_Snapshot();
    if (!stable && !test && update.failure != OTA_FAILURE_ROLLBACK)
        return true;
    cJSON *item = cJSON_AddObjectToObject(root, "update");
    static const char *const phases[] = { // Состояние по фазе обновления
        [OTA_IDLE] = "idle", [OTA_DOWNLOADING] = "downloading", [OTA_RESTARTING] = "restarting", [OTA_FAILED] = "failed"
    };
    static const char *const failures[] = { // Причина отказа обновления
        [OTA_FAILURE_OFFLINE] = "offline", [OTA_FAILURE_CLOCK] = "clock", [OTA_FAILURE_TIMEOUT] = "timeout",
        [OTA_FAILURE_DOWNLOAD] = "download", [OTA_FAILURE_VARIANT] = "variant", [OTA_FAILURE_IMAGE] = "image",
        [OTA_FAILURE_STORAGE] = "storage", [OTA_FAILURE_ROLLBACK] = "rollback"
    };
    return item && cJSON_AddBoolToObject(item, "stable", stable) && cJSON_AddBoolToObject(item, "test", test) &&
        cJSON_AddStringToObject(item, "phase", phases[update.status]) &&
        (update.failure == OTA_FAILURE_NONE || cJSON_AddStringToObject(item, "failure", failures[update.failure]));
}

/* Снимок показывает готовность и отложенные изменения без ключей. */
static bool AddServices(cJSON *root, const AudioStatus_t *audio)
{
    char music_portal[256]; // Адрес страницы входа по позиции байта
    bool has_portal = HostedMusic_PortalUrl(music_portal, sizeof(music_portal));
    cJSON *item = cJSON_AddObjectToObject(root, "services");
    return item && cJSON_AddBoolToObject(item, "voice", audio->speech_gateway) &&
        cJSON_AddBoolToObject(item, "music", audio->music_service_configured) &&
        cJSON_AddBoolToObject(item, "messages", MessageService_CopyPair(NULL, NULL)) &&
        cJSON_AddNumberToObject(item, "pending", atomic_load(&staged_services)) &&
        (!has_portal || cJSON_AddStringToObject(item, "musicPortal", music_portal));
}

static esp_err_t ShowState(httpd_req_t *request)
{
    if (!Allow(request))
        return ESP_FAIL;
    NetworkStatus_t network;
    WeatherStatus_t weather;
    AudioStatus_t audio;
    Sensors_t sensors = { .battery_mv = -1 };
    Network_Status(&network);
    Weather_Status(&weather);
    Audio_Status(&audio);
    Services_Read(&sensors);
    char battery[16];
    if (sensors.battery.mode == BAT_CONNECTED)
        snprintf(battery, sizeof(battery), "%d%%", sensors.battery.percent);
    else
        snprintf(battery, sizeof(battery), "%s", sensors.battery.mode == BAT_USB_ONLY ? "USB" : "-");
    time_t utc;
    uint32_t serial;
    bool online = network.phase == NETWORK_ONLINE;
    NetworkSetupInfo_t setup;
    bool setup_known = Network_SetupInfo(&setup);
    bool usb = setup_known && setup.usb;
    cJSON *root = cJSON_CreateObject();
    bool ok = root && cJSON_AddBoolToObject(root, "online", online) &&
        cJSON_AddBoolToObject(root, "usb", usb) &&
        cJSON_AddBoolToObject(root, "connecting", network.setup_connecting) &&
        cJSON_AddNumberToObject(root, "wifiSerial", network.setup_serial) &&
        cJSON_AddBoolToObject(root, "failed", network.setup_failed) &&
        cJSON_AddStringToObject(root, "homeSsid", network.home_ssid) &&
        cJSON_AddStringToObject(root, "homeIp", network.home_ip) &&
        AddHomeNetworks(root, &network) &&
        cJSON_AddBoolToObject(root, "searchReady", online && NetworkClock_Now(&utc, &serial)) &&
        cJSON_AddNumberToObject(root, "weatherSerial", weather.location_serial) &&
        cJSON_AddBoolToObject(root, "weatherSaved", weather.location_saved) &&
        cJSON_AddStringToObject(root, "place", weather.place) &&
        cJSON_AddStringToObject(root, "weatherCountry", weather.country) && cJSON_AddStringToObject(root, "battery", battery) &&
        cJSON_AddBoolToObject(root, "audio", audio.ready) && cJSON_AddBoolToObject(root, "card", audio.card);
    if (ok && weather.configured)
        ok = cJSON_AddNumberToObject(root, "latitude", weather.latitude_cdeg) &&
            cJSON_AddNumberToObject(root, "longitude", weather.longitude_cdeg);
    ok = ok && AddSettings(root) && AddMusic(root, &audio) && AddDiagnostics(root, sensors.battery_mv) &&
        AddUpdate(root) && AddServices(root, &audio);
    const size_t body_size = 1276 + 6 * AUDIO_TRACK_TITLE_BYTES + 1088 + NETWORK_HOME_SLOTS * (6 * 32 + 3) + 18;
    char *body = heap_caps_malloc(body_size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    ok = ok && body && cJSON_PrintPreallocated(root, body, body_size, false);
    cJSON_Delete(root);
    if (!ok) {
        heap_caps_free(body);
        return Json(request, "503 Service Unavailable", "{\"error\":\"busy\"}");
    }
    esp_err_t sent = Json(request, "200 OK", body);
    heap_caps_free(body);
    static bool stack_reported;
    if (!stack_reported) {
        ESP_LOGI("setup", "HTTP state stack remaining=%u B", (unsigned)uxTaskGetStackHighWaterMark(NULL));
        stack_reported = true;
    }
    if (sent == ESP_OK && !browser_ready && setup_known && !usb && setup.phone_connected)
        browser_ready = Network_Request(NETWORK_SETUP_BROWSER_READY);
    return sent;
}

static int Hex(unsigned char byte)
{
    if (byte >= '0' && byte <= '9')
        return byte - '0';
    byte |= 32;
    return byte >= 'a' && byte <= 'f' ? byte - 'a' + 10 : -1;
}

/* Декодирование на месте сохраняет пробелы, пароль и русские названия. */
static bool Field(const char *form, const char *key, char *out, size_t capacity)
{
    char encoded[QUERY_BYTES];
    if (httpd_query_key_value(form, key, encoded, sizeof(encoded)) != ESP_OK)
        return false;
    bool ok = true;
    for (size_t read = 0, write = 0; ; ++read, ++write) {
        unsigned char byte = encoded[read];
        if (write >= capacity) {
            ok = false;
            break;
        }
        if (byte == '%') {
            int high = Hex(encoded[read + 1]);
            int low = high >= 0 ? Hex(encoded[read + 2]) : -1;
            if (low < 0 || !(high | low)) {
                ok = false;
                break;
            }
            byte = (high << 4) | low;
            read += 2;
        }
        else if (byte == '+')
            byte = ' ';
        out[write] = byte;
        if (!byte)
            break;
    }
    mbedtls_platform_zeroize(encoded, sizeof(encoded));
    return ok;
}

static bool ReceiveBody(httpd_req_t *request, char *body)
{
    int64_t deadline = esp_timer_get_time() + BODY_US;
    size_t used = 0;
    while (used < request->content_len) {
        if (esp_timer_get_time() >= deadline)
            return false;
        int bytes = httpd_req_recv(request, body + used, request->content_len - used);
        if (bytes <= 0)
            return false;
        used += bytes;
    }
    return esp_timer_get_time() < deadline;
}

static bool ReceiveForm(httpd_req_t *request, char form[FORM_BYTES])
{
    char type[48];
    if (!request->content_len || request->content_len >= FORM_BYTES ||
        httpd_req_get_hdr_value_str(request, "Content-Type", type, sizeof(type)) != ESP_OK ||
        strncmp(type, "application/x-www-form-urlencoded", 33) != 0 || !ReceiveBody(request, form))
        return false;
    form[request->content_len] = '\0';
    return !memchr(form, '\0', request->content_len);
}

/* Портал проверяет файл, владелец подтверждает применение на дисплее. */
static esp_err_t StageBackup(httpd_req_t *request)
{
    if (!Allow(request))
        return ESP_FAIL;

    char type[32];
    uint8_t bytes[SETTINGS_BACKUP_BYTES]; // Переносимый снимок по смещению байта
    Settings_t snapshot;
    size_t size = request->content_len;
    if ((size != SETTINGS_BACKUP_LEGACY_BYTES && size != SETTINGS_BACKUP_V2_BYTES &&
        size != SETTINGS_BACKUP_V3_BYTES && size != SETTINGS_BACKUP_V4_BYTES &&
        size != SETTINGS_BACKUP_V5_BYTES && size != SETTINGS_BACKUP_BYTES) ||
        httpd_req_get_hdr_value_str(request, "Content-Type", type, sizeof(type)) != ESP_OK ||
        strcmp(type, "application/octet-stream") || !ReceiveBody(request, (char *)bytes) ||
        !SettingsBackup_Decode(&snapshot, bytes, size)) {
        Json(request, "400 Bad Request", "{\"error\":\"invalid\"}");
        return ESP_FAIL;
    }

    if (!SettingsBrowser_StageBackup(&snapshot))
        return Json(request, "503 Service Unavailable", "{\"error\":\"busy\"}");
    return Json(request, "202 Accepted", "{\"staged\":true}");
}

static esp_err_t InvalidForm(httpd_req_t *request)
{
    Json(request, "400 Bad Request", "{\"error\":\"form\"}");
    return ESP_FAIL;
}

/* Цель однозначно задает тип профиля, тело содержит только его собственные данные. */
static esp_err_t SetService(httpd_req_t *request)
{
    if (!Allow(request))
        return ESP_FAIL;
    char query[24], type[40];
    if (httpd_req_get_url_query_str(request, query, sizeof(query)) != ESP_OK ||
        httpd_req_get_hdr_value_str(request, "Content-Type", type, sizeof(type)) != ESP_OK ||
        strcmp(type, "application/octet-stream") || !request->content_len ||
        request->content_len >= SERVICE_PROFILE_BODY_BYTES)
        return InvalidForm(request);
    ServiceProfileKind_t kind;
    if (!strcmp(query, "voice"))
        kind = SERVICE_PROFILE_VOICE;
    else if (!strcmp(query, "music"))
        kind = SERVICE_PROFILE_MUSIC;
    else if (!strcmp(query, "messages"))
        kind = SERVICE_PROFILE_MESSAGES;
    else
        return InvalidForm(request);
    char *body = heap_caps_malloc(request->content_len + 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!body)
        return Json(request, "503 Service Unavailable", "{\"error\":\"busy\"}");
    ServiceProfileResult_t result = SERVICE_PROFILE_INVALID;
    if (ReceiveBody(request, body) && !memchr(body, '\0', request->content_len)) {
        body[request->content_len] = '\0';
        result = ServiceProfile_Save(kind, body);
    }
    mbedtls_platform_zeroize(body, request->content_len + 1);
    heap_caps_free(body);
    if (result == SERVICE_PROFILE_STORAGE)
        return Json(request, "507 Insufficient Storage", "{\"error\":\"storage\"}");
    if (result != SERVICE_PROFILE_OK)
        return InvalidForm(request);
    atomic_fetch_or(&staged_services, 1u << kind);
    return Json(request, "200 OK", "{\"saved\":true}");
}

/* Завершение мастера передается экрану, обычная страница применяет профиль перезапуском. */
static esp_err_t FinishSetup(httpd_req_t *request)
{
    if (!Allow(request))
        return ESP_FAIL;
    char form[FORM_BYTES], action[12];
    if (!ReceiveForm(request, form) || !Field(form, "action", action, sizeof(action)))
        return InvalidForm(request);
    bool finish = !strcmp(action, "complete");
    if (!finish && (strcmp(action, "restart") || !SetupPortal_RestartNeeded()))
        return InvalidForm(request);
    esp_err_t reply = Json(request, "200 OK", "{\"saved\":true}");
    if (finish)
        atomic_store(&completed, true);
    else if (reply == ESP_OK)
        Network_Restart();
    return reply;
}

static bool UnsignedValue(const char *text, uint32_t *value)
{
    if (!*text || text[strspn(text, "0123456789")])
        return false;
    unsigned long long parsed = strtoull(text, NULL, 10);
    if (parsed > UINT32_MAX)
        return false;
    *value = parsed;
    return true;
}

static bool UnsignedField(const char *form, const char *key, uint32_t *value)
{
    char text[11];
    return Field(form, key, text, sizeof(text)) && UnsignedValue(text, value);
}

static esp_err_t SettingAccepted(httpd_req_t *request, uint32_t serial)
{
    char body[32];
    snprintf(body, sizeof(body), "{\"serial\":%lu}", (unsigned long)serial);
    return Json(request, "202 Accepted", body);
}

/* Ответ относится к номеру команды, сохранение выполняет владелец настроек. */
static esp_err_t ShowSettingResult(httpd_req_t *request)
{
    if (!Allow(request))
        return ESP_FAIL;
    char query[32], token[11];
    uint32_t serial;
    if (httpd_req_get_url_query_str(request, query, sizeof(query)) != ESP_OK ||
        !Field(query, "serial", token, sizeof(token)) || !UnsignedValue(token, &serial) || !serial)
        return InvalidForm(request);

    bool saved;
    if (!SettingsBrowser_Result(serial, &saved))
        return Json(request, "200 OK", "{\"pending\":true}");
    return Json(request, "200 OK", saved ? "{\"saved\":true}" : "{\"saved\":false}");
}

static esp_err_t SetDeviceSetting(httpd_req_t *request)
{
    if (!Allow(request))
        return ESP_FAIL;
    char form[FORM_BYTES], key[16];
    if (!ReceiveForm(request, form) || !Field(form, "key", key, sizeof(key)))
        return InvalidForm(request);

    uint32_t serial;
    if (!strcmp(key, "petName")) {
        char name[PET_NAME_BYTES];
        if (!Field(form, "value", name, sizeof(name)) || !Settings_PetNameEditValid(name))
            return InvalidForm(request);
        if (!SettingsBrowser_RequestPetName(name, &serial))
            return Json(request, "503 Service Unavailable", "{\"error\":\"busy\"}");
        return SettingAccepted(request, serial);
    }

    uint32_t value;
    if (!UnsignedField(form, "value", &value))
        return InvalidForm(request);
    Setting_t setting = SET_COUNT;
    for (unsigned index = 0; index < sizeof(portal_settings) / sizeof(*portal_settings); ++index) {
        if (!strcmp(key, portal_settings[index].key)) {
            setting = portal_settings[index].setting;
            break;
        }
    }
    if (setting == SET_COUNT || value < Setting_Min(setting) || value > Setting_Max(setting))
        return InvalidForm(request);

    if (!SettingsBrowser_Request(setting, value, &serial))
        return Json(request, "503 Service Unavailable", "{\"error\":\"busy\"}");
    return SettingAccepted(request, serial);
}

static esp_err_t SetAlarm(httpd_req_t *request)
{
    if (!Allow(request))
        return ESP_FAIL;

    char form[FORM_BYTES];
    uint32_t slot, hour, minute, days, volume, enabled;
    if (!ReceiveForm(request, form) || !UnsignedField(form, "slot", &slot) || slot >= ALARM_COUNT ||
        !UnsignedField(form, "hour", &hour) || hour > UINT8_MAX ||
        !UnsignedField(form, "minute", &minute) || minute > UINT8_MAX ||
        !UnsignedField(form, "days", &days) || days > UINT8_MAX ||
        !UnsignedField(form, "volume", &volume) || volume > UINT8_MAX ||
        !UnsignedField(form, "enabled", &enabled) || enabled > UINT8_MAX)
        return InvalidForm(request);

    AlarmConfig_t config = { .hour = hour, .minute = minute, .days = days, .volume = volume, .enabled = enabled };
    if (!Alarm_Valid(config))
        return InvalidForm(request);

    uint32_t serial;
    if (!SettingsBrowser_RequestAlarm(slot, config, &serial))
        return Json(request, "503 Service Unavailable", "{\"error\":\"busy\"}");
    return SettingAccepted(request, serial);
}

/* Портал передает только штатные команды плеера. */
static esp_err_t SetMusic(httpd_req_t *request)
{
    if (!Allow(request))
        return ESP_FAIL;

    char form[FORM_BYTES], action[12];
    if (!ReceiveForm(request, form) || !Field(form, "action", action, sizeof(action)))
        return InvalidForm(request);

    AudioCommand_t command;
    if (!strcmp(action, "toggle"))
        command = AUDIO_MUSIC_TOGGLE;
    else if (!strcmp(action, "stop"))
        command = AUDIO_MUSIC_STOP;
    else if (!strcmp(action, "previous"))
        command = AUDIO_PREVIOUS;
    else if (!strcmp(action, "next"))
        command = AUDIO_NEXT;
    else
        return InvalidForm(request);

    if (!Audio_Command(command, 0))
        return Json(request, "503 Service Unavailable", "{\"error\":\"busy\"}");
    return Json(request, "202 Accepted", "{\"queued\":true}");
}

/* Отсутствие позиции сохраняет прежний формат запроса. */
static bool WifiSlot(const char *form, uint32_t *slot)
{
    char encoded[4];
    esp_err_t code = httpd_query_key_value(form, "slot", encoded, sizeof(encoded));
    if (code == ESP_ERR_NOT_FOUND) {
        *slot = 0;
        return true;
    }
    return code == ESP_OK && UnsignedField(form, "slot", slot) && *slot < NETWORK_HOME_SLOTS;
}

static esp_err_t SetWifi(httpd_req_t *request)
{
    if (!Allow(request))
        return ESP_FAIL;
    char form[FORM_BYTES], ssid[33], password[65];
    uint32_t slot, serial;
    bool valid = ReceiveForm(request, form) && Field(form, "ssid", ssid, sizeof(ssid)) && *ssid &&
        Field(form, "password", password, sizeof(password)) && WifiSlot(form, &slot);
    bool queued = valid && Network_SetupNetwork(slot, ssid, password, &serial);
    mbedtls_platform_zeroize(form, sizeof(form));
    mbedtls_platform_zeroize(password, sizeof(password));
    if (!valid)
        return InvalidForm(request);
    if (!queued)
        return Json(request, "409 Conflict", "{\"error\":\"wifi\"}");
    char reply[32];
    snprintf(reply, sizeof(reply), "{\"serial\":%" PRIu32 "}", serial);
    return Json(request, "202 Accepted", reply);
}

static esp_err_t FindPlaces(httpd_req_t *request)
{
    if (!Allow(request))
        return ESP_FAIL;
    char form[QUERY_BYTES], query[97], country[3] = {0};
    if (httpd_req_get_url_query_str(request, form, sizeof(form)) != ESP_OK ||
        !Field(form, "q", query, sizeof(query)) || strlen(query) < 2)
        return InvalidForm(request);
    char encoded_country[12];
    esp_err_t code = httpd_query_key_value(form, "country", encoded_country, sizeof(encoded_country));
    if (code != ESP_ERR_NOT_FOUND && (code != ESP_OK || !Field(form, "country", country, sizeof(country))))
        return InvalidForm(request);
    char *result = WeatherPlaces_Search(query, country);
    if (!result)
        return Json(request, "503 Service Unavailable", "{\"error\":\"search\"}");
    esp_err_t sent = Json(request, "200 OK", result);
    cJSON_free(result);
    static bool stack_reported;
    if (!stack_reported) {
        ESP_LOGI("setup", "HTTP search stack remaining=%u B", (unsigned)uxTaskGetStackHighWaterMark(NULL));
        stack_reported = true;
    }
    return sent;
}

static bool Coordinate(const char *form, const char *key, int limit, int *out)
{
    char text[8], *end;
    if (!Field(form, key, text, sizeof(text)) || !*text)
        return false;
    long value = strtol(text, &end, 10);
    if (*end || value < -limit || value > limit)
        return false;
    *out = value;
    return true;
}

static esp_err_t StartUpdate(httpd_req_t *request)
{
    if (!Allow(request))
        return ESP_FAIL;
    char form[FORM_BYTES], name[7];
    if (!ReceiveForm(request, form) || !Field(form, "channel", name, sizeof(name)))
        return InvalidForm(request);
    OtaChannel_t channel;
    if (strcmp(name, "stable") == 0)
        channel = OTA_STABLE;
    else if (strcmp(name, "test") == 0)
        channel = OTA_TEST;
    else
        return InvalidForm(request);
    if (!OtaUpdate_Available(channel))
        return Json(request, "404 Not Found", "{\"error\":\"update\"}");
    if (!OtaUpdate_Start(channel))
        return Json(request, "503 Service Unavailable", "{\"error\":\"busy\"}");
    return Json(request, "202 Accepted", "{\"started\":true}");
}

static esp_err_t SetWeather(httpd_req_t *request)
{
    if (!Allow(request))
        return ESP_FAIL;
    char form[FORM_BYTES], name[WEATHER_PLACE_BYTES], country[WEATHER_COUNTRY_BYTES] = {0};
    int lat, lon;
    if (!ReceiveForm(request, form) || !Coordinate(form, "lat", 9000, &lat) ||
        !Coordinate(form, "lon", 18000, &lon) || !Field(form, "name", name, sizeof(name)) || !*name)
        return InvalidForm(request);
    char encoded[7];
    esp_err_t code = httpd_query_key_value(form, "country", encoded, sizeof(encoded));
    if (code != ESP_ERR_NOT_FOUND && (code != ESP_OK || !Field(form, "country", country, sizeof(country)) ||
        (*country && (country[0] < 'A' || country[0] > 'Z' || country[1] < 'A' || country[1] > 'Z'))))
        return InvalidForm(request);
    uint32_t serial;
    if (!Weather_SetNamedLocation(lat, lon, name, country, &serial))
        return Json(request, "503 Service Unavailable", "{\"error\":\"busy\"}");
    char body[32];
    snprintf(body, sizeof(body), "{\"serial\":%lu}", (unsigned long)serial);
    return Json(request, "202 Accepted", body);
}

bool SetupPortal_Start(esp_netif_t *transport, NetworkSetupInfo_t *info, bool welcome)
{
    if (server || esp_netif_get_ip_info(transport, &local) != ESP_OK || !local.ip.addr)
        return false;
    atomic_store(&completed, false);
    browser_ready = false;
    portal_transport = transport;
    portal_wifi = !info->usb;
    portal_welcome = welcome;
    snprintf(portal_host, sizeof(portal_host), IPSTR, IP2STR(&local.ip));

    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    config.server_port = PORTAL_PORT;
    config.ctrl_port = PORTAL_CONTROL_PORT;
    config.open_fn = AcceptLocal;
    config.max_open_sockets = 3;
    config.stack_size = 12288;
    config.recv_wait_timeout = 2;
    config.lru_purge_enable = true;
    static const httpd_uri_t routes[] = {
        { .uri = "/", .method = HTTP_GET, .handler = ShowPage },
        { .uri = "/setup", .method = HTTP_GET, .handler = ShowPage },
        { .uri = "/api/service", .method = HTTP_POST, .handler = SetService },
        { .uri = "/api/setup", .method = HTTP_POST, .handler = FinishSetup },
        { .uri = "/generate_204", .method = HTTP_GET, .handler = CaptiveProbe },
        { .uri = "/gen_204", .method = HTTP_GET, .handler = CaptiveProbe },
        { .uri = "/hotspot-detect.html", .method = HTTP_GET, .handler = CaptiveProbe },
        { .uri = "/library/test/success.html", .method = HTTP_GET, .handler = CaptiveProbe },
        { .uri = "/api/state", .method = HTTP_GET, .handler = ShowState },
        { .uri = "/api/backup", .method = HTTP_GET, .handler = DownloadBackup },
        { .uri = "/api/backup", .method = HTTP_POST, .handler = StageBackup },
        { .uri = "/api/wifi", .method = HTTP_POST, .handler = SetWifi },
        { .uri = "/api/places", .method = HTTP_GET, .handler = FindPlaces },
        { .uri = "/api/weather", .method = HTTP_POST, .handler = SetWeather },
        { .uri = "/api/settings", .method = HTTP_GET, .handler = ShowSettingResult },
        { .uri = "/api/settings", .method = HTTP_POST, .handler = SetDeviceSetting },
        { .uri = "/api/alarm", .method = HTTP_POST, .handler = SetAlarm },
        { .uri = "/api/music", .method = HTTP_POST, .handler = SetMusic },
        { .uri = "/api/update", .method = HTTP_POST, .handler = StartUpdate }
    };
    config.max_uri_handlers = sizeof(routes) / sizeof(*routes);
    esp_err_t started = httpd_start(&server, &config);
    if (started != ESP_OK) {
        ESP_LOGW("setup", "HTTP start failed: %s, largest internal block=%u B",
            esp_err_to_name(started), (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
        return false;
    }
    for (unsigned i = 0; i < sizeof(routes) / sizeof(*routes); ++i) {
        if (httpd_register_uri_handler(server, &routes[i]) != ESP_OK) {
            SetupPortal_Stop();
            return false;
        }
    }
    if (mdns_init() == ESP_OK) {
        portal_mdns = mdns_register_netif(transport) == ESP_OK &&
            mdns_hostname_set(NETWORK_SETUP_HOSTNAME) == ESP_OK &&
            mdns_netif_action(transport, MDNS_EVENT_ENABLE_IP4) == ESP_OK;
        if (!portal_mdns)
            mdns_free();
    }
    info->named = portal_mdns;
    strlcpy(info->host, portal_host, sizeof(info->host));
    return true;
}

void SetupPortal_Visible(bool enabled)
{
    atomic_store_explicit(&visible, enabled, memory_order_release);
}

void SetupPortal_Stop(void)
{
    SetupPortal_Visible(false);
    if (server) {
        if (httpd_stop(server) != ESP_OK)
            return;
        server = NULL;
        portal_transport = NULL;
    }
    if (portal_mdns) {
        mdns_free();
        portal_mdns = false;
    }
}


bool SetupPortal_Completed(void)
{
    return atomic_load(&completed);
}

bool SetupPortal_RestartNeeded(void)
{
    return atomic_load(&staged_services) != 0;
}
