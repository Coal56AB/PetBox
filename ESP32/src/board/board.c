#include "board.h"

#include <math.h>
#include "driver/temperature_sensor.h"
#include "esp_adc/adc_cali_scheme.h"
#include "esp_adc/adc_oneshot.h"
#include "esp_attr.h"
#include "esp_check.h"
#include "esp_memory_utils.h"
#include "esp_vfs_fat.h"
#include "driver/sdmmc_host.h"
#include "sdmmc_cmd.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include <string.h>

enum { RTC_FORMAT_2000 = 0xb2, CARD_SECTOR_BYTES = 512, CARD_RETRY_MS = 150 };
static adc_oneshot_unit_handle_t adc;
static adc_cali_handle_t calibration;
static temperature_sensor_handle_t temperature;
static DMA_ATTR uint8_t card_sector[CARD_SECTOR_BYTES]; // Внутренний буфер по позиции байта сектора
static StaticSemaphore_t card_sector_lock_storage; // Память общего мьютекса чтения и записи
static SemaphoreHandle_t card_sector_lock; // Владелец буфера до конца синхронного обмена

/* Добавляет устройство с семибитным адресом на общую шину */
static esp_err_t AddDevice(Board_t *board, unsigned address, i2c_master_dev_handle_t *device)
{
    i2c_device_config_t config = { .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = address, .scl_speed_hz = 400000 };
    return i2c_master_bus_add_device(board->bus, &config, device);
}

/* Включает измерители при наличии заводской калибровки АЦП */
static void InitMeasurements(void)
{
    adc_oneshot_unit_init_cfg_t unit = { .unit_id = ADC_UNIT_1 };
    adc_oneshot_chan_cfg_t channel = { .atten = ADC_ATTEN_DB_12, .bitwidth = ADC_BITWIDTH_DEFAULT };
    adc_cali_curve_fitting_config_t curve = { .unit_id = ADC_UNIT_1, .chan = ADC_CHANNEL_7,
        .atten = ADC_ATTEN_DB_12, .bitwidth = ADC_BITWIDTH_DEFAULT };
    if (adc_oneshot_new_unit(&unit, &adc) == ESP_OK &&
        adc_oneshot_config_channel(adc, ADC_CHANNEL_7, &channel) == ESP_OK)
        adc_cali_create_scheme_curve_fitting(&curve, &calibration);

    temperature_sensor_config_t range = TEMPERATURE_SENSOR_CONFIG_DEFAULT(10, 80);
    if (temperature_sensor_install(&range, &temperature) == ESP_OK &&
        temperature_sensor_enable(temperature) != ESP_OK) {
        temperature_sensor_uninstall(temperature);
        temperature = NULL;
    }
}

/* Сбрасывает только экран и сенсор через P0 и P1 расширителя */
esp_err_t Board_Init(Board_t *board)
{
    InitMeasurements();
    i2c_master_bus_config_t config = { .i2c_port = 0, .sda_io_num = 11, .scl_io_num = 10,
        .clk_source = I2C_CLK_SRC_DEFAULT, .glitch_ignore_cnt = 7, .flags.enable_internal_pullup = true };
    ESP_RETURN_ON_ERROR(i2c_new_master_bus(&config, &board->bus), "board", "I2C");
    ESP_RETURN_ON_ERROR(AddDevice(board, 0x51, &board->rtc), "board", "RTC");
    ESP_RETURN_ON_ERROR(AddDevice(board, 0x15, &board->touch), "board", "CST816");

    i2c_master_dev_handle_t expander;
    ESP_RETURN_ON_ERROR(AddDevice(board, 0x20, &expander), "board", "TCA9554");
    const uint8_t low[] = { 1, 0xfc }, direction[] = { 3, 0xfc }, high[] = { 1, 0xff };
    esp_err_t err = i2c_master_transmit(expander, low, sizeof(low), 25);
    if (err == ESP_OK)
        err = i2c_master_transmit(expander, direction, sizeof(direction), 25);
    vTaskDelay(pdMS_TO_TICKS(10));
    if (err == ESP_OK)
        err = i2c_master_transmit(expander, high, sizeof(high), 25);
    i2c_master_bus_rm_device(expander);
    vTaskDelay(pdMS_TO_TICKS(50));

    /* Сенсор остается доступным при длительном отсутствии касаний */
    const uint8_t awake[] = { 0xfe, 1 };
    i2c_master_transmit(board->touch, awake, sizeof(awake), 25);
    return err;
}

/* Буфер из Flash или PSRAM проходит через внутренний сектор платы. */
static bool CardBufferAligned(int slot, const void *buffer, size_t size)
{
    return esp_ptr_dma_capable(buffer) && sdmmc_host_check_buffer_alignment(slot, buffer, size);
}

esp_err_t __real_sdmmc_read_sectors(sdmmc_card_t *card, void *target, size_t first, size_t count);
esp_err_t __real_sdmmc_write_sectors(sdmmc_card_t *card, const void *source, size_t first, size_t count);

/* Выделение временного буфера SDK зависит от свободной DMA-памяти. У платы сектор зарезервирован заранее. */
static esp_err_t CardTransfer(sdmmc_card_t *card, uint8_t *target, const uint8_t *source,
    size_t first, size_t count, bool writing)
{
    if (!count)
        return ESP_OK;

    const void *memory = writing ? source : target;
    size_t bytes = card->csd.sector_size;
    if (card->host.check_buffer_alignment != CardBufferAligned ||
        (bytes && count <= SIZE_MAX / bytes && CardBufferAligned(card->host.slot, memory, bytes * count)))
        return writing ? __real_sdmmc_write_sectors(card, source, first, count) :
            __real_sdmmc_read_sectors(card, target, first, count);
    if (!memory)
        return ESP_ERR_INVALID_ARG;
    if (!bytes || bytes > sizeof(card_sector) || first > card->csd.capacity || count > card->csd.capacity - first)
        return ESP_ERR_INVALID_SIZE;
    if (xSemaphoreTake(card_sector_lock, portMAX_DELAY) != pdTRUE)
        return ESP_ERR_TIMEOUT;

    esp_err_t result = ESP_OK;
    for (size_t index = 0; index < count; ++index) {
        /* Общий сектор остаётся под мьютексом во время передачи и копирования. */
        if (writing) {
            memcpy(card_sector, source + index * bytes, bytes);
            result = __real_sdmmc_write_sectors(card, card_sector, first + index, 1);
        } else {
            result = __real_sdmmc_read_sectors(card, card_sector, first + index, 1);
            if (result == ESP_OK)
                memcpy(target + index * bytes, card_sector, bytes);
        }
        if (result != ESP_OK)
            break;
    }
    xSemaphoreGive(card_sector_lock);
    return result;
}

esp_err_t __wrap_sdmmc_read_sectors(sdmmc_card_t *card, void *target, size_t first, size_t count)
{
    return CardTransfer(card, target, NULL, first, count, false);
}

esp_err_t __wrap_sdmmc_write_sectors(sdmmc_card_t *card, const void *source, size_t first, size_t count)
{
    return CardTransfer(card, NULL, source, first, count, true);
}

/* Однобитный SDMMC оставляет остальные линии карты свободными */
bool Board_MountCard(void)
{
    sdmmc_host_t host = SDMMC_HOST_DEFAULT();
    card_sector_lock = xSemaphoreCreateMutexStatic(&card_sector_lock_storage);
    if (!card_sector_lock || !CardBufferAligned(host.slot, card_sector, sizeof(card_sector)))
        return false;
    host.check_buffer_alignment = CardBufferAligned;
    sdmmc_slot_config_t slot = SDMMC_SLOT_CONFIG_DEFAULT();
    slot.width = 1;
    slot.clk = 14;
    slot.cmd = 17;
    slot.d0 = 16;
    esp_vfs_fat_sdmmc_mount_config_t config = { .max_files = 4, .format_if_mount_failed = false };
    sdmmc_card_t *card;
    esp_err_t result = esp_vfs_fat_sdmmc_mount("/sd", &host, &slot, &config, &card);
    // После тёплого сброса питание карты сохраняется, и первой инициализации может не хватить времени.
    if (result == ESP_ERR_TIMEOUT) {
        vTaskDelay(pdMS_TO_TICKS(CARD_RETRY_MS));
        result = esp_vfs_fat_sdmmc_mount("/sd", &host, &slot, &config, &card);
    }
    return result == ESP_OK;
}

/* Декодирует десятичные цифры и отбрасывает поврежденный BCD */
static int Decimal(uint8_t bcd)
{
    if ((bcd & 15) > 9 || (bcd >> 4) > 9)
        return -1;
    return (bcd >> 4) * 10 + (bcd & 15);
}

/* Длительность февраля учитывает правило столетий */
int Board_MonthDays(int year, int month)
{
    static const int days[] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
    if (month < 1 || month > 12)
        return 0;
    return days[month - 1] + (month == 2 && year % 4 == 0 && (year % 100 != 0 || year % 400 == 0));
}

/* Отбрасывает остановку генератора, неподдерживаемый режим и неверные даты */
bool Board_ReadClock(const Board_t *board, struct tm *date)
{
    uint8_t reg = 0, data[11];
    if (!board->rtc || i2c_master_transmit_receive(board->rtc, &reg, 1, data, sizeof(data), 15) != ESP_OK ||
        (data[0] & 0x22) || data[3] != RTC_FORMAT_2000 || (data[4] & 0x80))
        return false;

    int year = Decimal(data[10]), month = Decimal(data[9]), day = Decimal(data[7]);
    int hour = Decimal(data[6]), minute = Decimal(data[5]), second = Decimal(data[4]);
    if (year < 0 || day < 1 || day > Board_MonthDays(2000 + year, month) ||
        hour < 0 || hour > 23 || minute < 0 || minute > 59 || second < 0 || second > 59)
        return false;

    *date = (struct tm){ .tm_year = year + 100, .tm_mon = month - 1, .tm_mday = day,
        .tm_hour = hour, .tm_min = minute, .tm_sec = second };
    return mktime(date) != (time_t)-1;
}

/* Кодирует число 0-99 в регистр часов */
static uint8_t Bcd(int number)
{
    return ((number / 10) << 4) | (number % 10);
}

/* Сохраняет календарь одной транзакцией с нулевой секундой */
bool Board_SetClock(const Board_t *board, struct tm date)
{
    if (!board->rtc || date.tm_year < 100 || date.tm_year > 199 || date.tm_mday < 1 ||
        date.tm_mday > Board_MonthDays(date.tm_year + 1900, date.tm_mon + 1) ||
        date.tm_hour < 0 || date.tm_hour > 23 || date.tm_min < 0 || date.tm_min > 59 ||
        date.tm_sec < 0 || date.tm_sec > 59)
        return false;
    if (mktime(&date) == (time_t)-1)
        return false;

    uint8_t reg = 0, control;
    if (i2c_master_transmit_receive(board->rtc, &reg, 1, &control, 1, 15) != ESP_OK)
        return false;
    uint8_t mode[] = { reg, control & ~0x22 };
    uint8_t calendar[] = { 3, RTC_FORMAT_2000, Bcd(date.tm_sec), Bcd(date.tm_min), Bcd(date.tm_hour), Bcd(date.tm_mday),
        date.tm_wday, Bcd(date.tm_mon + 1), Bcd(date.tm_year - 100) };
    return i2c_master_transmit(board->rtc, mode, sizeof(mode), 15) == ESP_OK &&
        i2c_master_transmit(board->rtc, calendar, sizeof(calendar), 15) == ESP_OK;
}

/* Делитель 200 кОм и 100 кОм дает треть напряжения BAT_OUT */
int Board_BatteryMv(void)
{
    int raw, mv;
    if (!calibration || adc_oneshot_read(adc, ADC_CHANNEL_7, &raw) != ESP_OK ||
        adc_cali_raw_to_voltage(calibration, raw, &mv) != ESP_OK)
        return -1;
    return mv * 3;
}

/* Датчик измеряет температуру внутри микроконтроллера */
float Board_ChipTemperature(void)
{
    float value;
    if (temperature && temperature_sensor_get_celsius(temperature, &value) == ESP_OK)
        return value;
    return NAN;
}
