#include "network.h"
#include "network_clock.h"
#include "setup_portal.h"

#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include "esp_event.h"
#include "esp_netif.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "esp_wifi_default.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "nvs.h"
#include "wifi_provisioning/manager.h"
#include "wifi_provisioning/scheme_softap.h"

enum { CONFIGURED = 1u, ENABLED = 2u, SETUP_MS = 120000, CONNECT_MS = 15000 };

typedef enum {
    COMMAND, IP_READY, DISCONNECTED, SETUP_FAILED, SETUP_ACCEPTED, SETUP_ENDED
} MessageType_t;

typedef struct {
    MessageType_t type; // Команда или событие стека
    uintptr_t value;    // Команда, причина отсоединения, интерфейс или номер сеанса по type
} Message_t;

static QueueHandle_t messages, snapshots, setup_snapshots;
static atomic_bool overflow;
static NetworkStatus_t status;
static NetworkSetupInfo_t setup_info;
static nvs_handle_t settings;
static esp_netif_t *station, *access_point;
static bool stack_ready, driver_ready, manager_ready;
static uintptr_t setup_serial;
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

static void SetupEvent(void *context, wifi_prov_cb_event_t event, void *data)
{
    if (event == WIFI_PROV_CRED_FAIL)
        Post(SETUP_FAILED, (uintptr_t)context);
    else if (event == WIFI_PROV_CRED_SUCCESS)
        Post(SETUP_ACCEPTED, (uintptr_t)context);
    else if (event == WIFI_PROV_END)
        Post(SETUP_ENDED, (uintptr_t)context);
}

/* Флаг успешной настройки отделен от данных станции в NVS драйвера */
static bool SaveFlags(bool configured, bool enabled)
{
    uint8_t value = (configured ? CONFIGURED : 0) | (enabled ? ENABLED : 0);
    if (!settings || nvs_set_u8(settings, "flags", value) != ESP_OK || nvs_commit(settings) != ESP_OK)
        return false;
    status.configured = configured;
    status.enabled = enabled;
    return true;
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
    NetworkSetupInfo_t empty = {0};
    xQueueOverwrite(setup_snapshots, &empty);
}

/* Конец сеанса освобождает временную точку, оставляя станцию доступной */
static void EndSetup(void)
{
    HideSetup();
    setup_until = 0;
    if (manager_ready) {
        manager_ready = false;
        wifi_prov_mgr_deinit();
    }
    SetupPortal_Stop();
    setup_info = (NetworkSetupInfo_t){0};
    esp_netif_destroy_default_wifi(access_point);
    access_point = NULL;
}

/* Отключение освобождает драйвер и интерфейсы, общая служба lwIP остается */
static bool StopRadio(bool forget)
{
    EndSetup();
    connect_at = 0;
    failures = auth_failures = 0;
    if (!driver_ready)
        return !forget;
    esp_err_t stopped = esp_wifi_stop();
    bool erased = !forget || esp_wifi_restore() == ESP_OK;
    esp_netif_destroy_default_wifi(station);
    station = NULL;
    driver_ready = esp_wifi_deinit() != ESP_OK;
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
    if (esp_wifi_connect() != ESP_OK)
        Retry(0);
}

static void StartStation(void)
{
    if (!InitDriver() || !(station = CreateNetif(false)) ||
        esp_wifi_set_mode(WIFI_MODE_STA) != ESP_OK || esp_wifi_start() != ESP_OK) {
        Fail();
        return;
    }
    Connect();
}

/* Имена и два независимых секрета живут в пределах одного активного сеанса */
static void RandomSecret(char *out, unsigned length)
{
    static const char alphabet[] = "ABCDEFGHJKLMNPQRSTUVWXYZ23456789";
    for (unsigned index = 0; index + 1 < length; ++index)
        out[index] = alphabet[esp_random() & 31u];
    out[length - 1] = '\0';
}

static void BeginSetup(void)
{
    if (manager_ready || status.configured || !settings)
        return;
    if (!InitDriver() || !(station = CreateNetif(false)) || !(access_point = CreateNetif(true)) ||
        esp_wifi_set_mode(WIFI_MODE_STA) != ESP_OK || esp_wifi_start() != ESP_OK) {
        Fail();
        return;
    }

    /* Активное радио дает энтропию без вмешательства в измерительный АЦП */
    snprintf(setup_info.ssid, sizeof(setup_info.ssid), "PetBox-%04X", (unsigned)(esp_random() & 0xffff));
    RandomSecret(setup_info.key, sizeof(setup_info.key));
    RandomSecret(setup_info.proof, sizeof(setup_info.proof));
    if (esp_wifi_stop() != ESP_OK) {
        Fail();
        return;
    }

    ++setup_serial;
    wifi_prov_mgr_config_t config = {
        .scheme = wifi_prov_scheme_softap,
        .scheme_event_handler = WIFI_PROV_EVENT_HANDLER_NONE,
        .app_event_handler = { .event_cb = SetupEvent, .user_data = (void *)setup_serial },
        .wifi_prov_conn_cfg = { .wifi_conn_attempts = 2 }
    };
    manager_ready = wifi_prov_mgr_init(config) == ESP_OK;
    if (manager_ready)
        SetupPortal_Start(access_point, setup_info.proof, setup_info.host);
    if (!manager_ready || wifi_prov_mgr_start_provisioning(WIFI_PROV_SECURITY_1,
        setup_info.proof, setup_info.ssid, setup_info.key) != ESP_OK) {
        Fail();
        return;
    }
    setup_until = Now() + SETUP_MS;
    status.phase = NETWORK_SETUP;
    SetupPortal_Visible(setup_info.host[0] != '\0');
    xQueueOverwrite(setup_snapshots, &setup_info);
}

/* Уход с экрана закрывает портал, подтвержденная станция продолжает работу */
static void CancelSetup(void)
{
    if (!manager_ready)
        return;
    if (!status.configured) {
        status.phase = StopRadio(true) ? NETWORK_NEEDS_SETUP : NETWORK_ERROR;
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
            if (!manager_ready)
                status.phase = NETWORK_NEEDS_SETUP;
            break;
        }
        if (!manager_ready && !driver_ready) {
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
        BeginSetup();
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

/* Менеджер подтверждает настройку только после получения адреса DHCP */
static void SetupMessage(Message_t message)
{
    if (!manager_ready || message.value != setup_serial)
        return;
    if (message.type == SETUP_ACCEPTED && !status.configured && Now() < setup_until) {
        if (!SaveFlags(true, true)) {
            Fail();
            return;
        }
        HideSetup();
        status.phase = NETWORK_ONLINE;
    }
    else if (message.type == SETUP_FAILED && !status.configured) {
        if (wifi_prov_mgr_reset_sm_state_on_failure() != ESP_OK)
            Fail();
    }
    else if (message.type == SETUP_ENDED) {
        if (!status.configured) {
            Fail();
            return;
        }
        CancelSetup();
    }
}

static void HandleMessage(Message_t message)
{
    if (message.type == COMMAND)
        Command((NetworkCommand_t)message.value);
    else if (message.type >= SETUP_FAILED)
        SetupMessage(message);
    else if (!manager_ready && status.enabled && driver_ready) {
        if (message.type == IP_READY && station == (esp_netif_t *)message.value && status.phase == NETWORK_CONNECTING) {
            connect_at = 0;
            failures = auth_failures = 0;
            status.phase = NETWORK_ONLINE;
        }
        else if (message.type == DISCONNECTED &&
            (status.phase == NETWORK_CONNECTING || status.phase == NETWORK_ONLINE))
            Retry((unsigned)message.value);
    }
}

/* При остановленной сети владелец спит до команды без периодического опроса */
static void NetworkTask(void *unused)
{
    uint8_t flags = 0;
    if (nvs_open("petboxnet", NVS_READWRITE, &settings) == ESP_OK) {
        esp_err_t read = nvs_get_u8(settings, "flags", &flags);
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
        NetworkClock_Update(status.phase == NETWORK_ONLINE && !manager_ready);
        xQueueOverwrite(snapshots, &status);
        int64_t deadline = setup_until ? setup_until : connect_at;
        int64_t remaining = deadline - Now();
        TickType_t wait = !deadline ? portMAX_DELAY : remaining <= 0 ? 0 : pdMS_TO_TICKS(remaining);
        Message_t message;
        if (xQueueReceive(messages, &message, wait) == pdTRUE)
            HandleMessage(message);
        if (atomic_exchange(&overflow, false))
            Fail();

        int64_t now = Now();
        if (setup_until && now >= setup_until) {
            if (status.configured)
                SetupMessage((Message_t){SETUP_ENDED, setup_serial});
            else
                Fail();
        }
        if (connect_at && now >= connect_at) {
            if (status.phase == NETWORK_CONNECTING) {
                esp_wifi_disconnect();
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

void Network_Status(NetworkStatus_t *snapshot)
{
    *snapshot = (NetworkStatus_t){0};
    if (snapshots)
        xQueuePeek(snapshots, snapshot, 0);
}

bool Network_SetupInfo(NetworkSetupInfo_t *snapshot)
{
    *snapshot = (NetworkSetupInfo_t){0};
    return setup_snapshots && xQueuePeek(setup_snapshots, snapshot, 0) == pdTRUE && snapshot->ssid[0];
}
