#include "network/usb_setup.h"

#if USB_SETUP_AVAILABLE

#include "esp_check.h"
#include "esp_mac.h"
#include "esp_netif_net_stack.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "hal/usb_serial_jtag_hal.h"
#include "lwip/pbuf.h"
#include "lwip/tcpip.h"
#include "tinyusb_default_config.h"
#include "tinyusb_net.h"
#include "tusb.h"

#include "network/usb_setup_descriptors.h"

static const char *tag = "usb_setup";
static esp_netif_t *usb_netif;
static SemaphoreHandle_t receive_gate;
static bool driver_installed;
static bool net_initialized;
static bool netif_started;

/* Передача из потока lwIP завершается до возврата исходного буфера. */
static esp_err_t Transmit(void *context, void *buffer, size_t length)
{
    return tinyusb_net_send_sync(buffer, length, NULL, pdMS_TO_TICKS(50));
}

/* Сетевой буфер сохраняется независимо от времени жизни интерфейса. */
static esp_err_t Receive(void *buffer, uint16_t length, void *context)
{
    if (!length || xSemaphoreTake(receive_gate, 0) != pdTRUE)
        return ESP_OK;

    struct pbuf *frame = pbuf_alloc(PBUF_RAW, length, PBUF_RAM);
    esp_err_t error = ESP_ERR_NO_MEM;
    if (frame) {
        struct netif *interface = esp_netif_get_netif_impl(context);
        if (pbuf_take(frame, buffer, length) == ERR_OK && tcpip_input(frame, interface) == ERR_OK)
            error = ESP_OK;
        else
            pbuf_free(frame);
    }
    xSemaphoreGive(receive_gate);
    return error;
}

/* Общая маска описывает более широкий из двух сегментов. */
static bool AddressConflict(const esp_netif_ip_info_t *usb, const esp_netif_ip_info_t *station)
{
    uint32_t common_mask = usb->netmask.addr & station->netmask.addr;
    return (station->ip.addr && !((usb->ip.addr ^ station->ip.addr) & common_mask)) ||
        (station->gw.addr && !((usb->ip.addr ^ station->gw.addr) & usb->netmask.addr));
}

static bool SelectAddress(esp_netif_ip_info_t *address, const esp_netif_ip_info_t *station)
{
    static const char *const candidates[] = {"192.168.9.1", "172.31.251.1", "10.245.137.1"};
    *address = (esp_netif_ip_info_t){ .netmask = { .addr = ESP_IP4TOADDR(255, 255, 255, 0) } };
    for (unsigned index = 0; index < sizeof(candidates) / sizeof(*candidates); ++index) {
        address->ip.addr = esp_ip4addr_aton(candidates[index]);
        if (!AddressConflict(address, station))
            return true;
    }
    return false;
}

bool UsbSetup_Conflicts(const esp_netif_ip_info_t *station)
{
    esp_netif_ip_info_t address;
    return usb_netif && esp_netif_get_ip_info(usb_netif, &address) == ESP_OK &&
        AddressConflict(&address, station);
}

static esp_err_t StartNetif(uint8_t *host_mac, const esp_netif_ip_info_t *station)
{
    esp_netif_ip_info_t address;
    ESP_RETURN_ON_FALSE(SelectAddress(&address, station), ESP_ERR_INVALID_STATE, tag, "USB subnet");

    esp_netif_inherent_config_t base = {
        .flags = ESP_NETIF_DHCP_SERVER | ESP_NETIF_FLAG_AUTOUP,
        .ip_info = &address,
        .if_key = "PETBOX_USB",
        .if_desc = "usb",
        .route_prio = 0,
    };
    const esp_netif_driver_ifconfig_t driver = {
        .handle = &usb_netif,
        .transmit = Transmit,
    };
    const esp_netif_config_t config = {
        .base = &base,
        .driver = &driver,
        .stack = ESP_NETIF_NETSTACK_DEFAULT_ETH,
    };

    /* MAC адаптера ПК отличается от MAC устройства. */
    ESP_RETURN_ON_ERROR(esp_read_mac(base.mac, ESP_MAC_ETH), tag, "USB MAC");
    ESP_RETURN_ON_ERROR(esp_derive_local_mac(host_mac, base.mac), tag, "Host MAC");

    usb_netif = esp_netif_new(&config);
    ESP_RETURN_ON_FALSE(usb_netif, ESP_ERR_NO_MEM, tag, "USB netif");

    /* DHCP предоставляет адрес и маску, маршрут и DNS остаются у ПК. */
    uint8_t disabled = 0;
    ESP_RETURN_ON_ERROR(esp_netif_dhcps_option(usb_netif, ESP_NETIF_OP_SET,
                        ESP_NETIF_ROUTER_SOLICITATION_ADDRESS, &disabled, sizeof(disabled)), tag, "USB DHCP router");
    ESP_RETURN_ON_ERROR(esp_netif_dhcps_option(usb_netif, ESP_NETIF_OP_SET,
                        ESP_NETIF_DOMAIN_NAME_SERVER, &disabled, sizeof(disabled)), tag, "USB DHCP DNS");

    esp_netif_action_start(usb_netif, NULL, 0, NULL);
    netif_started = true;
    esp_netif_dhcp_status_t status;
    ESP_RETURN_ON_ERROR(esp_netif_dhcps_get_status(usb_netif, &status), tag, "USB DHCP status");
    return status == ESP_NETIF_DHCP_STARTED ? ESP_OK : ESP_FAIL;
}

esp_netif_t *UsbSetup_Start(const esp_netif_ip_info_t *station)
{
    if (usb_netif)
        return usb_netif;

    if (!receive_gate)
        receive_gate = xSemaphoreCreateMutex();
    if (!receive_gate)
        return NULL;

    tinyusb_net_config_t net = { .on_recv_callback = Receive };
    esp_err_t error = StartNetif(net.mac_addr, station);
    if (error == ESP_OK) {
        /* Пауза между отключением Serial/JTAG и появлением адаптера NCM. */
        usb_serial_jtag_ll_phy_enable_pad(false);
        vTaskDelay(pdMS_TO_TICKS(100));
        tinyusb_config_t driver = TINYUSB_DEFAULT_CONFIG();
        UsbSetup_Descriptors(&driver);
        error = tinyusb_driver_install(&driver);
        driver_installed = error == ESP_OK;
        if (!driver_installed)
            usb_serial_jtag_hal_phy_set_external(NULL, false);
    }

    if (error == ESP_OK) {
        net.user_context = usb_netif;
        error = tinyusb_net_init(&net);
        net_initialized = error == ESP_OK;
    }

    if (error != ESP_OK) {
        ESP_LOGE(tag, "USB setup: %s", esp_err_to_name(error));
        UsbSetup_Stop();
    }
    return usb_netif;
}

void UsbSetup_Stop(void)
{
    if (!usb_netif)
        return;

    /* Закрытый прием и остановка lwIP предшествуют демонтажу драйвера. */
    xSemaphoreTake(receive_gate, portMAX_DELAY);
    if (netif_started) {
        esp_netif_action_stop(usb_netif, NULL, 0, NULL);
        netif_started = false;
    }

    if (driver_installed) {
        tud_disconnect();
        ESP_ERROR_CHECK_WITHOUT_ABORT(tinyusb_driver_uninstall());
        driver_installed = false;
        if (net_initialized) {
            tinyusb_net_deinit();
            net_initialized = false;
        }
        vTaskDelay(pdMS_TO_TICKS(100));
        usb_serial_jtag_hal_phy_set_external(NULL, false);
    }

    esp_netif_destroy(usb_netif);
    usb_netif = NULL;
    xSemaphoreGive(receive_gate);
}

#else

esp_netif_t *UsbSetup_Start(const esp_netif_ip_info_t *station)
{
    return NULL;
}

bool UsbSetup_Conflicts(const esp_netif_ip_info_t *station)
{
    return false;
}

void UsbSetup_Stop(void)
{
}

#endif
