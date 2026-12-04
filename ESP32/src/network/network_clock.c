#include "network_clock.h"

#include <stdatomic.h>
#include "esp_netif_sntp.h"

enum { SNTP_INIT_RETRY_MS = 5000, SNTP_FIRST_SERVER_MS = 12000 }; // Сроки инициализации и первого ответа, мс
static bool sntp_ready;
static bool fallback; // Первая попытка ещё не подтвердила часы
static int64_t retry_at_ms;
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

/* Сбой выделения службы оставляет повтор владельцу сети. Ответы обслуживает lwIP. */
int64_t NetworkClock_Update(bool online, int64_t now_ms)
{
    if (!online) {
        retry_at_ms = 0;
        fallback = false;
        atomic_store_explicit(&receiving, false, memory_order_relaxed);
        if (sntp_ready) {
            esp_netif_sntp_deinit();
            sntp_ready = false;
        }
        return 0;
    }
    bool confirmed = atomic_load_explicit(&published_serial, memory_order_acquire) != 0;
    if (sntp_ready) {
        if (confirmed)
            retry_at_ms = 0;
        if (!retry_at_ms || now_ms < retry_at_ms)
            return retry_at_ms;
        // На холодном старте второй сервер отвечает независимо от первого DNS-адреса.
        atomic_store_explicit(&receiving, false, memory_order_relaxed);
        esp_netif_sntp_deinit();
        sntp_ready = false;
        fallback = true;
    } else if (now_ms < retry_at_ms)
        return retry_at_ms;

    const char *server = fallback ? "time.cloudflare.com" : "pool.ntp.org";
    esp_sntp_config_t config = ESP_NETIF_SNTP_DEFAULT_CONFIG(server);
    config.wait_for_sync = false;
    config.sync_cb = SyncTime;
    atomic_store_explicit(&receiving, true, memory_order_relaxed);
    sntp_ready = esp_netif_sntp_init(&config) == ESP_OK;
    if (!sntp_ready) {
        retry_at_ms = now_ms + SNTP_INIT_RETRY_MS;
        atomic_store_explicit(&receiving, false, memory_order_relaxed);
    } else if (!fallback && !confirmed)
        retry_at_ms = now_ms + SNTP_FIRST_SERVER_MS;
    else
        retry_at_ms = 0;
    return retry_at_ms;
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
