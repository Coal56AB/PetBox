#include "ota_update.h"
#include "sdkconfig.h"

#include <stdatomic.h>
#include <string.h>

#include "diagnostics/ota_boot.h"

#if CONFIG_SECURE_SIGNED_APPS_NO_SECURE_BOOT && CONFIG_SECURE_SIGNED_ON_UPDATE && CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE
#include "network.h"
#include "ota_https.h"
#include "ota_image.h"
#include "esp_image_format.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "spi_flash_mmap.h"

enum { FAILURE_SHIFT = 8, STATUS_MASK = (1u << FAILURE_SHIFT) - 1 };
static const char tag[] = "ota_update";
static const char *const urls[] = { // Адрес образа по каналу
    [OTA_STABLE] = CONFIG_PETBOX_OTA_STABLE_URL,
    [OTA_TEST] = CONFIG_PETBOX_OTA_TEST_URL
};
static atomic_uint update; // Фаза в младших битах, причина отказа со сдвигом FAILURE_SHIFT

/* Публикация связывает фазу с ее причиной одним атомарным значением. */
static unsigned Pack(OtaUpdateStatus_t status, OtaUpdateFailure_t failure)
{
    return (unsigned)status | ((unsigned)failure << FAILURE_SHIFT);
}

static bool Begin(void *context, size_t size)
{
    esp_err_t *error = context;
    *error = OtaImage_Begin(size);
    return *error == ESP_OK;
}

static bool Write(void *context, const void *data, size_t size)
{
    esp_err_t *error = context;
    *error = OtaImage_Write(data, size);
    return *error == ESP_OK;
}

/* Код несовпадения варианта появляется после проверки подписи в OtaImage_Finish. */
static OtaUpdateFailure_t Failure(NetworkHttpsResult_t network, esp_err_t image)
{
    switch (network) {
    case NETWORK_HTTPS_OFFLINE: return OTA_FAILURE_OFFLINE;
    case NETWORK_HTTPS_CLOCK_UNAVAILABLE: return OTA_FAILURE_CLOCK;
    case NETWORK_HTTPS_TIMEOUT: return OTA_FAILURE_TIMEOUT;
    case NETWORK_HTTPS_BODY_TOO_LARGE: return OTA_FAILURE_IMAGE;
    case NETWORK_HTTPS_OK:
        if (image == ESP_ERR_INVALID_VERSION)
            return OTA_FAILURE_VARIANT;
        break;
    case NETWORK_HTTPS_CANCELED:
        // Транспорт вернул отказ приемника, код уточняет операцию с образом.
        break;
    default: return OTA_FAILURE_DOWNLOAD;
    }

    switch (image) {
    case ESP_ERR_OTA_VALIDATE_FAILED:
    case ESP_ERR_OTA_SMALL_SEC_VER:
    case ESP_ERR_IMAGE_INVALID:
    case ESP_ERR_INVALID_SIZE:
        return OTA_FAILURE_IMAGE;
    case ESP_ERR_FLASH_OP_FAIL:
    case ESP_ERR_FLASH_OP_TIMEOUT:
    case ESP_ERR_IMAGE_FLASH_FAIL:
    case ESP_ERR_OTA_PARTITION_CONFLICT:
    case ESP_ERR_OTA_SELECT_INFO_INVALID:
    case ESP_ERR_OTA_ROLLBACK_INVALID_STATE:
        return OTA_FAILURE_STORAGE;
    default:
        return OTA_FAILURE_DOWNLOAD;
    }
}

/* Смена раздела следует за приемом полного тела и проверкой подписи. */
static void Download(void *argument)
{
    const char *url = argument;
    esp_err_t error = ESP_OK;
    OtaHttpsSink_t sink = { .begin = Begin, .write = Write, .context = &error };
    NetworkHttpsResult_t network = OtaHttps_Download(url, &sink);
    if (network == NETWORK_HTTPS_OK)
        error = OtaImage_Finish();
    else
        OtaImage_Abort();

    if (network == NETWORK_HTTPS_OK && error == ESP_OK) {
        atomic_store(&update, Pack(OTA_RESTARTING, OTA_FAILURE_NONE));
        vTaskDelay(pdMS_TO_TICKS(2000));
        Network_Restart();
        vTaskDelete(NULL);
        return;
    }

    ESP_LOGW(tag, "Update failed: HTTPS %d, image %s", network, esp_err_to_name(error));
    atomic_store(&update, Pack(OTA_FAILED, Failure(network, error)));
    vTaskDelete(NULL);
}
#endif

bool OtaUpdate_Available(OtaChannel_t channel)
{
#if CONFIG_SECURE_SIGNED_APPS_NO_SECURE_BOOT && CONFIG_SECURE_SIGNED_ON_UPDATE && CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE
    return (unsigned)channel < sizeof(urls) / sizeof(*urls) && strncmp(urls[channel], "https://", 8) == 0;
#else
    return false;
#endif
}

bool OtaUpdate_Start(OtaChannel_t channel)
{
#if CONFIG_SECURE_SIGNED_APPS_NO_SECURE_BOOT && CONFIG_SECURE_SIGNED_ON_UPDATE && CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE
    if (!OtaUpdate_Available(channel))
        return false;
    unsigned previous = atomic_load(&update);
    OtaUpdateStatus_t status = previous & STATUS_MASK;
    if ((status != OTA_IDLE && status != OTA_FAILED) ||
        !atomic_compare_exchange_strong(&update, &previous, Pack(OTA_DOWNLOADING, OTA_FAILURE_NONE)))
        return false;
    if (xTaskCreate(Download, "ota", 8192, (void *)urls[channel], 2, NULL) == pdPASS)
        return true;
    atomic_store(&update, Pack(OTA_FAILED, OTA_FAILURE_DOWNLOAD));
#endif
    return false;
}

OtaUpdateSnapshot_t OtaUpdate_Snapshot(void)
{
    OtaUpdateSnapshot_t snapshot = { .status = OTA_IDLE, .failure = OTA_FAILURE_NONE };
#if CONFIG_SECURE_SIGNED_APPS_NO_SECURE_BOOT && CONFIG_SECURE_SIGNED_ON_UPDATE && CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE
    unsigned state = atomic_load(&update);
    snapshot.status = state & STATUS_MASK;
    snapshot.failure = state >> FAILURE_SHIFT;
#endif
    if (snapshot.status == OTA_IDLE && OtaBoot_RolledBack()) {
        snapshot.status = OTA_FAILED;
        snapshot.failure = OTA_FAILURE_ROLLBACK;
    }
    return snapshot;
}
