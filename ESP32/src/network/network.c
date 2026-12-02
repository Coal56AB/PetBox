#include "network.h"
#include "network_clock.h"
#include "setup_portal.h"
#include "usb_setup.h"

#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "esp_event.h"
#include "esp_netif.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "esp_wifi_default.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "mbedtls/platform_util.h"
#include "nvs.h"

enum { CONFIGURED = 1u, ENABLED = 2u, SETUP_MS = 300000, CONNECT_MS = 15000 };
enum { SSID_BYTES = 32, PASSWORD_BYTES = 64 }; // Размеры полей станции, байты

typedef struct {
    uint8_t flags; // Признаки CONFIGURED и ENABLED
    uint8_t ssid[SSID_BYTES]; // Имя сети по индексу байта
    uint8_t password[PASSWORD_BYTES]; // Ключ сети по индексу байта
} StationRecord_t;

typedef enum {
    COMMAND, IP_READY, DISCONNECTED, CREDENTIALS, RADIO_WAKE
} MessageType_t;

typedef struct {
    MessageType_t type; // Команда или событие стека
    uintptr_t value;    // Команда, причина отсоединения, интерфейс или пакет данных по type
} Message_t;

static QueueHandle_t messages, snapshots, setup_snapshots;
static atomic_bool overflow, credentials_pending, radio_active;
static NetworkStatus_t status;
static NetworkSetupInfo_t setup_info;
static nvs_handle_t settings;
static StationRecord_t saved_station;
static bool station_record_ready;
static esp_netif_t *station, *access_point;
static bool stack_ready, driver_ready, local_disconnect;
static bool radio_power_applied;
static wifi_ps_type_t saved_power_save;
static wifi_config_t prior_config; // Подтвержденные данные до проверки новой сети
static wifi_config_t candidate;    // Временные данные станции до DHCP
static unsigned failures, auth_failures;
static int64_t connect_at, setup_until;

static int64_t Now(void)
{
    return esp_timer_get_time() / 1000;
}

/* Обработчики стека не ждут сетевую задачу и не передают учетные данные */
static void Post(MessageType_t type, uintptr_t value)
{
    Message_t message = {type, value};
    if (xQueueSend(messages, &message, 0) != pdTRUE)
        atomic_store(&overflow, true);
}

static void WifiEvent(void *context, esp_event_base_t base, int32_t event, void *data)
{
    if (base == WIFI_EVENT && event == WIFI_EVENT_STA_DISCONNECTED)
        Post(DISCONNECTED, ((const wifi_event_sta_disconnected_t *)data)->reason);
    else if (base == IP_EVENT && event == IP_EVENT_STA_GOT_IP)
        Post(IP_READY, (uintptr_t)((const ip_event_got_ip_t *)data)->esp_netif);
}

/* Имя, ключ и состояние сети образуют одну запись NVS. */
static bool SaveStation(const StationRecord_t *record)
{
    if (nvs_set_blob(settings, "station", record, sizeof(*record)) != ESP_OK || nvs_commit(settings) != ESP_OK)
        return false;
    saved_station = *record;
    station_record_ready = true;
    status.configured = (record->flags & CONFIGURED) != 0;
    status.enabled = (record->flags & ENABLED) != 0;
    return true;
}

/* Старые записи сохраняют прежний формат до успешной настройки. */
static bool SaveFlags(bool configured, bool enabled)
{
    uint8_t value = (configured ? CONFIGURED : 0) | (enabled ? ENABLED : 0);
    if (station_record_ready) {
        StationRecord_t record = configured ? saved_station : (StationRecord_t){0};
        record.flags = value;
        bool saved = SaveStation(&record);
        mbedtls_platform_zeroize(&record, sizeof(record));
        return saved;
    }
    if (!settings || nvs_set_u8(settings, "flags", value) != ESP_OK || nvs_commit(settings) != ESP_OK)
        return false;
    status.configured = configured;
    status.enabled = enabled;
    return true;
}

static void StationConfig(wifi_config_t *config, const uint8_t *ssid, const uint8_t *password)
{
    *config = (wifi_config_t){0};
    memcpy(config->sta.ssid, ssid, SSID_BYTES);
    memcpy(config->sta.password, password, PASSWORD_BYTES);
    config->sta.threshold.authmode = password[0] ? WIFI_AUTH_WPA_PSK : WIFI_AUTH_OPEN;
    config->sta.pmf_cfg.capable = true;
}

static bool RestoreStation(void)
{
    if (!station_record_ready || !status.configured)
        return true;
    wifi_config_t config;
    StationConfig(&config, saved_station.ssid, saved_station.password);
    bool restored = esp_wifi_set_storage(WIFI_STORAGE_RAM) == ESP_OK &&
        esp_wifi_set_config(WIFI_IF_STA, &config) == ESP_OK;
    mbedtls_platform_zeroize(&config, sizeof(config));
    return restored;
}

/* Общий цикл событий и TCP/IP создаются лишь при первом включении сети */
static bool InitDriver(void)
{
    if (!stack_ready) {
        if (esp_netif_init() != ESP_OK)
            return false;
        esp_err_t error = esp_event_loop_create_default();
        if (error != ESP_OK && error != ESP_ERR_INVALID_STATE)
            return false;
        if (esp_event_handler_register(WIFI_EVENT, WIFI_EVENT_STA_DISCONNECTED, WifiEvent, NULL) != ESP_OK)
            return false;
        if (esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, WifiEvent, NULL) != ESP_OK) {
            esp_event_handler_unregister(WIFI_EVENT, WIFI_EVENT_STA_DISCONNECTED, WifiEvent);
            return false;
        }
        stack_ready = true;
    }

    if (!driver_ready) {
        wifi_init_config_t config = WIFI_INIT_CONFIG_DEFAULT();
        driver_ready = esp_wifi_init(&config) == ESP_OK;
    }
    return driver_ready;
}

/* Порядок стандартного сетевого интерфейса сохраняется и при отказе выделения памяти */
static esp_netif_t *CreateNetif(bool ap)
{
    const esp_netif_config_t ap_config = ESP_NETIF_DEFAULT_WIFI_AP();
    const esp_netif_config_t sta_config = ESP_NETIF_DEFAULT_WIFI_STA();
    esp_netif_t *netif = esp_netif_new(ap ? &ap_config : &sta_config);
    if (!netif)
        return NULL;
    esp_err_t error = ap ? esp_netif_attach_wifi_ap(netif) : esp_netif_attach_wifi_station(netif);
    if (error == ESP_OK)
        error = ap ? esp_wifi_set_default_wifi_ap_handlers() : esp_wifi_set_default_wifi_sta_handlers();
    if (error == ESP_OK)
        return netif;
    esp_netif_destroy_default_wifi(netif);
    return NULL;
}

static void HideSetup(void)
{
    SetupPortal_Visible(false);
    status.setup_active = false;
    status.setup_connecting = false;
    status.setup_failed = false;
    status.setup_conflict = false;
    NetworkSetupInfo_t empty = {0};
    xQueueOverwrite(setup_snapshots, &empty);
}

/* Конец сеанса освобождает временную точку, оставляя станцию доступной */
static void EndSetup(void)
{
    HideSetup();
    SetupPortal_Stop();
    if (setup_info.usb)
        UsbSetup_Stop();
    setup_until = 0;
    mbedtls_platform_zeroize(&setup_info, sizeof(setup_info));
    mbedtls_platform_zeroize(&candidate, sizeof(candidate));
    mbedtls_platform_zeroize(&prior_config, sizeof(prior_config));
    if (access_point) {
        esp_wifi_set_mode(WIFI_MODE_STA);
        esp_netif_destroy_default_wifi(access_point);
        access_point = NULL;
    }
}

/* Режим драйвера принадлежит сетевой задаче и живет до освобождения потока. */
static void RestoreWifiPower(void)
{
    if (radio_power_applied &&
        (saved_power_save == WIFI_PS_NONE || esp_wifi_set_ps(saved_power_save) == ESP_OK))
        radio_power_applied = false;
}

static void UpdateWifiPower(void)
{
    if (!driver_ready)
        return;
    if (status.phase != NETWORK_ONLINE || !atomic_load(&radio_active)) {
        RestoreWifiPower();
        return;
    }

    wifi_ps_type_t mode;
    if (!radio_power_applied && esp_wifi_get_ps(&mode) == ESP_OK &&
        (mode == WIFI_PS_NONE || esp_wifi_set_ps(WIFI_PS_NONE) == ESP_OK)) {
        saved_power_save = mode;
        radio_power_applied = true;
    }
}

/* Отключение освобождает драйвер и интерфейсы, общая служба lwIP остается */
static bool StopRadio(bool forget)
{
    if (driver_ready)
        RestoreWifiPower();
    EndSetup();
    local_disconnect = false;
    connect_at = 0;
    failures = auth_failures = 0;
    if (!driver_ready)
        return !forget;
    esp_err_t stopped = esp_wifi_stop();
    bool erased = !forget || (esp_wifi_set_storage(WIFI_STORAGE_FLASH) == ESP_OK && esp_wifi_restore() == ESP_OK);
    esp_netif_destroy_default_wifi(station);
    station = NULL;
    driver_ready = esp_wifi_deinit() != ESP_OK;
    if (!driver_ready)
        radio_power_applied = false;
    return stopped == ESP_OK && erased && !driver_ready;
}

static void Fail(void)
{
    StopRadio(!status.configured && driver_ready);
    status.phase = NETWORK_ERROR;
}

/* При недоступной точке повторы постепенно редеют до одной попытки в минуту */
static void Retry(unsigned reason)
{
    if (reason == WIFI_REASON_AUTH_FAIL || reason == WIFI_REASON_HANDSHAKE_TIMEOUT) {
        if (++auth_failures >= 3) {
            if (status.setup_active) {
                connect_at = 0;
                status.phase = NETWORK_SETUP;
                status.setup_failed = true;
                return;
            }
            Fail();
            return;
        }
    }
    else
        auth_failures = 0;

    unsigned delay = failures < 5 ? (1000u << failures) : failures == 5 ? 30000u : 60000u;
    if (failures < 6)
        ++failures;
    connect_at = Now() + delay + esp_random() % 251u;
    status.phase = NETWORK_RETRY;
}

static void Connect(void)
{
    status.phase = NETWORK_CONNECTING;
    connect_at = Now() + CONNECT_MS;
    esp_err_t error = esp_wifi_connect();
    if (error == ESP_ERR_WIFI_SSID && !status.setup_active) {
        bool cleared = SaveFlags(false, false);
        bool stopped = StopRadio(false);
        status.phase = cleared && stopped ? NETWORK_NEEDS_SETUP : NETWORK_ERROR;
    }
    else if (error != ESP_OK)
        Retry(0);
}

/* Собственное отключение не считается потерей новой попытки. */
static void Disconnect(void)
{
    local_disconnect = esp_wifi_disconnect() == ESP_OK;
}

static void StartStation(void)
{
    if (!InitDriver() || !(station = CreateNetif(false)) ||
        esp_wifi_set_mode(WIFI_MODE_STA) != ESP_OK || !RestoreStation() || esp_wifi_start() != ESP_OK) {
        Fail();
        return;
    }
    Connect();
}

/* Временная сеть Wi-Fi использует общий радиоканал со станцией. */
static esp_netif_t *StartSetupAp(void)
{
    access_point = CreateNetif(true);
    if (!access_point)
        return NULL;

    /* Активное радио дает энтропию без вмешательства в измерительный АЦП */
    snprintf(setup_info.ssid, sizeof(setup_info.ssid), "PetBox-%04X", (unsigned)(esp_random() & 0xffff));
    memcpy(setup_info.key, "12345678", sizeof("12345678"));
    wifi_config_t ap = { .ap = { .channel = 1, .authmode = WIFI_AUTH_WPA2_PSK, .max_connection = 2 } };
    ap.ap.ssid_len = strlen(setup_info.ssid);
    memcpy(ap.ap.ssid, setup_info.ssid, ap.ap.ssid_len);
    memcpy(ap.ap.password, setup_info.key, sizeof(setup_info.key));
    bool started = esp_wifi_stop() == ESP_OK && esp_wifi_set_storage(WIFI_STORAGE_RAM) == ESP_OK &&
        esp_wifi_set_mode(WIFI_MODE_APSTA) == ESP_OK && esp_wifi_set_config(WIFI_IF_AP, &ap) == ESP_OK &&
        esp_wifi_start() == ESP_OK;
    mbedtls_platform_zeroize(&ap, sizeof(ap));
    return started ? access_point : NULL;
}

static void BeginSetup(bool over_usb)
{
    if (status.setup_active || !settings)
        return;
    esp_netif_ip_info_t previous = {0};
    if (over_usb && station && status.phase == NETWORK_ONLINE)
        esp_netif_get_ip_info(station, &previous);
    status.setup_conflict = false;

    if (driver_ready && !StopRadio(false)) {
        status.phase = NETWORK_ERROR;
        status.setup_failed = true;
        return;
    }
    if (!InitDriver() || !(station = CreateNetif(false)) ||
        esp_wifi_set_mode(WIFI_MODE_STA) != ESP_OK || !RestoreStation() || esp_wifi_start() != ESP_OK) {
        Fail();
        status.setup_failed = true;
        return;
    }

    setup_info.usb = over_usb;
    esp_netif_t *transport = over_usb ? UsbSetup_Start(&previous) : StartSetupAp();
    bool started = transport && SetupPortal_Start(transport, setup_info.host);
    if (!started) {
        Fail();
        if (status.enabled)
            StartStation();
        status.setup_failed = true;
        return;
    }

    setup_until = Now() + SETUP_MS;
    status.setup_active = true;
    status.setup_failed = false;
    status.phase = NETWORK_SETUP;
    SetupPortal_Visible(true);
    xQueueOverwrite(setup_snapshots, &setup_info);
    if (status.enabled)
        Connect();
}

/* Неудачная попытка освобождает временный пароль и возвращает прежнюю станцию. */
static void RejectCandidate(void)
{
    Disconnect();
    status.setup_connecting = false;
    status.setup_failed = true;
    status.phase = NETWORK_SETUP;
    connect_at = 0;
    failures = auth_failures = 0;
    if (status.configured) {
        bool restored = esp_wifi_set_storage(WIFI_STORAGE_RAM) == ESP_OK &&
            esp_wifi_set_config(WIFI_IF_STA, &prior_config) == ESP_OK;
        if (!restored) {
            bool stopped = StopRadio(false);
            if (stopped && status.enabled)
                StartStation();
            else
                status.phase = stopped ? NETWORK_OFF : NETWORK_ERROR;
            status.setup_failed = true;
            return;
        }
        if (status.enabled)
            Connect();
    }
    mbedtls_platform_zeroize(&candidate, sizeof(candidate));
    mbedtls_platform_zeroize(&prior_config, sizeof(prior_config));
}

/* Принятые браузером данные до DHCP живут только в RAM драйвера. */
static void ApplyCredentials(const wifi_config_t *new_config)
{
    if (!status.setup_active || status.setup_connecting || Now() >= setup_until)
        return;
    if (status.configured && esp_wifi_get_config(WIFI_IF_STA, &prior_config) != ESP_OK) {
        status.setup_failed = true;
        return;
    }
    setup_until = Now() + SETUP_MS;
    status.setup_connecting = true;
    status.setup_failed = false;
    status.phase = NETWORK_SETUP;
    connect_at = Now() + CONNECT_MS;
    candidate = *new_config;
    Disconnect();
    if (esp_wifi_set_storage(WIFI_STORAGE_RAM) != ESP_OK || esp_wifi_set_config(WIFI_IF_STA, &candidate) != ESP_OK ||
        esp_wifi_connect() != ESP_OK)
        RejectCandidate();
}

/* DHCP подтверждает адрес именно той сети, которую прислал браузер. */
static void AcceptCandidate(void)
{
    wifi_ap_record_t connected;
    if (esp_wifi_sta_get_ap_info(&connected) != ESP_OK ||
        strncmp((const char *)connected.ssid, (const char *)candidate.sta.ssid, SSID_BYTES) != 0)
        return;

    StationRecord_t record = { .flags = CONFIGURED | ENABLED };
    memcpy(record.ssid, candidate.sta.ssid, sizeof(record.ssid));
    memcpy(record.password, candidate.sta.password, sizeof(record.password));
    bool saved = SaveStation(&record);
    mbedtls_platform_zeroize(&record, sizeof(record));
    if (!saved) {
        RejectCandidate();
        return;
    }
    mbedtls_platform_zeroize(&candidate, sizeof(candidate));
    mbedtls_platform_zeroize(&prior_config, sizeof(prior_config));
    connect_at = 0;
    failures = auth_failures = 0;
    status.setup_connecting = false;
    status.phase = NETWORK_ONLINE;
}

/* Уход с экрана закрывает портал, подтвержденная станция продолжает работу */
static void CancelSetup(void)
{
    if (!status.setup_active)
        return;
    if (status.setup_connecting) {
        RejectCandidate();
        if (!status.setup_active)
            return;
    }
    if (!status.enabled) {
        status.phase = StopRadio(!status.configured) ?
            (status.configured ? NETWORK_OFF : NETWORK_NEEDS_SETUP) : NETWORK_ERROR;
        return;
    }

    EndSetup();
    wifi_ap_record_t connected;
    if (esp_wifi_sta_get_ap_info(&connected) != ESP_OK)
        Retry(0);
}

static void Command(NetworkCommand_t command)
{
    switch (command) {
    case NETWORK_ENABLE:
        if (!status.configured) {
            if (!status.setup_active)
                status.phase = NETWORK_NEEDS_SETUP;
            break;
        }
        if (!status.setup_active && !driver_ready) {
            if (SaveFlags(true, true))
                StartStation();
            else
                status.phase = NETWORK_ERROR;
        }
        break;
    case NETWORK_DISABLE: {
        bool saved = SaveFlags(status.configured, false);
        bool stopped = StopRadio(!status.configured && driver_ready);
        status.phase = saved && stopped ? NETWORK_OFF : NETWORK_ERROR;
        break;
    }
    case NETWORK_BEGIN_SETUP:
        BeginSetup(false);
        break;
    case NETWORK_BEGIN_USB_SETUP:
        BeginSetup(true);
        break;
    case NETWORK_CANCEL_SETUP:
        CancelSetup();
        break;
    case NETWORK_FORGET: {
        if (!SaveFlags(false, false)) {
            StopRadio(false);
            status.phase = NETWORK_ERROR;
            break;
        }
        bool ready = InitDriver();
        bool stopped = StopRadio(ready);
        status.phase = ready && stopped ? NETWORK_NEEDS_SETUP : NETWORK_ERROR;
        break;
    }
    }
}

static void HandleMessage(Message_t message)
{
    if (message.type == RADIO_WAKE)
        return;
    if (message.type == DISCONNECTED) {
        bool expected = local_disconnect && message.value == WIFI_REASON_ASSOC_LEAVE;
        local_disconnect = false;
        if (expected)
            return;
    }
    else if (message.type == IP_READY)
        local_disconnect = false;

    if (message.type == COMMAND)
        Command((NetworkCommand_t)message.value);
    else if (message.type == CREDENTIALS) {
        wifi_config_t *incoming = (wifi_config_t *)message.value;
        ApplyCredentials(incoming);
        mbedtls_platform_zeroize(incoming, sizeof(*incoming));
        free(incoming);
        atomic_store(&credentials_pending, false);
    }
    else if (status.setup_connecting) {
        if (message.type == IP_READY && station == (esp_netif_t *)message.value)
            AcceptCandidate();
        else if (message.type == DISCONNECTED)
            RejectCandidate();
    }
    else if (status.enabled && driver_ready) {
        if (message.type == IP_READY && station == (esp_netif_t *)message.value && status.phase == NETWORK_CONNECTING) {
            connect_at = 0;
            failures = auth_failures = 0;
            status.phase = NETWORK_ONLINE;
        }
        else if (message.type == DISCONNECTED &&
            (status.phase == NETWORK_CONNECTING || status.phase == NETWORK_ONLINE))
            Retry((unsigned)message.value);
    }

    /* Новый DHCP меняет сеть станции. Адрес открытого портала остается прежним до закрытия. */
    if (message.type == IP_READY && station == (esp_netif_t *)message.value && status.phase == NETWORK_ONLINE &&
        status.setup_active && setup_info.usb) {
        esp_netif_ip_info_t address;
        if (esp_netif_get_ip_info(station, &address) == ESP_OK && UsbSetup_Conflicts(&address)) {
            EndSetup();
            status.setup_conflict = true;
        }
    }
}

/* При остановленной сети владелец спит до команды без периодического опроса */
static void NetworkTask(void *unused)
{
    uint8_t flags = 0;
    if (nvs_open("petboxnet", NVS_READWRITE, &settings) == ESP_OK) {
        size_t bytes = sizeof(saved_station);
        esp_err_t read = nvs_get_blob(settings, "station", &saved_station, &bytes);
        if (read == ESP_OK && bytes == sizeof(saved_station)) {
            station_record_ready = true;
            flags = saved_station.flags;
        }
        else if (read == ESP_ERR_NVS_NOT_FOUND)
            read = nvs_get_u8(settings, "flags", &flags);
        else if (read == ESP_OK)
            read = ESP_ERR_INVALID_SIZE;
        if (read != ESP_OK && read != ESP_ERR_NVS_NOT_FOUND)
            status.phase = NETWORK_ERROR;
    }
    else
        status.phase = NETWORK_ERROR;

    status.configured = (flags & CONFIGURED) != 0;
    status.enabled = status.configured && (flags & ENABLED);
    if (status.enabled)
        StartStation();
    for (;;) {
        UpdateWifiPower();
        int64_t clock_retry_at = NetworkClock_Update(status.phase == NETWORK_ONLINE, Now());
        status.home_ssid[0] = '\0';
        status.home_ip[0] = '\0';
        if (status.configured && station_record_ready)
            snprintf(status.home_ssid, sizeof(status.home_ssid), "%.*s", SSID_BYTES, (const char *)saved_station.ssid);
        if (status.phase == NETWORK_ONLINE && station) {
            esp_netif_ip_info_t address;
            if (esp_netif_get_ip_info(station, &address) == ESP_OK && address.ip.addr)
                snprintf(status.home_ip, sizeof(status.home_ip), IPSTR, IP2STR(&address.ip));
            if (!station_record_ready) {
                wifi_ap_record_t connected;
                if (esp_wifi_sta_get_ap_info(&connected) == ESP_OK)
                    snprintf(status.home_ssid, sizeof(status.home_ssid), "%.*s", SSID_BYTES, (const char *)connected.ssid);
            }
        }
        xQueueOverwrite(snapshots, &status);
        int64_t deadline = setup_until && (!connect_at || setup_until < connect_at) ? setup_until : connect_at;
        if (clock_retry_at && (!deadline || clock_retry_at < deadline))
            deadline = clock_retry_at;
        int64_t remaining = deadline - Now();
        TickType_t wait = !deadline ? portMAX_DELAY : remaining <= 0 ? 0 : pdMS_TO_TICKS(remaining);
        Message_t message;
        if (xQueueReceive(messages, &message, wait) == pdTRUE)
            HandleMessage(message);
        if (atomic_exchange(&overflow, false))
            Fail();

        int64_t now = Now();
        if (setup_until && now >= setup_until)
            CancelSetup();
        if (connect_at && now >= connect_at) {
            if (status.setup_connecting)
                RejectCandidate();
            else if (status.phase == NETWORK_CONNECTING) {
                Disconnect();
                Retry(0);
            }
            else if (status.phase == NETWORK_RETRY)
                Connect();
        }
    }
}

bool Network_Init(void)
{
    messages = xQueueCreate(24, sizeof(Message_t));
    snapshots = xQueueCreate(1, sizeof(NetworkStatus_t));
    setup_snapshots = xQueueCreate(1, sizeof(NetworkSetupInfo_t));
    if (messages && snapshots && setup_snapshots &&
        xTaskCreate(NetworkTask, "network", 6144, NULL, 3, NULL) == pdPASS)
        return true;
    if (messages)
        vQueueDelete(messages);
    if (snapshots)
        vQueueDelete(snapshots);
    if (setup_snapshots)
        vQueueDelete(setup_snapshots);
    messages = snapshots = setup_snapshots = NULL;
    return false;
}

bool Network_Request(NetworkCommand_t command)
{
    Message_t message = {COMMAND, (uintptr_t)command};
    return messages && xQueueSend(messages, &message, 0) == pdTRUE;
}

void Network_RadioActive(bool active)
{
    if (atomic_exchange(&radio_active, active) == active || !messages)
        return;

    /* Заполненная очередь уже будит владельца, последнее значение хранится отдельно. */
    const Message_t wake = {RADIO_WAKE, 0};
    xQueueSend(messages, &wake, 0);
}

/* SSID и пароль передаются ровно один раз и освобождаются сетевой задачей. */
bool Network_SetupNetwork(const char *ssid, const char *password)
{
    if (!ssid || !password || !messages)
        return false;
    size_t name_bytes = strnlen(ssid, SSID_BYTES + 1);
    size_t key_bytes = strnlen(password, PASSWORD_BYTES + 1);
    if (!name_bytes || name_bytes > SSID_BYTES || key_bytes > PASSWORD_BYTES || (key_bytes && key_bytes < 8))
        return false;
    if (key_bytes == PASSWORD_BYTES && strspn(password, "0123456789ABCDEFabcdef") != PASSWORD_BYTES)
        return false;
    NetworkStatus_t state;
    Network_Status(&state);
    if (!state.setup_active || state.setup_connecting || atomic_exchange(&credentials_pending, true))
        return false;

    wifi_config_t *next = calloc(1, sizeof(*next));
    if (next) {
        memcpy(next->sta.ssid, ssid, name_bytes);
        memcpy(next->sta.password, password, key_bytes);
        next->sta.threshold.authmode = key_bytes ? WIFI_AUTH_WPA_PSK : WIFI_AUTH_OPEN;
        next->sta.pmf_cfg.capable = true;
        Message_t message = {CREDENTIALS, (uintptr_t)next};
        if (xQueueSend(messages, &message, 0) == pdTRUE)
            return true;
        mbedtls_platform_zeroize(next, sizeof(*next));
        free(next);
    }
    atomic_store(&credentials_pending, false);
    return false;
}

void Network_Status(NetworkStatus_t *snapshot)
{
    *snapshot = (NetworkStatus_t){0};
    if (snapshots)
        xQueuePeek(snapshots, snapshot, 0);
}

bool Network_SetupInfo(NetworkSetupInfo_t *snapshot)
{
    *snapshot = (NetworkSetupInfo_t){0};
    return setup_snapshots && xQueuePeek(setup_snapshots, snapshot, 0) == pdTRUE && snapshot->host[0];
}
