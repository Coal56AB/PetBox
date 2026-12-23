#include "ota_boot.h"
#include "diagnostic_log.h"
#include "sdkconfig.h"

#ifdef CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE

#include <stdatomic.h>
#include <string.h>
#include "esp_app_desc.h"
#include "esp_attr.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "nvs.h"
#include "nvs_flash.h"

enum {
    SELF_CHECK_US = 30000000, // Предельное время первого запуска, мкс
    CONFIRM_US = 10000000,    // Первый момент подтверждения OTA, мкс от запуска
    EARLY_BOOT_US = 60000000, // Окно ранних сбросов после запуска, мкс
    RESET_LIMIT = 3,         // Ранние аварийные перезапуски одного образа
    IMAGE_ID_BYTES = 8,      // Первые байты SHA-256 ELF
    GUARD_MAGIC = 0x50424f54 // Сигнатура записи текущего запуска
};

typedef struct {
    uint32_t slot;                  // Подтип раздела ESP-IDF
    uint32_t resets;                // Число ранних сбросов этого образа
    uint8_t image[IMAGE_ID_BYTES];   // Отпечаток образа по позиции байта
} BootGuard_t;

static const char tag[] = "ota_boot";
static const char report_namespace[] = "petboxota";
static const char report_key[] = "rollback";
static RTC_NOINIT_ATTR BootGuard_t guard;       // Снимок запуска после теплого сброса
static RTC_NOINIT_ATTR atomic_uint guard_magic; // Сигнатура опубликованного снимка
static esp_timer_handle_t deadline;
static atomic_bool pending;
static atomic_bool startup_healthy;
static atomic_bool rolled_back;
static bool startup_stable;
static bool storage_ready;

/* Отчет переживает перезапуск и остается доступным в предыдущем образе. */
static void StoreReport(bool value)
{
    atomic_store(&rolled_back, value);
    nvs_handle_t nvs;
    if (!storage_ready || nvs_open(report_namespace, NVS_READWRITE, &nvs) != ESP_OK)
        return;
    if (nvs_set_u8(nvs, report_key, value) != ESP_OK || nvs_commit(nvs) != ESP_OK)
        ESP_LOGW(tag, "Rollback report not saved");
    nvs_close(nvs);
}

static void ReadReport(void)
{
    storage_ready = nvs_flash_init() == ESP_OK;
    nvs_handle_t nvs;
    uint8_t value = 0;
    if (storage_ready && nvs_open(report_namespace, NVS_READONLY, &nvs) == ESP_OK) {
        if (nvs_get_u8(nvs, report_key, &value) == ESP_OK)
            atomic_store(&rolled_back, value == 1);
        nvs_close(nvs);
    }
}

static bool EarlyFault(void)
{
    switch (esp_reset_reason()) {
    case ESP_RST_SW:
    case ESP_RST_PANIC:
    case ESP_RST_INT_WDT:
    case ESP_RST_TASK_WDT:
    case ESP_RST_WDT:
        return true;
    default:
        return false;
    }
}

/* Для исходного раздела загрузчик сохраняет отметку отказа при откате. */
static bool PreviousRejected(uint32_t slot)
{
    if (slot < ESP_PARTITION_SUBTYPE_APP_OTA_MIN || slot >= ESP_PARTITION_SUBTYPE_APP_OTA_MAX)
        return false;
    const esp_partition_t *previous = esp_partition_find_first(ESP_PARTITION_TYPE_APP, slot, NULL);
    esp_ota_img_states_t state;
    return previous && esp_ota_get_state_partition(previous, &state) == ESP_OK &&
        (state == ESP_OTA_IMG_ABORTED || state == ESP_OTA_IMG_INVALID);
}

/* При повторном запуске загрузчик отклоняет неподтвержденный раздел. */
static void Rollback(void)
{
    ESP_LOGE(tag, "First boot not confirmed");
    if (esp_ota_check_rollback_is_possible())
        StoreReport(true);
    DiagnosticLog_Restart("ota_boot_unconfirmed");
    esp_restart();
}

static void Expired(void *unused)
{
    if (atomic_exchange(&pending, false))
        Rollback();
}

void OtaBoot_Begin(void)
{
    const esp_partition_t *running = esp_ota_get_running_partition();
    const esp_app_desc_t *app = esp_app_get_description();
    bool retained = atomic_load(&guard_magic) == GUARD_MAGIC;
    atomic_store(&guard_magic, 0);
    unsigned resets = 0;
    bool previous_rejected = false;
    if (retained && EarlyFault()) {
        if (guard.slot != running->subtype)
            previous_rejected = PreviousRejected(guard.slot);
        else if (!memcmp(guard.image, app->app_elf_sha256, IMAGE_ID_BYTES))
            resets = guard.resets < RESET_LIMIT ? guard.resets + 1 : RESET_LIMIT;
    }

    esp_ota_img_states_t state;
    esp_err_t found = esp_ota_get_state_partition(running, &state);
    if (found == ESP_OK) {
        guard.slot = running->subtype;
        guard.resets = resets;
        memcpy(guard.image, app->app_elf_sha256, IMAGE_ID_BYTES);
        atomic_store(&guard_magic, GUARD_MAGIC);
    }
    ReadReport();
    if (previous_rejected)
        StoreReport(true);
    if (found != ESP_OK)
        return;
    if (resets || previous_rejected)
        ESP_LOGW(tag, "Early crashes: %u/%u, reason=%d, slot=0x%x, rollback=%d",
            resets, RESET_LIMIT, (int)esp_reset_reason(), (unsigned)running->address, previous_rejected);
    if (state == ESP_OTA_IMG_VALID && resets >= RESET_LIMIT) {
        esp_err_t result = esp_ota_mark_app_invalid_rollback();
        if (result == ESP_OK) {
            StoreReport(true);
            ESP_LOGE(tag, "Firmware rolled back after %u early crashes", resets);
            DiagnosticLog_Restart("ota_rollback_early_crashes");
            esp_restart();
        }
        ESP_LOGE(tag, "Rollback unavailable: %s", esp_err_to_name(result));
    }
    if (state != ESP_OTA_IMG_PENDING_VERIFY)
        return;

    ESP_LOGI(tag, "First boot verification pending");
    esp_timer_create_args_t timer = { .callback = Expired, .name = "ota_check" };
    atomic_store(&pending, true);
    if (esp_timer_create(&timer, &deadline) != ESP_OK || esp_timer_start_once(deadline, SELF_CHECK_US) != ESP_OK)
        Rollback();
}

void OtaBoot_ReportHealth(bool healthy)
{
    atomic_store_explicit(&startup_healthy, healthy, memory_order_release);
}

void OtaBoot_Poll(void)
{
    if (!atomic_load_explicit(&startup_healthy, memory_order_acquire))
        return;
    int64_t uptime = esp_timer_get_time();
    if (!startup_stable && uptime >= EARLY_BOOT_US) {
        startup_stable = true;
        atomic_store(&guard_magic, 0);
    }
    if (uptime < CONFIRM_US || !atomic_load_explicit(&pending, memory_order_relaxed) ||
        !atomic_exchange(&pending, false))
        return;

    esp_timer_stop(deadline);
    esp_timer_delete(deadline);
    if (esp_ota_mark_app_valid_cancel_rollback() != ESP_OK)
        Rollback();
    if (OtaBoot_RolledBack())
        StoreReport(false);
    ESP_LOGI(tag, "First boot verified");
}

void OtaBoot_PrepareRestart(void)
{
    atomic_store(&guard_magic, 0);
}

bool OtaBoot_RolledBack(void)
{
    return atomic_load(&rolled_back);
}

#else

void OtaBoot_Begin(void)
{
}

void OtaBoot_ReportHealth(bool healthy)
{
    (void)healthy;
}

void OtaBoot_Poll(void)
{
}

void OtaBoot_PrepareRestart(void)
{
}

bool OtaBoot_RolledBack(void)
{
    return false;
}

#endif
