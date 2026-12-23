#include "network.h"
#include "network_clock.h"
#include "setup_captive_dns.h"
#include "setup_portal.h"
#include "usb_setup.h"
#include "diagnostics/ota_boot.h"
#include "diagnostics/diagnostic_log.h"

#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_random.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "esp_wifi_default.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "lwip/etharp.h"
#include "mbedtls/platform_util.h"
#include "nvs.h"

enum { CONFIGURED = 1u, ENABLED = 2u, SETUP_MS = 300000, CONNECT_MS = 15000 };
enum { SSID_BYTES = 32, PASSWORD_BYTES = 64 }; // Размеры полей станции, байты

typedef struct {
    uint8_t ssid[SSID_BYTES]; // Имя сети по индексу байта
    uint8_t password[PASSWORD_BYTES]; // Ключ сети по индексу байта
} HomeStation_t;

typedef struct {
    uint8_t flags; // Признаки CONFIGURED и ENABLED
    HomeStation_t station; // Единственная сеть прежнего формата
} LegacyStation_t;

typedef struct {
    uint8_t flags; // Признаки CONFIGURED и ENABLED
    HomeStation_t stations[NETWORK_HOME_SLOTS]; // Сети по номеру позиции, пустое имя означает свободную
} StationList_t;

typedef struct {
    unsigned slot; // Номер позиции от 0 до NETWORK_HOME_SLOTS - 1
    uint32_t serial; // Номер запроса браузера
    HomeStation_t station; // Временные данные до DHCP
} PendingStation_t;

_Static_assert(sizeof(LegacyStation_t) == 97 && sizeof(StationList_t) == 289 &&
    NETWORK_HOME_SSID_BYTES == SSID_BYTES + 1, "Station storage layout");

typedef enum {
    COMMAND, IP_READY, AP_LEASE, DISCONNECTED, CREDENTIALS, TRAFFIC_WAKE, RESTART
} MessageType_t;

typedef struct {
    MessageType_t type; // Команда или событие стека
    uintptr_t value;    // Команда, причина отсоединения, интерфейс или пакет данных по type
} Message_t;

static QueueHandle_t messages, snapshots, setup_snapshots;
static atomic_bool overflow, credentials_pending, radio_active, speech_active;
static atomic_bool network_init_failed; // Очереди или задача сети не созданы
static uint32_t credentials_serial; // Счётчик запросов под флагом credentials_pending
static NetworkStatus_t status;
static NetworkSetupInfo_t setup_info;
static bool setup_waiting_for_phone; // Домашняя сеть ждет открытия мастера на телефоне
static unsigned setup_home_slot; // Сохраненная позиция для подключения после открытия мастера
static nvs_handle_t settings;
static StationList_t saved_stations;
static bool legacy_stations;
static esp_netif_t *station, *access_point;
static bool captive_dns_ready; // DNS привязан к активной точке настройки
static bool stack_ready, driver_ready, local_disconnect;
static bool traffic_power_applied;
static wifi_ps_type_t saved_power_save;
static PendingStation_t candidate;
static unsigned active_slot = NETWORK_HOME_SLOTS;
static unsigned tried_slots, failures;
static int64_t connect_at, setup_until;

void __real_netif_remove(struct netif *netif);

/* TCP RST при удалении интерфейса снова создаёт ARP-записи после остановки.
   Очистка проходит в задаче lwIP до возврата в esp-netif, который освобождает интерфейс. */
void __wrap_netif_remove(struct netif *netif)
{
    __real_netif_remove(netif);
    if (netif)
        etharp_cleanup_netif(netif);
}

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
    else if (base == IP_EVENT && event == IP_EVENT_AP_STAIPASSIGNED)
        Post(AP_LEASE, (uintptr_t)((const ip_event_ap_staipassigned_t *)data)->esp_netif);
}

static bool HasStation(unsigned slot)
{
    return slot < NETWORK_HOME_SLOTS && saved_stations.stations[slot].ssid[0];
}

static void LoadStationList(const StationList_t *record)
{
    saved_stations = *record;
    status.configured = false;
    if (record->flags & CONFIGURED) {
        for (unsigned slot = 0; slot < NETWORK_HOME_SLOTS; ++slot)
            status.configured |= HasStation(slot);
    }
    status.enabled = status.configured && (record->flags & ENABLED);
}

/* Список имен, ключей и состояние сети сохраняются одной записью. */
static bool SaveStations(const StationList_t *record)
{
    if (!settings || nvs_set_blob(settings, "stations", record, sizeof(*record)) != ESP_OK ||
        nvs_commit(settings) != ESP_OK)
        return false;
    LoadStationList(record);
    return true;
}

static bool EraseLegacyStations(void)
{
    esp_err_t old_station = nvs_erase_key(settings, "station");
    esp_err_t old_flags = nvs_erase_key(settings, "flags");
    bool committed = nvs_commit(settings) == ESP_OK;
    return committed && (old_station == ESP_OK || old_station == ESP_ERR_NVS_NOT_FOUND) &&
        (old_flags == ESP_OK || old_flags == ESP_ERR_NVS_NOT_FOUND);
}

static bool SaveHomeNetworks(const StationList_t *record)
{
    if (!SaveStations(record))
        return false;
    if (legacy_stations)
        legacy_stations = !EraseLegacyStations();
    return true;
}

static bool SaveEnabled(bool enabled)
{
    StationList_t record = saved_stations;
    record.flags = status.configured ? CONFIGURED | (enabled ? ENABLED : 0) : 0;
    bool saved = SaveHomeNetworks(&record);
    mbedtls_platform_zeroize(&record, sizeof(record));
    return saved;
}

static bool ForgetStations(void)
{
    const StationList_t empty = {0};
    if (!SaveStations(&empty))
        return false;
    legacy_stations = !EraseLegacyStations();
    return !legacy_stations;
}

static bool SetStation(const HomeStation_t *home)
{
    wifi_config_t config = {0};
    memcpy(config.sta.ssid, home->ssid, SSID_BYTES);
    memcpy(config.sta.password, home->password, PASSWORD_BYTES);
    config.sta.threshold.authmode = home->password[0] ? WIFI_AUTH_WPA_PSK : WIFI_AUTH_OPEN;
    config.sta.pmf_cfg.capable = true;
    bool applied = esp_wifi_set_storage(WIFI_STORAGE_RAM) == ESP_OK &&
        esp_wifi_set_config(WIFI_IF_STA, &config) == ESP_OK;
    mbedtls_platform_zeroize(&config, sizeof(config));
    return applied;
}

static bool StationMatches(const HomeStation_t *home)
{
    wifi_ap_record_t connected;
    return esp_wifi_sta_get_ap_info(&connected) == ESP_OK &&
        strncmp((const char *)connected.ssid, (const char *)home->ssid, SSID_BYTES) == 0;
}

/* Общий цикл событий и TCP/IP создаются лишь при первом включении сети */
static bool InitDriver(bool setup)
{
    if (!stack_ready) {
        if (esp_netif_init() != ESP_OK)
            return false;
        esp_err_t error = esp_event_loop_create_default();
        if (error != ESP_OK && error != ESP_ERR_INVALID_STATE)
            return false;
        if (esp_event_handler_register(WIFI_EVENT, WIFI_EVENT_STA_DISCONNECTED, WifiEvent, NULL) != ESP_OK)
            return false;
        if (esp_event_handler_register(IP_EVENT, ESP_EVENT_ANY_ID, WifiEvent, NULL) != ESP_OK) {
            esp_event_handler_unregister(WIFI_EVENT, WIFI_EVENT_STA_DISCONNECTED, WifiEvent);
            return false;
        }
        stack_ready = true;
    }

    if (!driver_ready) {
        wifi_init_config_t config = WIFI_INIT_CONFIG_DEFAULT();
        /* Двум клиентам портала хватает меньшего пула DMA, а стек HTTP остается во внутренней памяти. */
        if (setup) {
            if (config.static_rx_buf_num > 4)
                config.static_rx_buf_num = 4;
            if (config.rx_ba_win > config.static_rx_buf_num)
                config.rx_ba_win = config.static_rx_buf_num;
            if (config.static_tx_buf_num > 4)
                config.static_tx_buf_num = 4;
        }
        esp_err_t error = esp_wifi_init(&config);
        driver_ready = error == ESP_OK;
        if (!driver_ready)
            ESP_LOGW("net", "Wi-Fi init: %s", esp_err_to_name(error));
    }
    return driver_ready;
}

/* Прежние форматы попадают в первую позицию только в оперативной памяти. */
static esp_err_t LoadStations(void)
{
    StationList_t list = {0};
    size_t bytes = sizeof(list);
    esp_err_t read = nvs_get_blob(settings, "stations", &list, &bytes);
    bool migrated = read == ESP_ERR_NVS_NOT_FOUND;
    if (read == ESP_OK && bytes != sizeof(list))
        read = ESP_ERR_INVALID_SIZE;
    if (read == ESP_ERR_NVS_NOT_FOUND) {
        LegacyStation_t legacy = {0};
        bytes = sizeof(legacy);
        read = nvs_get_blob(settings, "station", &legacy, &bytes);
        if (read == ESP_OK && bytes == sizeof(legacy)) {
            list.flags = legacy.flags;
            list.stations[0] = legacy.station;
        }
        else if (read == ESP_OK)
            read = ESP_ERR_INVALID_SIZE;
        mbedtls_platform_zeroize(&legacy, sizeof(legacy));
    }

    if (read == ESP_ERR_NVS_NOT_FOUND) {
        read = nvs_get_u8(settings, "flags", &list.flags);
        if (read == ESP_OK && (list.flags & CONFIGURED)) {
            wifi_config_t config = {0};
            bool ready = InitDriver(false);
            bool loaded = ready && esp_wifi_set_storage(WIFI_STORAGE_RAM) == ESP_OK &&
                esp_wifi_set_mode(WIFI_MODE_STA) == ESP_OK && esp_wifi_get_config(WIFI_IF_STA, &config) == ESP_OK;
            if (loaded) {
                memcpy(list.stations[0].ssid, config.sta.ssid, SSID_BYTES);
                memcpy(list.stations[0].password, config.sta.password, PASSWORD_BYTES);
            }
            mbedtls_platform_zeroize(&config, sizeof(config));
            if (ready)
                driver_ready = esp_wifi_deinit() != ESP_OK;
            if (!loaded || driver_ready)
                read = ESP_FAIL;
        }
    }

    if (read == ESP_OK) {
        LoadStationList(&list);
        legacy_stations = migrated;
    }
    mbedtls_platform_zeroize(&list, sizeof(list));
    return read;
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

/* lwIP закрывает соединения, пока у интерфейса еще есть драйвер передачи. */
static void DestroyWifiNetif(esp_netif_t *netif)
{
    if (!netif)
        return;
    esp_netif_action_stop(netif, NULL, 0, NULL);
    esp_netif_destroy_default_wifi(netif);
}

/* Конец сеанса освобождает временную точку, оставляя станцию доступной */
static void EndSetup(void)
{
    HideSetup();
    setup_waiting_for_phone = false;
    SetupCaptiveDns_Stop();
    captive_dns_ready = false;
    SetupPortal_Stop();
    if (setup_info.usb)
        UsbSetup_Stop();
    setup_until = 0;
    mbedtls_platform_zeroize(&setup_info, sizeof(setup_info));
    mbedtls_platform_zeroize(&candidate, sizeof(candidate));
    if (access_point) {
        esp_wifi_set_mode(WIFI_MODE_STA);
        DestroyWifiNetif(access_point);
        access_point = NULL;
    }
}

/* Режим драйвера принадлежит сетевой задаче и живет до освобождения потока. */
static void RestoreWifiPower(void)
{
    if (traffic_power_applied &&
        (saved_power_save == WIFI_PS_NONE || esp_wifi_set_ps(saved_power_save) == ESP_OK))
        traffic_power_applied = false;
}

static void UpdateWifiPower(void)
{
    if (!driver_ready)
        return;
    bool setup_radio = status.setup_active && access_point;
    bool streaming = status.phase == NETWORK_ONLINE &&
        (atomic_load(&radio_active) || atomic_load(&speech_active));
    if (!setup_radio && !streaming) {
        RestoreWifiPower();
        return;
    }

    wifi_ps_type_t mode;
    if (!traffic_power_applied && esp_wifi_get_ps(&mode) == ESP_OK &&
        (mode == WIFI_PS_NONE || esp_wifi_set_ps(WIFI_PS_NONE) == ESP_OK)) {
        saved_power_save = mode;
        traffic_power_applied = true;
    }
}

/* Отключение освобождает драйвер и интерфейсы, общая служба lwIP остается */
static bool StopRadio(bool forget)
{
    /* esp_wifi_stop закрывает сокеты, поэтому снимок меняется до остановки драйвера. */
    if (status.phase == NETWORK_ONLINE) {
        status.phase = NETWORK_OFF;
        status.home_ip[0] = '\0';
        xQueueOverwrite(snapshots, &status);
    }
    if (driver_ready)
        RestoreWifiPower();
    EndSetup();
    local_disconnect = false;
    connect_at = 0;
    active_slot = NETWORK_HOME_SLOTS;
    tried_slots = failures = 0;
    if (!driver_ready)
        return !forget;
    esp_err_t stopped = esp_wifi_stop();
    bool erased = !forget || (esp_wifi_set_storage(WIFI_STORAGE_FLASH) == ESP_OK && esp_wifi_restore() == ESP_OK);
    DestroyWifiNetif(station);
    station = NULL;
    driver_ready = esp_wifi_deinit() != ESP_OK;
    if (!driver_ready)
        traffic_power_applied = false;
    return stopped == ESP_OK && erased && !driver_ready;
}

static void Fail(void)
{
    StopRadio(!status.configured && driver_ready);
    status.phase = NETWORK_ERROR;
}

/* При недоступной точке повторы постепенно редеют до одной попытки в минуту */
static void WaitForRetry(void)
{
    unsigned delay = failures < 5 ? (1000u << failures) : failures == 5 ? 30000u : 60000u;
    if (failures < 6)
        ++failures;
    tried_slots = 0;
    connect_at = Now() + delay + esp_random() % 251u;
    status.phase = NETWORK_RETRY;
}

/* Неудачные позиции пропускаются до конца прохода, затем действует общая задержка. */
static void ConnectFrom(unsigned first)
{
    if (first >= NETWORK_HOME_SLOTS)
        first = 0;
    for (unsigned index = 0; index < NETWORK_HOME_SLOTS; ++index) {
        unsigned slot = (first + index) % NETWORK_HOME_SLOTS;
        unsigned bit = 1u << slot;
        if (!HasStation(slot) || (tried_slots & bit))
            continue;
        active_slot = slot;
        tried_slots |= bit;
        if (SetStation(&saved_stations.stations[slot]) && esp_wifi_connect() == ESP_OK) {
            status.phase = NETWORK_CONNECTING;
            connect_at = Now() + CONNECT_MS;
            return;
        }
    }
    WaitForRetry();
}

static void ConnectNext(void)
{
    unsigned next = 0;
    if (HasStation(active_slot)) {
        tried_slots |= 1u << active_slot;
        next = (active_slot + 1) % NETWORK_HOME_SLOTS;
    }
    ConnectFrom(next);
}

/* Собственное отключение не считается потерей новой попытки. */
static void Disconnect(void)
{
    local_disconnect = esp_wifi_disconnect() == ESP_OK;
}

static void StartStation(void)
{
    if (!InitDriver(false) || !(station = CreateNetif(false)) ||
        esp_wifi_set_mode(WIFI_MODE_STA) != ESP_OK || esp_wifi_start() != ESP_OK) {
        Fail();
        return;
    }
    ConnectFrom(0);
}

/* Временная сеть Wi-Fi использует общий радиоканал со станцией. */
static esp_netif_t *StartSetupAp(uint8_t channel)
{
    access_point = CreateNetif(true);
    if (!access_point)
        return NULL;

    /* Активное радио дает энтропию без вмешательства в измерительный АЦП */
    snprintf(setup_info.ssid, sizeof(setup_info.ssid), "PetBox-%04X", (unsigned)(esp_random() & 0xffff));
    memcpy(setup_info.key, "12345678", sizeof("12345678"));
    wifi_config_t ap = { .ap = { .channel = channel, .authmode = WIFI_AUTH_WPA2_PSK,
        .pairwise_cipher = WIFI_CIPHER_TYPE_CCMP, .max_connection = 2 } };
    ap.ap.ssid_len = strlen(setup_info.ssid);
    memcpy(ap.ap.ssid, setup_info.ssid, ap.ap.ssid_len);
    memcpy(ap.ap.password, setup_info.key, sizeof(setup_info.key));
    esp_netif_ip_info_t address;
    if (esp_netif_get_ip_info(access_point, &address) == ESP_OK && address.ip.addr) {
        esp_netif_dns_info_t dns = { .ip = { .u_addr.ip4 = address.ip, .type = ESP_IPADDR_TYPE_V4 } };
        uint8_t enabled = 1;
        if (esp_netif_set_dns_info(access_point, ESP_NETIF_DNS_MAIN, &dns) == ESP_OK)
            esp_netif_dhcps_option(access_point, ESP_NETIF_OP_SET, ESP_NETIF_DOMAIN_NAME_SERVER,
                &enabled, sizeof(enabled));
    }
    bool started = esp_wifi_set_storage(WIFI_STORAGE_RAM) == ESP_OK &&
        esp_wifi_set_mode(WIFI_MODE_APSTA) == ESP_OK && esp_wifi_set_config(WIFI_IF_AP, &ap) == ESP_OK &&
        esp_wifi_set_bandwidth(WIFI_IF_AP, WIFI_BW_HT20) == ESP_OK &&
        esp_wifi_start() == ESP_OK;
    mbedtls_platform_zeroize(&ap, sizeof(ap));
    return started ? access_point : NULL;
}

static void BeginSetup(bool over_usb, bool welcome)
{
    if (status.setup_active || !settings)
        return;
    esp_netif_ip_info_t previous = {0};
    unsigned preferred = status.phase == NETWORK_ONLINE ? active_slot : NETWORK_HOME_SLOTS;
    uint8_t channel = 1;
    if (!over_usb && status.phase == NETWORK_ONLINE) {
        wifi_second_chan_t secondary;
        if (esp_wifi_get_channel(&channel, &secondary) != ESP_OK || !channel) {
            channel = 1;
            preferred = NETWORK_HOME_SLOTS;
        }
    }
    if (over_usb && station && status.phase == NETWORK_ONLINE)
        esp_netif_get_ip_info(station, &previous);
    status.setup_conflict = false;

    if (driver_ready && !StopRadio(false)) {
        status.phase = NETWORK_ERROR;
        status.setup_failed = true;
        return;
    }
    if (!InitDriver(!over_usb) || !(station = CreateNetif(false)) ||
        (over_usb && (esp_wifi_set_mode(WIFI_MODE_STA) != ESP_OK || esp_wifi_start() != ESP_OK))) {
        Fail();
        status.setup_failed = true;
        return;
    }

    setup_info.usb = over_usb;
    esp_netif_t *transport = over_usb ? UsbSetup_Start(&previous) : StartSetupAp(channel);
    bool started = transport && SetupPortal_Start(transport, &setup_info, welcome);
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
    setup_waiting_for_phone = !over_usb && status.enabled;
    setup_home_slot = preferred;
    if (over_usb && status.enabled)
        ConnectFrom(preferred);
}

/* Неудачная попытка освобождает временный пароль и возвращает прежнюю станцию. */
static void RejectCandidate(void)
{
    Disconnect();
    status.setup_connecting = false;
    status.setup_failed = true;
    status.phase = NETWORK_SETUP;
    connect_at = 0;
    tried_slots = failures = 0;
    mbedtls_platform_zeroize(&candidate, sizeof(candidate));
    if (status.enabled)
        ConnectFrom(active_slot);
}

/* Принятые браузером данные до DHCP живут только в RAM драйвера. */
static void ApplyCredentials(const PendingStation_t *pending)
{
    if (status.setup_connecting)
        return;
    status.setup_serial = pending->serial;
    if (!status.setup_active || Now() >= setup_until) {
        status.setup_failed = true;
        return;
    }
    setup_until = Now() + SETUP_MS;
    setup_waiting_for_phone = false;
    status.setup_connecting = true;
    status.setup_failed = false;
    status.phase = NETWORK_SETUP;
    connect_at = Now() + CONNECT_MS;
    candidate = *pending;
    Disconnect();
    if (!SetStation(&candidate.station) || esp_wifi_connect() != ESP_OK)
        RejectCandidate();
}

/* DHCP подтверждает адрес именно той сети, которую прислал браузер. */
static bool AcceptCandidate(void)
{
    if (!StationMatches(&candidate.station))
        return false;

    StationList_t record = saved_stations;
    record.flags = CONFIGURED | ENABLED;
    record.stations[candidate.slot] = candidate.station;
    bool saved = SaveHomeNetworks(&record);
    mbedtls_platform_zeroize(&record, sizeof(record));
    if (!saved) {
        RejectCandidate();
        return false;
    }
    active_slot = candidate.slot;
    mbedtls_platform_zeroize(&candidate, sizeof(candidate));
    connect_at = 0;
    tried_slots = failures = 0;
    status.setup_connecting = false;
    status.phase = NETWORK_ONLINE;
    return true;
}

/* Уход с экрана закрывает портал, подтвержденная станция продолжает работу */
static void CancelSetup(void)
{
    if (!status.setup_active)
        return;
    if (status.setup_connecting)
        RejectCandidate();
    if (!status.enabled) {
        status.phase = StopRadio(!status.configured) ?
            (status.configured ? NETWORK_OFF : NETWORK_NEEDS_SETUP) : NETWORK_ERROR;
        return;
    }

    bool waiting_for_phone = setup_waiting_for_phone;
    EndSetup();
    if (waiting_for_phone)
        ConnectFrom(setup_home_slot);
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
            if (SaveEnabled(true))
                StartStation();
            else
                status.phase = NETWORK_ERROR;
        }
        break;
    case NETWORK_DISABLE: {
        bool saved = SaveEnabled(false);
        bool stopped = StopRadio(!status.configured && driver_ready);
        status.phase = saved && stopped ? NETWORK_OFF : NETWORK_ERROR;
        break;
    }
    case NETWORK_BEGIN_SETUP:
        BeginSetup(false, false);
        break;
    case NETWORK_BEGIN_USB_SETUP:
        BeginSetup(true, false);
        break;
    case NETWORK_BEGIN_WELCOME_SETUP:
        BeginSetup(false, true);
        break;
    case NETWORK_SETUP_BROWSER_READY:
        if (status.setup_active && setup_waiting_for_phone && setup_info.phone_connected &&
            setup_home_slot < NETWORK_HOME_SLOTS) {
            setup_waiting_for_phone = false;
            ConnectFrom(setup_home_slot);
        }
        break;
    case NETWORK_CANCEL_SETUP:
        CancelSetup();
        break;
    case NETWORK_FORGET: {
        bool forgotten = ForgetStations();
        bool ready = !status.configured && InitDriver(false);
        bool stopped = StopRadio(ready);
        status.phase = forgotten && ready && stopped ? NETWORK_NEEDS_SETUP : NETWORK_ERROR;
        break;
    }
    }
}

static void HandleMessage(Message_t message)
{
    if (message.type == RESTART) {
        EndSetup();
        OtaBoot_PrepareRestart();
        DiagnosticLog_Restart("network_restart");
        esp_restart();
    }
    if (message.type == TRAFFIC_WAKE)
        return;
    if (message.type == AP_LEASE) {
        if (status.setup_active && access_point == (esp_netif_t *)message.value) {
            setup_info.phone_connected = true;
            xQueueOverwrite(setup_snapshots, &setup_info);
        }
        return;
    }
    if (message.type == DISCONNECTED) {
        bool expected = local_disconnect && message.value == WIFI_REASON_ASSOC_LEAVE;
        local_disconnect = false;
        if (expected)
            return;
        ESP_LOGW("net", "Station disconnected reason=%lu", (unsigned long)message.value);
    }

    bool station_ip = message.type == IP_READY && station && station == (esp_netif_t *)message.value;
    bool confirmed = false;
    if (message.type == COMMAND)
        Command((NetworkCommand_t)message.value);
    else if (message.type == CREDENTIALS) {
        PendingStation_t *incoming = (PendingStation_t *)message.value;
        ApplyCredentials(incoming);
        mbedtls_platform_zeroize(incoming, sizeof(*incoming));
        free(incoming);
        xQueueOverwrite(snapshots, &status);
        atomic_store(&credentials_pending, false);
    }
    else if (status.setup_connecting) {
        if (station_ip)
            confirmed = AcceptCandidate();
        else if (message.type == DISCONNECTED)
            RejectCandidate();
    }
    else if (status.enabled && driver_ready) {
        if (station_ip && (status.phase == NETWORK_CONNECTING || status.phase == NETWORK_ONLINE) &&
            HasStation(active_slot) && StationMatches(&saved_stations.stations[active_slot])) {
            confirmed = true;
            connect_at = 0;
            tried_slots = failures = 0;
            status.phase = NETWORK_ONLINE;
        }
        else if (message.type == DISCONNECTED &&
            (status.phase == NETWORK_CONNECTING || status.phase == NETWORK_ONLINE))
            ConnectNext();
    }

    /* Новый DHCP меняет сеть станции. Адрес открытого портала остается прежним до закрытия. */
    if (confirmed)
        local_disconnect = false;
    if (confirmed && status.setup_active && setup_info.usb) {
        esp_netif_ip_info_t address;
        if (esp_netif_get_ip_info(station, &address) == ESP_OK && UsbSetup_Conflicts(&address)) {
            EndSetup();
            status.setup_conflict = true;
        }
    }
}

static void HomeSnapshot(void)
{
    unsigned preferred = active_slot;
    for (unsigned slot = 0; slot < NETWORK_HOME_SLOTS; ++slot) {
        const char *name = (const char *)saved_stations.stations[slot].ssid;
        snprintf(status.home_networks[slot], NETWORK_HOME_SSID_BYTES, "%.*s", SSID_BYTES, name);
        if (HasStation(slot) && !HasStation(preferred))
            preferred = slot;
    }

    status.home_ssid[0] = '\0';
    status.home_ip[0] = '\0';
    if (HasStation(preferred))
        snprintf(status.home_ssid, sizeof(status.home_ssid), "%s", status.home_networks[preferred]);
    if (status.phase == NETWORK_ONLINE && station) {
        esp_netif_ip_info_t address;
        if (esp_netif_get_ip_info(station, &address) == ESP_OK && address.ip.addr)
            snprintf(status.home_ip, sizeof(status.home_ip), IPSTR, IP2STR(&address.ip));
    }
}

/* Сокет стартует после события подъема интерфейса точки доступа. */
static void PollCaptiveDns(void)
{
    if (!status.setup_active || !access_point)
        return;
    wifi_sta_list_t clients;
    if (setup_info.phone_connected && esp_wifi_ap_get_sta_list(&clients) == ESP_OK && !clients.num) {
        setup_info.phone_connected = false;
        xQueueOverwrite(setup_snapshots, &setup_info);
    }
    if (!captive_dns_ready && esp_netif_is_netif_up(access_point)) {
        esp_netif_ip_info_t address;
        captive_dns_ready = esp_netif_get_ip_info(access_point, &address) == ESP_OK &&
            SetupCaptiveDns_Start(access_point, address.ip.addr);
        if (captive_dns_ready && !setup_info.named) {
            setup_info.named = true;
            xQueueOverwrite(setup_snapshots, &setup_info);
        }
    }
    if (captive_dns_ready)
        SetupCaptiveDns_Poll();
}

/* При остановленной сети владелец спит до команды без периодического опроса */
static void NetworkTask(void *unused)
{
    if (nvs_open("petboxnet", NVS_READWRITE, &settings) == ESP_OK) {
        esp_err_t read = LoadStations();
        if (read != ESP_OK && read != ESP_ERR_NVS_NOT_FOUND)
            status.phase = NETWORK_ERROR;
    }
    else
        status.phase = NETWORK_ERROR;

    status.initialized = true;
    if (status.enabled)
        StartStation();
    NetworkPhase_t previous_phase = NETWORK_OFF;
    int64_t next_signal_report = 0;
    for (;;) {
        UpdateWifiPower();
        int64_t clock_retry_at = NetworkClock_Update(status.phase == NETWORK_ONLINE, Now());
        HomeSnapshot();
        xQueueOverwrite(snapshots, &status);
        if (previous_phase != status.phase) {
            ESP_LOGI("net", "Phase %u -> %u", (unsigned)previous_phase, (unsigned)status.phase);
            previous_phase = status.phase;
            next_signal_report = 0;
        }
        if (status.phase == NETWORK_ONLINE && Now() >= next_signal_report) {
            wifi_ap_record_t ap;
            if (esp_wifi_sta_get_ap_info(&ap) == ESP_OK)
                ESP_LOGI("net", "Station signal RSSI=%d dBm channel=%u", (int)ap.rssi, (unsigned)ap.primary);
            next_signal_report = Now() + 60000;
        }
        int64_t deadline = setup_until && (!connect_at || setup_until < connect_at) ? setup_until : connect_at;
        if (clock_retry_at && (!deadline || clock_retry_at < deadline))
            deadline = clock_retry_at;
        if (status.phase == NETWORK_ONLINE && (!deadline || next_signal_report < deadline))
            deadline = next_signal_report;
        int64_t remaining = deadline - Now();
        TickType_t wait = !deadline ? portMAX_DELAY : remaining <= 0 ? 0 : pdMS_TO_TICKS(remaining);
        if (status.setup_active && access_point && wait > pdMS_TO_TICKS(100))
            wait = pdMS_TO_TICKS(100);
        Message_t message;
        if (xQueueReceive(messages, &message, wait) == pdTRUE)
            HandleMessage(message);
        if (atomic_exchange(&overflow, false))
            Fail();
        PollCaptiveDns();

        int64_t now = Now();
        if (setup_until && now >= setup_until)
            CancelSetup();
        if (connect_at && now >= connect_at) {
            if (status.setup_connecting)
                RejectCandidate();
            else if (status.phase == NETWORK_CONNECTING) {
                Disconnect();
                ConnectNext();
            }
            else if (status.phase == NETWORK_RETRY)
                ConnectFrom(0);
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
    atomic_store_explicit(&network_init_failed, true, memory_order_release);
    return false;
}

bool Network_Request(NetworkCommand_t command)
{
    Message_t message = {COMMAND, (uintptr_t)command};
    return messages && xQueueSend(messages, &message, 0) == pdTRUE;
}

/* Сетевая задача возвращает USB Serial/JTAG до перезапуска. */
void Network_Restart(void)
{
    const Message_t message = {RESTART, 0};
    if (!messages || xQueueSendToFront(messages, &message, portMAX_DELAY) != pdTRUE) {
        OtaBoot_PrepareRestart();
        DiagnosticLog_Restart("network_restart_fallback");
        esp_restart();
    }
}

/* Сетевой поток видит последнее состояние каждого владельца передачи. */
static void SetTrafficActive(atomic_bool *service, bool active)
{
    if (atomic_exchange(service, active) == active || !messages)
        return;

    /* Заполненная очередь уже будит владельца, последнее значение хранится отдельно. */
    const Message_t wake = {TRAFFIC_WAKE, 0};
    xQueueSend(messages, &wake, 0);
}

void Network_RadioActive(bool active)
{
    SetTrafficActive(&radio_active, active);
}

void Network_SpeechActive(bool active)
{
    SetTrafficActive(&speech_active, active);
}

/* SSID и пароль передаются ровно один раз и освобождаются сетевой задачей. */
bool Network_SetupNetwork(unsigned slot, const char *ssid, const char *password, uint32_t *serial)
{
    if (slot >= NETWORK_HOME_SLOTS || !ssid || !password || !messages)
        return false;
    size_t name_bytes = strnlen(ssid, SSID_BYTES + 1);
    size_t key_bytes = strnlen(password, PASSWORD_BYTES + 1);
    if (name_bytes > SSID_BYTES || key_bytes > PASSWORD_BYTES || (key_bytes && key_bytes < 8))
        return false;
    // Случайные пробелы в конце имени не входят в параметры подключения.
    while (name_bytes && ssid[name_bytes - 1] == ' ')
        --name_bytes;
    if (!name_bytes)
        return false;
    if (key_bytes == PASSWORD_BYTES && strspn(password, "0123456789ABCDEFabcdef") != PASSWORD_BYTES)
        return false;
    if (atomic_exchange(&credentials_pending, true))
        return false;
    NetworkStatus_t state;
    Network_Status(&state);
    if (!state.setup_active || state.setup_connecting) {
        atomic_store(&credentials_pending, false);
        return false;
    }

    PendingStation_t *next = calloc(1, sizeof(*next));
    if (next) {
        if (++credentials_serial == 0)
            ++credentials_serial;
        *serial = credentials_serial;
        next->slot = slot;
        next->serial = *serial;
        memcpy(next->station.ssid, ssid, name_bytes);
        memcpy(next->station.password, password, key_bytes);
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
    if (atomic_load_explicit(&network_init_failed, memory_order_acquire)) {
        snapshot->initialized = true;
        snapshot->phase = NETWORK_ERROR;
        return;
    }
    if (snapshots)
        xQueuePeek(snapshots, snapshot, 0);
}

int Network_SetupQr(const NetworkSetupInfo_t *info, const char *path, char *payload, size_t capacity)
{
    bool wifi = !info->usb && !info->phone_connected;
    if (wifi ? !info->ssid[0] || !info->key[0] : !info->host[0])
        return 0;
    int bytes = wifi ? snprintf(payload, capacity, "WIFI:T:WPA;S:%s;P:%s;;", info->ssid, info->key) :
        snprintf(payload, capacity, "http://%s%s", info->host, path);
    return bytes > 0 && (size_t)bytes < capacity ? bytes : 0;
}

bool Network_SetupInfo(NetworkSetupInfo_t *snapshot)
{
    *snapshot = (NetworkSetupInfo_t){0};
    return setup_snapshots && xQueuePeek(setup_snapshots, snapshot, 0) == pdTRUE && snapshot->host[0];
}
