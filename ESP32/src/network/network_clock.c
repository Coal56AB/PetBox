#include "network_clock.h"

#include <stdatomic.h>
#include "esp_netif_sntp.h"

static bool was_online, sntp_ready;
static atomic_bool receiving;
static _Atomic uint32_t published_serial;
static uint32_t last_serial;

/* Границы эпохи совпадают с календарем устройства, 2000-2099 годы */
static bool ValidTime(time_t utc)
{
    return utc >= INT64_C(946684800) && utc < INT64_C(4102444800);
}

/* Задача TCP/IP публикует новый номер после обновления системного времени */
static void SyncTime(struct timeval *value)
{
    if (!atomic_load_explicit(&receiving, memory_order_relaxed))
        return;
    if (!ValidTime(value->tv_sec)) {
        atomic_store_explicit(&published_serial, 0, memory_order_release);
        return;
    }

    ++last_serial;
    if (!last_serial)
        ++last_serial;
    atomic_store_explicit(&published_serial, last_serial, memory_order_release);
}

/* Повторный запуск следует за новым IP, ожидание ответа находится внутри lwIP */
void NetworkClock_Update(bool online)
{
    if (online == was_online)
        return;
    was_online = online;
    if (!online) {
        atomic_store_explicit(&receiving, false, memory_order_relaxed);
        if (sntp_ready) {
            esp_netif_sntp_deinit();
            sntp_ready = false;
        }
        return;
    }

    esp_sntp_config_t config = ESP_NETIF_SNTP_DEFAULT_CONFIG("pool.ntp.org");
    config.wait_for_sync = false;
    config.sync_cb = SyncTime;
    atomic_store_explicit(&receiving, true, memory_order_relaxed);
    sntp_ready = esp_netif_sntp_init(&config) == ESP_OK;
    if (!sntp_ready)
        atomic_store_explicit(&receiving, false, memory_order_relaxed);
}

/* После разрыва связи системные часы продолжают отсчет от принятого времени */
bool NetworkClock_Now(time_t *utc, uint32_t *serial)
{
    uint32_t confirmed = atomic_load_explicit(&published_serial, memory_order_acquire);
    if (!confirmed)
        return false;
    time_t now = time(NULL);
    if (!ValidTime(now) || confirmed != atomic_load_explicit(&published_serial, memory_order_acquire))
        return false;
    *utc = now;
    *serial = confirmed;
    return true;
}
