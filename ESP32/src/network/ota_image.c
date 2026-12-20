#include "ota_image.h"

#include "sdkconfig.h"

#if CONFIG_SECURE_SIGNED_APPS_NO_SECURE_BOOT && CONFIG_SECURE_SIGNED_ON_UPDATE && CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE
#define OTA_IMAGE_ENABLED 1
#include <string.h>
#include "esp_app_desc.h"
#include "esp_image_format.h"
#include "esp_ota_ops.h"

/* Состояние приема принадлежит одному владельцу. */
typedef struct {
    const esp_partition_t *target; // Неактивный раздел, NULL вне приема
    esp_ota_handle_t handle;       // Дескриптор записи ESP-IDF
    size_t expected;              // Полный размер подписанного образа, байты
    size_t written;               // Число принятых байтов
} OtaImageTransfer_t;

static OtaImageTransfer_t transfer;
#endif

/* Проверяет состояние загрузки и готовит запись только в свободный раздел. */
esp_err_t OtaImage_Begin(size_t expected_size)
{
#if OTA_IMAGE_ENABLED
    if (transfer.target != NULL)
        return ESP_ERR_INVALID_STATE;
    if (expected_size == 0)
        return ESP_ERR_INVALID_SIZE;

    /* Расхождение разделов означает, что загрузка уже запланирована или идет откат. */
    const esp_partition_t *running = esp_ota_get_running_partition();
    const esp_partition_t *boot = esp_ota_get_boot_partition();
    if (running == NULL || boot == NULL || running->address != boot->address)
        return ESP_ERR_INVALID_STATE;

    esp_ota_img_states_t state;
    esp_err_t error = esp_ota_get_state_partition(running, &state);
    if (error == ESP_OK && (state == ESP_OTA_IMG_NEW || state == ESP_OTA_IMG_PENDING_VERIFY))
        return ESP_ERR_OTA_ROLLBACK_INVALID_STATE;
    /* После первичной записи через USB в otadata еще может отсутствовать запись. */
    if (error != ESP_OK && error != ESP_ERR_NOT_FOUND)
        return error;

    const esp_partition_t *target = esp_ota_get_next_update_partition(running);
    if (target == NULL)
        return ESP_ERR_NOT_FOUND;
    if (target->address == running->address)
        return ESP_ERR_OTA_PARTITION_CONFLICT;
    if (expected_size > target->size)
        return ESP_ERR_INVALID_SIZE;

    /* ESP-IDF стирает сектора по мере поступления данных. */
    esp_ota_handle_t handle;
    error = esp_ota_begin(target, OTA_WITH_SEQUENTIAL_WRITES, &handle);
    if (error == ESP_OK)
        transfer = (OtaImageTransfer_t){.target = target, .handle = handle, .expected = expected_size};
    return error;
#else
    (void)expected_size;
    return ESP_ERR_NOT_SUPPORTED;
#endif
}

/* Ограничивает последовательную запись заявленным размером образа. */
esp_err_t OtaImage_Write(const void *data, size_t size)
{
#if OTA_IMAGE_ENABLED
    if (transfer.target == NULL)
        return ESP_ERR_INVALID_STATE;
    if (data == NULL || size == 0 || size > transfer.expected - transfer.written) {
        OtaImage_Abort();
        return ESP_ERR_INVALID_ARG;
    }

    esp_err_t error = esp_ota_write(transfer.handle, data, size);
    if (error == ESP_OK)
        transfer.written += size;
    else
        OtaImage_Abort();
    return error;
#else
    (void)data;
    (void)size;
    return ESP_ERR_NOT_SUPPORTED;
#endif
}

/* Проверяет завершенность потока, подпись и границы подписанного образа. */
esp_err_t OtaImage_Finish(const esp_partition_t **target)
{
#if OTA_IMAGE_ENABLED
    if (!target || transfer.target == NULL)
        return ESP_ERR_INVALID_STATE;
    if (transfer.written != transfer.expected) {
        OtaImage_Abort();
        return ESP_ERR_INVALID_SIZE;
    }

    /* esp_ota_end освобождает дескриптор и при отказе проверки. */
    const OtaImageTransfer_t completed = transfer;
    transfer = (OtaImageTransfer_t){0};
    esp_err_t error = esp_ota_end(completed.handle);
    if (error != ESP_OK)
        return error;

    /* Проверка ESP-IDF в границах потока исключает оставшиеся от прежнего образа байты. */
    const esp_partition_pos_t received = {
        .offset = completed.target->address,
        .size = completed.expected
    };
    esp_image_metadata_t image;
    if (esp_image_verify(ESP_IMAGE_VERIFY, &received, &image) != ESP_OK ||
        image.image_len != completed.expected)
        return ESP_ERR_OTA_VALIDATE_FAILED;

    /* Подпись защищает идентификатор варианта вместе с остальным образом. */
    esp_app_desc_t candidate;
    error = esp_ota_get_partition_description(completed.target, &candidate);
    if (error != ESP_OK)
        return error;
    if (strncmp(candidate.project_name, esp_app_get_description()->project_name, sizeof(candidate.project_name)))
        return ESP_ERR_INVALID_VERSION;

    *target = completed.target;
    return ESP_OK;
#else
    (void)target;
    return ESP_ERR_NOT_SUPPORTED;
#endif
}

/* Закрывает прерванную запись без смены загрузочного раздела. */
void OtaImage_Abort(void)
{
#if OTA_IMAGE_ENABLED
    if (transfer.target != NULL) {
        esp_ota_abort(transfer.handle);
        transfer = (OtaImageTransfer_t){0};
    }
#endif
}
