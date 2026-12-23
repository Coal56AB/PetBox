#include "services.h"
#include "diagnostics/audio_probe.h"
#include "diagnostics/ota_boot.h"
#include "diagnostics/diagnostic_log.h"
#include "network/ota_update.h"

#include <math.h>
#include <stdatomic.h>
#include "driver/gpio.h"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "nvs_flash.h"

typedef struct {
    int x, y;  // Координаты в пикселях
    bool down; // Признак касания
    uint32_t contact; // Номер физического контакта
} Touch_t;
typedef struct {
    Settings_t settings; // Проверенный снимок настроек владельца
    uint32_t request;    // Номер попытки восстановления
} RestoreRequest_t;
typedef struct {
    Settings_t settings; // Снимок для записи в NVS
    uint32_t serial;     // Номер записи настроек
} SaveRequest_t;
static uint32_t save_serial;
static QueueHandle_t buttons, changes, dates, readings, touches, restores;
static QueueHandle_t message_nvs_requests, message_nvs_results;
static ButtonState_t key;
static atomic_uint touch_press_ms, boot_press_ms;
static nvs_handle_t nvs;
static bool storage_ready;
static Settings_t board_settings;
static const gpio_num_t boot_pin = GPIO_NUM_0;

enum { WELCOME_INACTIVE, WELCOME_PENDING, WELCOME_WRITE };
enum { WELCOME_WRITE_ATTEMPTS = 3, WELCOME_RETRY_US = 1000000 };
static atomic_uint welcome;
static atomic_uint welcome_progress; // Номер сохранённого шага знакомства
static atomic_uint welcome_settings_serial; // Запись выбранных параметров, предшествующая шагу
static uint32_t welcome_run; // Номер первого знакомства для локального сообщения
static bool welcome_run_saved; // Номер опубликован в NVS
static unsigned stored_welcome_progress; // Последняя отметка, записанная владельцем NVS
static atomic_bool welcome_restart; // После сохранения применяются подключения
static const char welcome_key[] = "welcome_ks";
static const char welcome_progress_key[] = "welcome_step";
static const char welcome_run_key[] = "welcome_run";
static const char history_reset_key[] = "history_reset"; // Одноразовая отметка полного сброса
static atomic_bool history_reset_pending; // При старте требуется очистка локальной истории
static atomic_bool history_reset_done; // Аудиозадача успешно очистила историю

/* Только отсутствие ключа подтверждает, что знакомство еще не отмечено. */
static void LoadWelcome(void)
{
    uint8_t seen;
    esp_err_t read = storage_ready ? nvs_get_u8(nvs, welcome_key, &seen) : ESP_FAIL;
    atomic_store_explicit(&welcome,
        read == ESP_ERR_NVS_NOT_FOUND ? WELCOME_PENDING : WELCOME_INACTIVE, memory_order_relaxed);
    uint8_t step = 0;
    if (read == ESP_ERR_NVS_NOT_FOUND && nvs_get_u8(nvs, welcome_progress_key, &step) == ESP_OK)
        stored_welcome_progress = step;
    atomic_store(&welcome_progress, stored_welcome_progress);
    if (read == ESP_ERR_NVS_NOT_FOUND) {
        welcome_run_saved = nvs_get_u32(nvs, welcome_run_key, &welcome_run) == ESP_OK && welcome_run;
        if (!welcome_run_saved) {
            do {
                welcome_run = esp_random();
            } while (!welcome_run);
        }
    }
}

/* После подтверждения от владельца карты отметка удаляется с повтором при сбое NVS. */
static void StoreHistoryReset(void)
{
    static int64_t retry_at_us; // Следующая попытка удаления отметки, мкс
    if (!atomic_load(&history_reset_done) || esp_timer_get_time() < retry_at_us)
        return;
    esp_err_t erased = nvs_erase_key(nvs, history_reset_key);
    if ((erased == ESP_OK || erased == ESP_ERR_NVS_NOT_FOUND) && nvs_commit(nvs) == ESP_OK) {
        atomic_store(&history_reset_pending, false);
        atomic_store(&history_reset_done, false);
        ESP_LOGI("storage", "History reset confirmed");
    } else
        retry_at_us = esp_timer_get_time() + WELCOME_RETRY_US;
}

/* Прогресс следует за сохранением выбранных параметров в той же задаче. */
static bool StoreWelcomeProgress(uint32_t settings_written, bool write_ok)
{
    static int64_t retry_at_us; // Следующая попытка записи шага, мкс
    unsigned step = atomic_load(&welcome_progress);
    unsigned required = atomic_load(&welcome_settings_serial);
    if (required && ((int32_t)(settings_written - required) < 0 || !write_ok))
        return false;
    if (atomic_load(&welcome) != WELCOME_PENDING)
        return true;
    if (step == stored_welcome_progress && welcome_run_saved)
        return true;
    int64_t now = esp_timer_get_time();
    if (now < retry_at_us)
        return false;
    if ((!welcome_run_saved && nvs_set_u32(nvs, welcome_run_key, welcome_run) != ESP_OK) ||
        nvs_set_u8(nvs, welcome_progress_key, (uint8_t)step) != ESP_OK || nvs_commit(nvs) != ESP_OK) {
        retry_at_us = now + WELCOME_RETRY_US;
        return false;
    }
    stored_welcome_progress = step;
    welcome_run_saved = true;
    return true;
}

/* Временный отказ допускает несколько попыток с паузой в задаче периферии. */
static void StoreWelcome(bool restarting)
{
    static unsigned attempts;
    static int64_t retry_at_us;
    if (atomic_load_explicit(&welcome, memory_order_relaxed) != WELCOME_WRITE)
        return;
    int64_t now_us = esp_timer_get_time();
    if (!restarting && now_us < retry_at_us)
        return;
    if (nvs_set_u8(nvs, welcome_key, 1) == ESP_OK && nvs_commit(nvs) == ESP_OK) {
        atomic_store_explicit(&welcome, WELCOME_INACTIVE, memory_order_relaxed);
    } else if (++attempts >= WELCOME_WRITE_ATTEMPTS) {
        ESP_LOGW("storage", "Welcome marker write failed");
        atomic_store_explicit(&welcome, WELCOME_INACTIVE, memory_order_relaxed);
    } else {
        retry_at_us = now_us + WELCOME_RETRY_US;
    }
}

/* События BOOT идут прикладной задаче независимо от LVGL */
static void PollButton(void *unused)
{
    if (AudioProbe_Paused())
        return;
    uint32_t now_ms = esp_timer_get_time() / 1000;
    bool pressed = gpio_get_level(boot_pin) == 0;
    if (pressed && !key.raw)
        atomic_store_explicit(&boot_press_ms, now_ms, memory_order_relaxed);
    ButtonEvent_t event = Button_Update(&key, pressed, now_ms);
    if (event != BUTTON_NONE)
        xQueueSend(buttons, &event, 0);
}

/* Читает сенсор с коротким тайм-аутом вне графического потока */
static void PollTouch(Board_t *board)
{
    static Touch_t touch;
    static unsigned missing_samples;
    static bool saw_empty;
    uint8_t reg = 2, sample[5];
    bool valid = board->touch &&
        i2c_master_transmit_receive(board->touch, &reg, 1, sample, sizeof(sample), 25) == ESP_OK;
    if (valid && sample[0] == 1) {
        int x = ((sample[1] & 15) << 8) | sample[2];
        int y = ((sample[3] & 15) << 8) | sample[4];
        if (x < 360 && y < 360) {
            int dx = x - touch.x, dy = y - touch.y;
            /* Пустой кадр перед скачком координат разделяет два быстрых тапа */
            if (!touch.down || (saw_empty && dx * dx + dy * dy >= 24 * 24)) {
                ++touch.contact;
                atomic_store_explicit(&touch_press_ms, esp_timer_get_time() / 1000, memory_order_relaxed);
            }
            missing_samples = 0;
            saw_empty = false;
            touch.x = x;
            touch.y = y;
            touch.down = true;
            xQueueOverwrite(touches, &touch);
            return;
        }
    }
    if (valid && sample[0] == 0)
        saw_empty = true;

    /* Два пустых опроса подтверждают отпускание без разрыва на единичном сбое */
    if (touch.down && ++missing_samples >= 2) {
        touch.down = false;
        xQueueOverwrite(touches, &touch);
    }
}

/* Очередь передает один снимок. Время и дата расписания записываются одним блоком. */
static bool StoreSettings(const Settings_t *settings)
{
    if (!storage_ready || settings->background > 0xffffffu || settings->brows > 0xffffffu)
        return false;
    uint8_t blob[SETTINGS_NVS_BYTES]; // Основные настройки NVS по смещению байта
    uint8_t colors[SETTINGS_EXTRA_COLOR_BYTES]; // Фон и брови RGB888 по смещению байта
    Settings_EncodeNvs(settings, blob);
    Settings_EncodeExtraColors(settings, colors);
    return nvs_set_blob(nvs, "settings", blob, sizeof(blob)) == ESP_OK &&
        nvs_set_blob(nvs, "face_colors", colors, sizeof(colors)) == ESP_OK &&
        nvs_commit(nvs) == ESP_OK;
}

/* Формат пары оставляет прежние ключи и 12 байт курсора в NVS. */
static void PollMessageNvs(void)
{
    MessageNvs_t state;
    if (!message_nvs_requests || !message_nvs_results || !xQueueReceive(message_nvs_requests, &state, 0))
        return;
    nvs_handle_t pair;
    state.stored = false;
    if (nvs_open("petboxmsg", NVS_READWRITE, &pair) == ESP_OK) {
        uint8_t bytes[sizeof(state.tag) + sizeof(state.cursor)]; // Старый формат: тег и позиция
        size_t length = sizeof(bytes);
        uint32_t saved = 0;
        esp_err_t result = ESP_OK;
        switch (state.action) {
        case MESSAGE_NVS_READ:
            state.cursor = 0;
            if (nvs_get_blob(pair, "cursor", bytes, &length) == ESP_OK && length == sizeof(bytes)) {
                memcpy(&saved, bytes, sizeof(saved));
                if (saved == state.tag)
                    memcpy(&state.cursor, bytes + sizeof(saved), sizeof(state.cursor));
            }
            length = sizeof(bytes);
            state.sent_cursor = 0;
            if (nvs_get_blob(pair, "sent_cursor", bytes, &length) == ESP_OK && length == sizeof(bytes)) {
                memcpy(&saved, bytes, sizeof(saved));
                if (saved == state.tag)
                    memcpy(&state.sent_cursor, bytes + sizeof(saved), sizeof(state.sent_cursor));
            }
            state.revoked = nvs_get_u32(pair, "revoke", &saved) == ESP_OK && saved == state.tag;
            break;
        case MESSAGE_NVS_CURSOR:
        case MESSAGE_NVS_SENT_CURSOR:
            memcpy(bytes, &state.tag, sizeof(state.tag));
            memcpy(bytes + sizeof(state.tag), &state.cursor, sizeof(state.cursor));
            result = nvs_set_blob(pair, state.action == MESSAGE_NVS_CURSOR ? "cursor" : "sent_cursor", bytes, sizeof(bytes));
            break;
        case MESSAGE_NVS_REVOKE:
            result = nvs_set_u32(pair, "revoke", state.tag);
            break;
        case MESSAGE_NVS_CLEAR:
            result = nvs_erase_key(pair, "revoke");
            break;
        }
        state.stored = result == ESP_OK && (state.action == MESSAGE_NVS_READ || nvs_commit(pair) == ESP_OK);
        nvs_close(pair);
    }
    xQueueSend(message_nvs_results, &state, 0);
}

bool Services_MessageNvs(MessageNvs_t *state)
{
    return message_nvs_requests && message_nvs_results && xQueueSend(message_nvs_requests, state, 0) == pdTRUE &&
        xQueueReceive(message_nvs_results, state, portMAX_DELAY) == pdTRUE && state->stored;
}

/* RTC, АЦП и NVS публикуют результаты независимо от графического кадра */
static void ServiceTask(void *context)
{
    Board_t *board = context;
    Sensors_t sensors = { .battery_mv = -1, .battery_min_mv = -1, .battery_max_mv = -1,
        .chip_c = NAN, .storage_error = !storage_ready };
    int64_t next_read = 0;
    int64_t next_power_read = 0;
    int power_min = -1, power_max = -1, power_last = -1; // Отсчёты BAT_OUT за секунду, мВ
    for (;;) {
        if (AudioProbe_Paused()) {
            vTaskDelay(pdMS_TO_TICKS(10));
            continue;
        }
        PollTouch(board);
        OtaBoot_Poll();
        OtaUpdate_Poll();
        PollMessageNvs();
        StoreHistoryReset();
        SaveRequest_t change;
        if (xQueueReceive(changes, &change, 0)) {
            board_settings = change.settings;
            sensors.storage_error = !StoreSettings(&board_settings);
            sensors.settings_write = change.serial;
        }
        bool progress_saved = StoreWelcomeProgress(sensors.settings_write, !sensors.storage_error);
        if (progress_saved)
            StoreWelcome(false);
        if (progress_saved && atomic_load(&welcome) != WELCOME_WRITE &&
            atomic_exchange_explicit(&welcome_restart, false, memory_order_relaxed)) {
            OtaBoot_PrepareRestart();
            DiagnosticLog_Restart("welcome_progress");
            esp_restart();
        }
        RestoreRequest_t restore;
        if (restores && xQueueReceive(restores, &restore, 0)) {
            if (StoreSettings(&restore.settings)) {
                StoreWelcome(true);
                OtaBoot_PrepareRestart();
                DiagnosticLog_Restart("restore_settings");
                esp_restart();
            }
            sensors.restore_failed = restore.request;
            sensors.storage_error = true;
        }

        struct tm date;
        if (xQueueReceive(dates, &date, 0)) {
            sensors.clock_result = Board_SetClock(board, date) ? 1 : -1;
            next_read = 0;
        }
        int64_t now = esp_timer_get_time();
        if (now >= next_power_read) {
            next_power_read = now + 100000;
            power_last = Board_BatteryMv();
            if (power_last >= 0) {
                if (power_min < 0 || power_last < power_min)
                    power_min = power_last;
                if (power_max < 0 || power_last > power_max)
                    power_max = power_last;
            }
        }
        if (now >= next_read) {
            sensors.clock_valid = Board_ReadClock(board, &sensors.date);
            sensors.battery_mv = power_last;
            sensors.battery_min_mv = power_min;
            sensors.battery_max_mv = power_max;
            power_min = power_max = -1;
            BatteryMode_t previous_mode = sensors.battery.mode;
            Battery_Update(&sensors.battery, sensors.battery_mv,
                board_settings.values[SET_EMPTY_MV], board_settings.values[SET_FULL_MV]);
            if (previous_mode != sensors.battery.mode)
                ESP_LOGI("power", "BAT_OUT=%d mV min=%d max=%d battery=%s estimate=%d%%", sensors.battery_mv,
                    sensors.battery_min_mv, sensors.battery_max_mv, sensors.battery.mode == BAT_CONNECTED ? "present" :
                    sensors.battery.mode == BAT_USB_ONLY ? "absent" : "unknown", sensors.battery.percent);
            sensors.chip_c = Board_ChipTemperature();
            next_read = esp_timer_get_time() + 1000000;
        }
        xQueueOverwrite(readings, &sensors);
        DiagnosticLog_Service();
        vTaskDelay(pdMS_TO_TICKS(8));
    }
}

/* Старые или поврежденные настройки уступают заводским значениям приложения */
bool Services_LoadSettings(Settings_t *settings)
{
    uint8_t blob[SETTINGS_NVS_BYTES]; // Основные настройки NVS по смещению байта
    size_t size = sizeof(blob);
    storage_ready = nvs_flash_init() == ESP_OK && nvs_open("petbox", NVS_READWRITE, &nvs) == ESP_OK;
    esp_err_t read = storage_ready ? nvs_get_blob(nvs, "settings", blob, &size) : ESP_FAIL;
    if (read != ESP_OK)
        size = 0;
    Settings_Decode(settings, blob, size);
    if (read == ESP_OK) {
        uint8_t colors[SETTINGS_EXTRA_COLOR_BYTES]; // Фон и брови RGB888 по смещению байта
        size_t colors_size = sizeof(colors);
        esp_err_t palette = nvs_get_blob(nvs, "face_colors", colors, &colors_size);
        if (palette == ESP_OK && colors_size == sizeof(colors))
            Settings_DecodeExtraColors(settings, colors);
        if (palette != ESP_ERR_NVS_NOT_FOUND && (palette != ESP_OK || colors_size != sizeof(colors)))
            read = palette == ESP_OK ? ESP_ERR_NVS_INVALID_LENGTH : palette;
    }
    board_settings = *settings;
    LoadWelcome();
    uint8_t history_reset = 0; // Отметка подтвержденного полного сброса
    atomic_store(&history_reset_pending,
        storage_ready && nvs_get_u8(nvs, history_reset_key, &history_reset) == ESP_OK && history_reset == 1);
    return read == ESP_OK || read == ESP_ERR_NVS_NOT_FOUND;
}

bool Services_HistoryResetPending(void)
{
    return atomic_load(&history_reset_pending);
}

void Services_FinishHistoryReset(void)
{
    if (atomic_load(&history_reset_pending))
        atomic_store(&history_reset_done, true);
}

bool Services_WelcomePending(void)
{
    return atomic_load_explicit(&welcome, memory_order_relaxed) == WELCOME_PENDING;
}

uint32_t Services_WelcomeRun(void)
{
    return welcome_run;
}

unsigned Services_WelcomeProgress(void)
{
    return atomic_load(&welcome_progress);
}

void Services_SaveWelcomeProgress(unsigned step, bool restart)
{
    if (atomic_load(&welcome) == WELCOME_PENDING && step <= UINT8_MAX) {
        atomic_store(&welcome_settings_serial, save_serial);
        atomic_store(&welcome_progress, step);
    }
    if (restart)
        atomic_store(&welcome_restart, true);
}

void Services_FinishWelcome(bool restart)
{
    unsigned pending = WELCOME_PENDING;
    atomic_store(&welcome_settings_serial, save_serial);
    atomic_compare_exchange_strong_explicit(&welcome, &pending, WELCOME_WRITE,
        memory_order_relaxed, memory_order_relaxed);
    atomic_store_explicit(&welcome_restart, restart, memory_order_relaxed);
}

/* Опрос I2C начинается после настройки кодеков на той же шине */
bool Services_Init(Board_t *board)
{
    buttons = xQueueCreate(12, sizeof(ButtonEvent_t));
    changes = xQueueCreate(1, sizeof(SaveRequest_t));
    dates = xQueueCreate(1, sizeof(struct tm));
    readings = xQueueCreate(1, sizeof(Sensors_t));
    touches = xQueueCreate(1, sizeof(Touch_t));
    restores = xQueueCreate(1, sizeof(RestoreRequest_t));
    message_nvs_requests = xQueueCreate(1, sizeof(MessageNvs_t));
    message_nvs_results = xQueueCreate(1, sizeof(MessageNvs_t));
    if (!buttons || !changes || !dates || !readings || !touches)
        return false;

    /* Внешняя R27 задает высокий уровень. Линия RST аппаратная */
    gpio_config_t input = { .pin_bit_mask = 1ULL << boot_pin, .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE, .pull_down_en = GPIO_PULLDOWN_DISABLE, .intr_type = GPIO_INTR_DISABLE };
    if (gpio_config(&input) != ESP_OK)
        return false;
    Button_Init(&key, gpio_get_level(boot_pin) == 0, esp_timer_get_time() / 1000);
    esp_timer_handle_t timer;
    esp_timer_create_args_t poll = { .callback = PollButton, .name = "boot", .skip_unhandled_events = true };
    return esp_timer_create(&poll, &timer) == ESP_OK && esp_timer_start_periodic(timer, 5000) == ESP_OK &&
        xTaskCreatePinnedToCore(ServiceTask, "board", 4096, board, 3, NULL, 0) == pdPASS;
}

/* Возвращает событие без ожидания */
ButtonEvent_t Services_Button(void)
{
    ButtonEvent_t event = BUTTON_NONE;
    xQueueReceive(buttons, &event, 0);
    return event;
}

#ifdef PETBOX_AUDIO_DIAG
/* Стенд воспроизводит штатное событие короткого нажатия. */
bool Services_ProbeShortButton(void)
{
    ButtonEvent_t event = BUTTON_SHORT; // Событие из очереди физической кнопки
    return buttons && xQueueSend(buttons, &event, 0) == pdTRUE;
}
#endif

/* Несколько изменений до записи объединяются в последний снимок */
uint32_t Services_Save(const Settings_t *settings)
{
    if (!++save_serial)
        ++save_serial;
    SaveRequest_t request = { .settings = *settings, .serial = save_serial };
    xQueueOverwrite(changes, &request);
    return request.serial;
}

bool Services_RestoreAndRestart(const Settings_t *settings, uint32_t request)
{
    if (!restores || !storage_ready || !request)
        return false;
    RestoreRequest_t restore = { .settings = *settings, .request = request };
    return xQueueSend(restores, &restore, 0) == pdTRUE;
}

/* Редактор передает целую дату */
bool Services_SetClock(struct tm date)
{
    return xQueueSend(dates, &date, 0) == pdTRUE;
}

/* Последний снимок остается доступен до следующего измерения */
void Services_Read(Sensors_t *sensors)
{
    xQueuePeek(readings, sensors, 0);
}

/* Графика получает координаты без ожидания I2C */
bool Services_Touch(int *x, int *y, uint32_t *contact)
{
    Touch_t touch = {0};
    xQueuePeek(touches, &touch, 0);
    *x = touch.x;
    *y = touch.y;
    if (contact)
        *contact = touch.contact;
    return touch.down;
}

/* Удар может предшествовать опросу датчика, затухающие колебания следуют за ним */
static bool NearPress(uint32_t sample_ms, uint32_t press_ms)
{
    int32_t elapsed_ms = (int32_t)(sample_ms - press_ms);
    return press_ms && elapsed_ms >= -35 && elapsed_ms <= 90;
}

bool Services_PressNear(uint32_t sample_ms)
{
    return NearPress(sample_ms, atomic_load_explicit(&touch_press_ms, memory_order_relaxed)) ||
        NearPress(sample_ms, atomic_load_explicit(&boot_press_ms, memory_order_relaxed));
}
