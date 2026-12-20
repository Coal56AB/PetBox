#include "ota_update.h"
#include "sdkconfig.h"

#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

#include "diagnostics/ota_boot.h"

#if CONFIG_SECURE_SIGNED_APPS_NO_SECURE_BOOT && CONFIG_SECURE_SIGNED_ON_UPDATE && CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE
#include "network.h"
#include "ota_https.h"
#include "ota_image.h"
#include "esp_app_desc.h"
#include "esp_image_format.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs.h"
#include "spi_flash_mmap.h"

enum { FAILURE_SHIFT = 8, PROGRESS_SHIFT = 16, STATUS_MASK = 255, URL_BYTES = 4096 };
static const char tag[] = "ota_update";
static const char *const urls[] = { // Адрес образа по каналу
    [OTA_STABLE] = CONFIG_PETBOX_OTA_STABLE_URL,
    [OTA_TEST] = CONFIG_PETBOX_OTA_TEST_URL
};
static atomic_uint update; // Фаза, причина и процент записи в одном снимке
static atomic_bool auto_ready; // Приложение находится в простое
static atomic_uint remote_id; // Номер задания сервера, 0 без задания
static atomic_uint remote_state; // Фаза задания, причина и процент записи
static bool remote_pending_boot; // Владелец платы ожидает подтверждение первого запуска

typedef struct {
    uint32_t id;      // Номер задания сервера
    uint32_t source;  // Адрес исходного раздела Flash
    uint32_t target;  // Адрес выбранного раздела Flash
    unsigned state;  // Фаза, причина и процент последнего сохраненного результата
    uint8_t image[32]; // SHA-256 ELF по индексу байта
} RemoteRecord_t;

typedef struct {
    uint32_t id; // 0 для локального обновления, иначе номер задания сервера
    char url[];  // Адрес загрузки по индексу байта
} DownloadRequest_t;

typedef struct {
    uint32_t id;     // Номер задания либо 0 для локального обновления
    esp_err_t error; // Последний результат записи образа
    size_t total;   // Полная длина подписанного образа, байты
    size_t written; // Объем принятого образа, байты
} Transfer_t;

static RemoteRecord_t record; // Владелец загрузки или подтверждения первого запуска

/* Публикация связывает фазу с ее причиной одним атомарным значением. */
static unsigned Pack(unsigned status, OtaUpdateFailure_t failure, unsigned progress)
{
    return status | ((unsigned)failure << FAILURE_SHIFT) | (progress << PROGRESS_SHIFT);
}

static void PublishRemote(OtaRemoteStatus_t status, OtaUpdateFailure_t failure, unsigned progress)
{
    atomic_store(&remote_state, Pack(status, failure, progress));
}

/* Отчет переживает перезапуск, а предыдущий образ тоже понимает состояние задания. */
static bool StoreRecord(void)
{
    nvs_handle_t nvs;
    if (nvs_open("petboxota", NVS_READWRITE, &nvs) != ESP_OK)
        return false;
    bool saved = nvs_set_blob(nvs, "remote", &record, sizeof(record)) == ESP_OK && nvs_commit(nvs) == ESP_OK;
    nvs_close(nvs);
    if (!saved)
        ESP_LOGW(tag, "Remote update report not saved");
    return saved;
}

static void FinishRemote(OtaRemoteStatus_t status, OtaUpdateFailure_t failure, unsigned progress)
{
    record.state = Pack(status, failure, progress);
    StoreRecord();
    PublishRemote(status, failure, progress);
}

static bool RejectedImage(void)
{
    const esp_partition_t *partition = NULL;
    esp_partition_iterator_t iterator = esp_partition_find(ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_ANY, NULL);
    while (iterator) {
        partition = esp_partition_get(iterator);
        if (partition->address == record.target)
            break;
        iterator = esp_partition_next(iterator);
    }
    if (!iterator)
        return false;
    esp_partition_iterator_release(iterator);
    esp_app_desc_t description;
    esp_ota_img_states_t state;
    return esp_ota_get_partition_description(partition, &description) == ESP_OK &&
        !memcmp(record.image, description.app_elf_sha256, sizeof(record.image)) &&
        esp_ota_get_state_partition(partition, &state) == ESP_OK &&
        (state == ESP_OTA_IMG_ABORTED || state == ESP_OTA_IMG_INVALID);
}

static bool Begin(void *context, size_t size)
{
    Transfer_t *transfer = context;
    transfer->total = size;
    transfer->error = OtaImage_Begin(size);
    return transfer->error == ESP_OK;
}

static bool Write(void *context, const void *data, size_t size)
{
    Transfer_t *transfer = context;
    transfer->error = OtaImage_Write(data, size);
    if (transfer->error != ESP_OK)
        return false;
    transfer->written += size;
    unsigned progress = (unsigned)((uint64_t)transfer->written * 100u / transfer->total);
    if (progress == 100)
        progress = 99; // Последний процент соответствует проверке образа.
    atomic_store(&update, Pack(OTA_DOWNLOADING, OTA_FAILURE_NONE, progress));
    if (transfer->id)
        PublishRemote(OTA_REMOTE_DOWNLOADING, OTA_FAILURE_NONE, progress);
    return true;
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
    DownloadRequest_t *request = argument;
    Transfer_t transfer = { .id = request->id, .error = ESP_OK };
    if (transfer.id) {
        const esp_partition_t *running = esp_ota_get_running_partition();
        const esp_partition_t *target = esp_ota_get_next_update_partition(running);
        record = (RemoteRecord_t){ .id = transfer.id, .source = running ? running->address : 0,
            .target = target ? target->address : 0, .state = Pack(OTA_REMOTE_DOWNLOADING, OTA_FAILURE_NONE, 0) };
        if (!record.source || !record.target || !StoreRecord()) {
            PublishRemote(OTA_REMOTE_FAILED, OTA_FAILURE_STORAGE, 0);
            atomic_store(&update, Pack(OTA_FAILED, OTA_FAILURE_STORAGE, 0));
            free(request);
            vTaskDelete(NULL);
            return;
        }
    }
    OtaHttpsSink_t sink = { .begin = Begin, .write = Write, .context = &transfer };
    NetworkHttpsResult_t network = OtaHttps_Download(request->url, &sink);
    free(request);
    const esp_partition_t *target = NULL;
    if (network == NETWORK_HTTPS_OK)
        transfer.error = OtaImage_Finish(&target);
    else
        OtaImage_Abort();

    /* Сохранение отпечатка предшествует выбору раздела, поэтому обрыв питания не подменяет итог задания. */
    if (network == NETWORK_HTTPS_OK && transfer.error == ESP_OK) {
        if (transfer.id) {
            esp_app_desc_t description;
            transfer.error = esp_ota_get_partition_description(target, &description);
            if (transfer.error == ESP_OK) {
                memcpy(record.image, description.app_elf_sha256, sizeof(record.image));
                record.state = Pack(OTA_REMOTE_RESTARTING, OTA_FAILURE_NONE, 100);
                if (!StoreRecord())
                    transfer.error = ESP_ERR_FLASH_OP_FAIL;
            }
        }
        if (transfer.error == ESP_OK)
            transfer.error = esp_ota_set_boot_partition(target);
    }
    if (network == NETWORK_HTTPS_OK && transfer.error == ESP_OK) {
        if (transfer.id)
            PublishRemote(OTA_REMOTE_RESTARTING, OTA_FAILURE_NONE, 100);
        atomic_store(&update, Pack(OTA_RESTARTING, OTA_FAILURE_NONE, 100));
        // Удаленный отчет успевает уйти до запланированного перезапуска.
        vTaskDelay(pdMS_TO_TICKS(transfer.id ? 6000 : 2000));
        Network_Restart();
        vTaskDelete(NULL);
        return;
    }

    ESP_LOGW(tag, "Update failed: HTTPS %d, image %s", network, esp_err_to_name(transfer.error));
    OtaUpdateFailure_t failure = Failure(network, transfer.error);
    unsigned progress = atomic_load(&update) >> PROGRESS_SHIFT;
    if (transfer.id)
        FinishRemote(OTA_REMOTE_FAILED, failure, progress);
    atomic_store(&update, Pack(OTA_FAILED, failure, progress));
    vTaskDelete(NULL);
}

/* Обе точки запуска передают URL одному владельцу записи раздела. */
static bool Start(uint32_t id, const char *url)
{
    size_t length = strnlen(url, URL_BYTES);
    if (length == URL_BYTES || strncmp(url, "https://", 8))
        return false;
    DownloadRequest_t *request = malloc(sizeof(*request) + length + 1);
    if (!request)
        return false;
    request->id = id;
    memcpy(request->url, url, length + 1);
    unsigned previous = atomic_load(&update);
    OtaUpdateStatus_t status = previous & STATUS_MASK;
    if ((status != OTA_IDLE && status != OTA_FAILED) ||
        !atomic_compare_exchange_strong(&update, &previous, Pack(OTA_DOWNLOADING, OTA_FAILURE_NONE, 0))) {
        free(request);
        return false;
    }
    if (id) {
        PublishRemote(OTA_REMOTE_DOWNLOADING, OTA_FAILURE_NONE, 0);
        atomic_store(&remote_id, id);
    }
    if (xTaskCreate(Download, "ota", 8192, request, 2, NULL) == pdPASS)
        return true;
    free(request);
    if (id)
        PublishRemote(OTA_REMOTE_FAILED, OTA_FAILURE_DOWNLOAD, 0);
    atomic_store(&update, Pack(OTA_FAILED, OTA_FAILURE_DOWNLOAD, 0));
    return false;
}
#endif

void OtaUpdate_Init(void)
{
#if CONFIG_SECURE_SIGNED_APPS_NO_SECURE_BOOT && CONFIG_SECURE_SIGNED_ON_UPDATE && CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE
    nvs_handle_t nvs;
    if (nvs_open("petboxota", NVS_READONLY, &nvs) != ESP_OK)
        return;
    size_t length = sizeof(record);
    esp_err_t result = nvs_get_blob(nvs, "remote", &record, &length);
    nvs_close(nvs);
    OtaRemoteStatus_t status = record.state & STATUS_MASK;
    if (result != ESP_OK || length != sizeof(record) || !record.id || !record.source || !record.target ||
        status < OTA_REMOTE_DOWNLOADING || status > OTA_REMOTE_ROLLBACK ||
        ((record.state >> FAILURE_SHIFT) & STATUS_MASK) > OTA_FAILURE_ROLLBACK || record.state >> PROGRESS_SHIFT > 100)
        return;
    atomic_store(&remote_id, record.id);
    atomic_store(&remote_state, record.state);
    const esp_partition_t *running = esp_ota_get_running_partition();
    if (status == OTA_REMOTE_FAILED || status == OTA_REMOTE_ROLLBACK)
        return;
    if (running && running->address != record.target && status != OTA_REMOTE_DOWNLOADING && RejectedImage()) {
        FinishRemote(OTA_REMOTE_ROLLBACK, OTA_FAILURE_ROLLBACK, 100);
        return;
    }
    if (status == OTA_REMOTE_INSTALLED)
        return;
    if (status != OTA_REMOTE_RESTARTING || !running || running->address != record.target ||
        memcmp(record.image, esp_app_get_description()->app_elf_sha256, sizeof(record.image))) {
        // Прерванная запись не назначает новый раздел и не запускается снова по тому же заданию.
        FinishRemote(OTA_REMOTE_FAILED, OTA_FAILURE_DOWNLOAD, 0);
        return;
    }
    PublishRemote(OTA_REMOTE_RESTARTING, OTA_FAILURE_NONE, 100);
    remote_pending_boot = true;
#endif
}

void OtaUpdate_Poll(void)
{
#if CONFIG_SECURE_SIGNED_APPS_NO_SECURE_BOOT && CONFIG_SECURE_SIGNED_ON_UPDATE && CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE
    if (!remote_pending_boot)
        return;
    esp_ota_img_states_t state;
    if (esp_ota_get_state_partition(esp_ota_get_running_partition(), &state) == ESP_OK && state == ESP_OTA_IMG_VALID) {
        FinishRemote(OTA_REMOTE_INSTALLED, OTA_FAILURE_NONE, 100);
        remote_pending_boot = false;
    }
#endif
}

void OtaUpdate_SetAutoReady(bool ready)
{
#if CONFIG_SECURE_SIGNED_APPS_NO_SECURE_BOOT && CONFIG_SECURE_SIGNED_ON_UPDATE && CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE
    atomic_store(&auto_ready, ready);
#else
    (void)ready;
#endif
}

bool OtaUpdate_AutoAvailable(void)
{
#if CONFIG_SECURE_SIGNED_APPS_NO_SECURE_BOOT && CONFIG_SECURE_SIGNED_ON_UPDATE && CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE
    return true;
#else
    return false;
#endif
}

bool OtaUpdate_StartRemote(uint32_t id, const char *url)
{
#if CONFIG_SECURE_SIGNED_APPS_NO_SECURE_BOOT && CONFIG_SECURE_SIGNED_ON_UPDATE && CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE
    if (!id || id == atomic_load(&remote_id) || !url || !atomic_exchange(&auto_ready, false))
        return false;
    return Start(id, url);
#else
    (void)id;
    (void)url;
    return false;
#endif
}

OtaRemoteSnapshot_t OtaUpdate_RemoteSnapshot(void)
{
    OtaRemoteSnapshot_t snapshot = {0};
#if CONFIG_SECURE_SIGNED_APPS_NO_SECURE_BOOT && CONFIG_SECURE_SIGNED_ON_UPDATE && CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE
    snapshot.id = atomic_load(&remote_id);
    unsigned state = atomic_load(&remote_state);
    snapshot.status = state & STATUS_MASK;
    snapshot.failure = (state >> FAILURE_SHIFT) & STATUS_MASK;
    snapshot.progress = state >> PROGRESS_SHIFT;
#endif
    return snapshot;
}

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
    return Start(0, urls[channel]);
#endif
    return false;
}

OtaUpdateSnapshot_t OtaUpdate_Snapshot(void)
{
    OtaUpdateSnapshot_t snapshot = { .status = OTA_IDLE, .failure = OTA_FAILURE_NONE };
#if CONFIG_SECURE_SIGNED_APPS_NO_SECURE_BOOT && CONFIG_SECURE_SIGNED_ON_UPDATE && CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE
    unsigned state = atomic_load(&update);
    snapshot.status = state & STATUS_MASK;
    snapshot.failure = (state >> FAILURE_SHIFT) & STATUS_MASK;
    snapshot.progress = state >> PROGRESS_SHIFT;
#endif
    if (snapshot.status == OTA_IDLE && OtaBoot_RolledBack()) {
        snapshot.status = OTA_FAILED;
        snapshot.failure = OTA_FAILURE_ROLLBACK;
    }
    return snapshot;
}

bool OtaUpdate_Busy(void)
{
    OtaUpdateStatus_t status = OtaUpdate_Snapshot().status;
    return status == OTA_DOWNLOADING || status == OTA_RESTARTING;
}
