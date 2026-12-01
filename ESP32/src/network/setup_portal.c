#include "setup_portal.h"

#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include "audio/audio.h"
#include "esp_http_server.h"
#include "lwip/sockets.h"
#include "mbedtls/base64.h"
#include "mbedtls/constant_time.h"
#include "mbedtls/platform_util.h"
#include "sensors/services.h"

enum { AUTH_BYTES = 48 }; // Размер заголовка Basic вместе с завершающим нулем, байты
enum { PORTAL_PORT = 8080, PORTAL_CONTROL_PORT = 32769 }; // Порты страницы и ее внутреннего сигнала

static httpd_handle_t server;
static atomic_bool visible;
static esp_netif_ip_info_t local;
static char authorization[AUTH_BYTES]; // Ожидаемые байты заголовка активного сеанса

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

/* HTTP-сервер слушает все адреса, но принимает сокеты временной подсети. */
static esp_err_t AcceptLocal(httpd_handle_t instance, int socket)
{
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
    return ESP_OK;
}

/* Страница принимает ключ временной точки. */
static bool Authorized(httpd_req_t *request)
{
    size_t length = strlen(authorization);
    char header[AUTH_BYTES];
    return httpd_req_get_hdr_value_len(request, "Authorization") == length &&
        httpd_req_get_hdr_value_str(request, "Authorization", header, sizeof(header)) == ESP_OK &&
        mbedtls_ct_memcmp(header, authorization, length) == 0;
}

/* Страница читает снимки без доступа к драйверам. */
static esp_err_t ShowStatus(httpd_req_t *request)
{
    httpd_resp_set_hdr(request, "Cache-Control", "no-store");
    if (!atomic_load_explicit(&visible, memory_order_acquire)) {
        httpd_resp_set_status(request, "404 Not Found");
        return httpd_resp_sendstr(request, "Not found");
    }
    if (!Authorized(request)) {
        httpd_resp_set_status(request, "401 Unauthorized");
        httpd_resp_set_hdr(request, "WWW-Authenticate", "Basic realm=\"PetBox\"");
        return httpd_resp_sendstr(request, "PetBox");
    }
    AudioStatus_t audio;
    Sensors_t sensors;
    Audio_Status(&audio);
    Services_Read(&sensors);

    char battery[16];
    if (sensors.battery.mode == BAT_CONNECTED)
        snprintf(battery, sizeof(battery), "%d%%", sensors.battery.percent);
    else
        snprintf(battery, sizeof(battery), "%s", sensors.battery.mode == BAT_USB_ONLY ? "USB" : "—");

    char body[1460];
    int bytes = snprintf(body, sizeof(body),
        "<!doctype html><html lang=ru><meta charset=utf-8><meta name=viewport content=\"width=device-width,initial-scale=1\">"
        "<title>PetBox</title><style>"
        "*{box-sizing:border-box}body{margin:0;background:#142932;color:#f3f2db;font:18px system-ui}"
        "main{max-width:34rem;margin:10vh auto;padding:0 1.25rem}h1{font-size:2.1rem;margin:0 0 .4rem}"
        "p{color:#9fe5cd;margin:0 0 1.5rem}dl{background:#254652;padding:0 1rem;border-radius:1rem}"
        "dl div{display:flex;justify-content:space-between;gap:1rem;padding:1rem 0}"
        "dl div+div{border-top:1px solid #42616a}dd{color:#9fe5cd;margin:0;text-align:right}"
        "</style><main><h1>PetBox</h1><p>Настройка Wi-Fi</p>"
        "<dl><div><dt>Питание</dt><dd>%s</dd></div>"
        "<div><dt>Звук</dt><dd>%s</dd></div><div><dt>microSD</dt><dd>%s</dd></div></dl></main></html>",
        battery, audio.ready ? "Готов" : "Недоступен", audio.card ? "Подключена" : "Не найдена");
    if (bytes < 0 || bytes >= (int)sizeof(body))
        return httpd_resp_send_err(request, HTTPD_500_INTERNAL_SERVER_ERROR, NULL);
    httpd_resp_set_type(request, "text/html; charset=utf-8");
    httpd_resp_set_hdr(request, "Content-Security-Policy", "default-src 'none'; style-src 'unsafe-inline'; frame-ancestors 'none'");
    return httpd_resp_send(request, body, bytes);
}

bool SetupPortal_Start(esp_netif_t *access_point, const char *key, char host[NETWORK_SETUP_HOST_BYTES])
{
    if (server || esp_netif_get_ip_info(access_point, &local) != ESP_OK || !local.ip.addr)
        return false;
    char pair[24];
    int bytes = snprintf(pair, sizeof(pair), "petbox:%s", key);
    if (bytes < 0 || bytes >= (int)sizeof(pair))
        return false;
    memcpy(authorization, "Basic ", 6);
    size_t encoded;
    int error = mbedtls_base64_encode((unsigned char *)authorization + 6, sizeof(authorization) - 6, &encoded,
        (const unsigned char *)pair, bytes);
    mbedtls_platform_zeroize(pair, sizeof(pair));
    if (error)
        return false;

    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    config.server_port = PORTAL_PORT;
    config.ctrl_port = PORTAL_CONTROL_PORT;
    config.open_fn = AcceptLocal;
    config.max_open_sockets = 1;
    config.lru_purge_enable = true;
    const httpd_uri_t root = { .uri = "/", .method = HTTP_GET, .handler = ShowStatus };
    if (httpd_start(&server, &config) != ESP_OK ||
        httpd_register_uri_handler(server, &root) != ESP_OK) {
        SetupPortal_Stop();
        return false;
    }
    snprintf(host, NETWORK_SETUP_HOST_BYTES, IPSTR ":%u", IP2STR(&local.ip), (unsigned)PORTAL_PORT);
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
    }
    mbedtls_platform_zeroize(authorization, sizeof(authorization));
}
