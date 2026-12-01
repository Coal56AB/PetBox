#include "services.h"

#include <math.h>
#include "driver/gpio.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "nvs_flash.h"

typedef struct {
    int x, y;  // Координаты в пикселях
    bool down; // Признак касания
} Touch_t;
static QueueHandle_t buttons, changes, dates, readings, touches;
static ButtonState_t key;
static nvs_handle_t nvs;
static bool storage_ready;
static const gpio_num_t boot_pin = GPIO_NUM_0;

/* Минимальная подсветка оставляет настройки доступными */
unsigned Setting_Min(Setting_t setting)
{
    if (setting == SET_LIGHT)
        return 5;
    if (setting == SET_SLEEP)
        return 1;
    return 0;
}

/* Срок сна задан в минутах, остальные численные регуляторы в процентах */
unsigned Setting_Max(Setting_t setting)
{
    if (setting == SET_SOUNDS)
        return 1;
    if (setting == SET_SLEEP)
        return 30;
    return 100;
}

/* События BOOT идут прикладной задаче независимо от LVGL */
static void PollButton(void *unused)
{
    uint32_t now_ms = esp_timer_get_time() / 1000;
    ButtonEvent_t event = Button_Update(&key, gpio_get_level(boot_pin) == 0, now_ms);
    if (event != BUTTON_NONE)
        xQueueSend(buttons, &event, 0);
}

/* Читает сенсор с коротким тайм-аутом вне графического потока */
static void PollTouch(Board_t *board)
{
    static Touch_t touch;
    uint8_t reg = 2, sample[5];
    if (board->touch && i2c_master_transmit_receive(board->touch, &reg, 1, sample, sizeof(sample), 25) == ESP_OK) {
        touch.down = sample[0] == 1;
        if (touch.down) {
            int x = ((sample[1] & 15) << 8) | sample[2];
            int y = ((sample[3] & 15) << 8) | sample[4];
            touch.down = x < 360 && y < 360;
            if (touch.down) {
                touch.x = x;
                touch.y = y;
            }
        }
        xQueueOverwrite(touches, &touch);
    }
    else if (touch.down) {
        touch.down = false;
        xQueueOverwrite(touches, &touch);
    }
}

/* RTC, АЦП и NVS публикуют результаты независимо от графического кадра */
static void ServiceTask(void *context)
{
    Board_t *board = context;
    Sensors_t sensors = { .battery_mv = -1, .chip_c = NAN, .storage_error = !storage_ready };
    int64_t next_read = 0;
    for (;;) {
        PollTouch(board);
        Settings_t settings;
        if (xQueueReceive(changes, &settings, 0))
            sensors.storage_error = !storage_ready || nvs_set_blob(nvs, "settings", &settings, sizeof(settings)) ||
                nvs_commit(nvs);

        struct tm date;
        if (xQueueReceive(dates, &date, 0)) {
            sensors.clock_result = Board_SetClock(board, date) ? 1 : -1;
            next_read = 0;
        }
        if (esp_timer_get_time() >= next_read) {
            sensors.clock_valid = Board_ReadClock(board, &sensors.date);
            sensors.battery_mv = Board_BatteryMv();
            BatteryMode_t previous_mode = sensors.battery.mode;
            Battery_Update(&sensors.battery, sensors.battery_mv);
            if (previous_mode != sensors.battery.mode)
                ESP_LOGI("power", "BAT_OUT=%d mV, mode=%s, estimate=%d%%", sensors.battery_mv,
                    sensors.battery.mode == BAT_CONNECTED ? "battery" :
                    sensors.battery.mode == BAT_USB_ONLY ? "USB" : "unknown", sensors.battery.percent);
            sensors.chip_c = Board_ChipTemperature();
            next_read = esp_timer_get_time() + 1000000;
        }
        xQueueOverwrite(readings, &sensors);
        vTaskDelay(pdMS_TO_TICKS(8));
    }
}

/* Старые или поврежденные настройки уступают заводским значениям приложения */
void Services_LoadSettings(Settings_t *settings)
{
    *settings = (Settings_t){ .version = 1, .values = { [SET_LIGHT] = 65, [SET_VOLUME] = 45,
        [SET_SOUNDS] = 1, [SET_SENSE] = 50, [SET_SLEEP] = 5 } };
    storage_ready = nvs_flash_init() == ESP_OK && nvs_open("petbox", NVS_READWRITE, &nvs) == ESP_OK;
    Settings_t stored;
    size_t size = sizeof(stored);
    if (storage_ready && nvs_get_blob(nvs, "settings", &stored, &size) == ESP_OK &&
        size == sizeof(stored) && stored.version == settings->version) {
        for (Setting_t field = 0; field < SET_COUNT; ++field) {
            if (stored.values[field] >= Setting_Min(field) && stored.values[field] <= Setting_Max(field))
                settings->values[field] = stored.values[field];
        }
    }

}

/* Опрос I2C начинается после настройки кодеков на той же шине */
bool Services_Init(Board_t *board)
{
    buttons = xQueueCreate(12, sizeof(ButtonEvent_t));
    changes = xQueueCreate(1, sizeof(Settings_t));
    dates = xQueueCreate(1, sizeof(struct tm));
    readings = xQueueCreate(1, sizeof(Sensors_t));
    touches = xQueueCreate(1, sizeof(Touch_t));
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

/* Несколько изменений до записи объединяются в последний снимок */
void Services_Save(const Settings_t *settings)
{
    xQueueOverwrite(changes, settings);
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
bool Services_Touch(int *x, int *y)
{
    Touch_t touch = {0};
    xQueuePeek(touches, &touch, 0);
    *x = touch.x;
    *y = touch.y;
    return touch.down;
}
