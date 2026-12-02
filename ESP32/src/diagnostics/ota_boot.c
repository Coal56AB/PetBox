#include "ota_boot.h"
#include "sdkconfig.h"

#ifdef CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE

#include <stdatomic.h>
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "esp_timer.h"

enum { SELF_CHECK_US = 30000000 };
static const char tag[] = "ota_boot";
static esp_timer_handle_t deadline;
static atomic_bool pending;

/* При повторном запуске загрузчик отклоняет неподтвержденный раздел. */
static void Rollback(void)
{
    ESP_LOGE(tag, "First boot not confirmed");
    esp_restart();
}

static void Expired(void *unused)
{
    if (atomic_exchange(&pending, false))
        Rollback();
}

void OtaBoot_Begin(void)
{
    esp_ota_img_states_t state;
    if (esp_ota_get_state_partition(esp_ota_get_running_partition(), &state) != ESP_OK ||
        state != ESP_OTA_IMG_PENDING_VERIFY)
        return;

    ESP_LOGI(tag, "First boot verification pending");
    esp_timer_create_args_t timer = { .callback = Expired, .name = "ota_check" };
    atomic_store(&pending, true);
    if (esp_timer_create(&timer, &deadline) != ESP_OK || esp_timer_start_once(deadline, SELF_CHECK_US) != ESP_OK)
        Rollback();
}

void OtaBoot_Check(bool healthy)
{
    if (!healthy || !atomic_load_explicit(&pending, memory_order_relaxed) || !atomic_exchange(&pending, false))
        return;

    esp_timer_stop(deadline);
    esp_timer_delete(deadline);
    if (esp_ota_mark_app_valid_cancel_rollback() != ESP_OK)
        Rollback();
    ESP_LOGI(tag, "First boot verified");
}

#else

void OtaBoot_Begin(void)
{
}

void OtaBoot_Check(bool healthy)
{
}

#endif
