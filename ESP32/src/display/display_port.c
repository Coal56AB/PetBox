#include "display_port.h"
#include "lvgl_pool.h"
#include "sensors/services.h"
#include "diagnostics/performance.h"

#include <stdatomic.h>
#include <string.h>
#include "driver/ledc.h"
#include "driver/spi_master.h"
#include "esp_check.h"
#include "esp_heap_caps.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_st77916.h"
#ifdef PETBOX_AUDIO_DIAG
#include "esp_timer.h"
#endif
#include "panel_table.inc"

/* Широкие полосы LVGL сокращают число обходов объектов. Буфер SPI остается во внутренней SRAM. */
enum { WIDTH = 360, DRAW_ROWS = 36, DMA_ROWS = 12 };
enum { DMA_IDLE, DMA_PART, DMA_LAST };
static esp_lcd_panel_handle_t panel;
static esp_lcd_panel_io_handle_t pixel_io;
static lv_disp_drv_t display;
static lv_indev_drv_t pointer;
static lv_disp_draw_buf_t draw_buffer;
static void *lvgl_pool;
static lv_color_t *dma_pixels; // Пиксели полосы SPI по строкам
static atomic_uint dma_state; // Состояние передачи и признак последней части полосы LVGL
static TouchSample_t touch_sample;
static TaskHandle_t graphics_task;
static bool panel_showing = true; // Состояние выдачи изображения и инвалидирования LVGL
static atomic_bool transferred;

#ifdef PETBOX_AUDIO_DIAG
typedef struct {
    int x, y;                  // Начальная точка, пиксели
    int end_x, end_y;           // Конечная точка, пиксели
    unsigned duration_ms;      // Длительность удержания, мс
    unsigned id;               // Номер принятого контакта
} ProbeGesture_t;

static ProbeGesture_t probe_gesture;
static portMUX_TYPE probe_lock = portMUX_INITIALIZER_UNLOCKED;
static atomic_uint probe_done;
static bool probe_pressed; // Последний отсчет синтетического контакта в задаче графики

unsigned Display_ProbeGesture(int x, int y, int end_x, int end_y, unsigned duration_ms)
{
    if ((unsigned)x >= WIDTH || (unsigned)y >= WIDTH || (unsigned)end_x >= WIDTH ||
        (unsigned)end_y >= WIDTH || duration_ms < 70 || duration_ms > 3000 || !Display_HasTransfer())
        return 0;
    portENTER_CRITICAL(&probe_lock);
    unsigned id = 0;
    if (probe_gesture.id == atomic_load(&probe_done)) {
        id = probe_gesture.id + 1;
        if (!id)
            id = 1;
        probe_gesture = (ProbeGesture_t){x, y, end_x, end_y, duration_ms, id};
    }
    portEXIT_CRITICAL(&probe_lock);
    return id;
}

unsigned Display_ProbeGestureDone(void)
{
    return atomic_load(&probe_done);
}

bool Display_ProbeTouchDown(void)
{
    return probe_pressed;
}

/* Первый опрос начинает отсчет. Физический контакт заканчивается до подмены. */
static unsigned ReadProbeGesture(bool last_down, int *x, int *y, bool *down, uint32_t *contact)
{
    static int64_t started_ms;
    portENTER_CRITICAL(&probe_lock);
    ProbeGesture_t gesture = probe_gesture;
    portEXIT_CRITICAL(&probe_lock);
    if (gesture.id == atomic_load(&probe_done) || (!started_ms && (last_down || *down)))
        return 0;

    int64_t now_ms = esp_timer_get_time() / 1000;
    if (!started_ms)
        started_ms = now_ms;
    int elapsed = now_ms - started_ms;
    int duration = gesture.duration_ms;
    probe_pressed = elapsed < duration;
    *down = probe_pressed;
    if (!*down) {
        started_ms = 0;
        elapsed = duration;
    }
    *x = gesture.x + (gesture.end_x - gesture.x) * elapsed / duration;
    *y = gesture.y + (gesture.end_y - gesture.y) * elapsed / duration;
    *contact = gesture.id;
    return gesture.id;
}
#endif

/* Завершение DMA возвращает буфер библиотеке LVGL */
static bool TransferDone(esp_lcd_panel_io_handle_t io, esp_lcd_panel_io_event_data_t *event, void *ctx)
{
    atomic_store_explicit(&transferred, true, memory_order_relaxed);
    Performance_Done();
    if (atomic_exchange(&dma_state, DMA_IDLE) == DMA_LAST)
        lv_disp_flush_ready(&display);
    BaseType_t wake = pdFALSE;
    vTaskNotifyGiveFromISR(graphics_task, &wake);
    /* SPI в ESP-IDF 5.5 игнорирует возвращаемое значение обработчика. */
    if (wake)
        portYIELD_FROM_ISR();
    return wake == pdTRUE;
}

bool Display_HasTransfer(void)
{
    return atomic_load_explicit(&transferred, memory_order_relaxed);
}

/* Задача ждет возврата буфера только при занятой DMA */
static void WaitFlush(lv_disp_drv_t *driver)
{
    Performance_Wait(true);
    ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(20));
    Performance_Wait(false);
}

/* Окно SPI заново задается для каждой части широкой полосы LVGL. */
static bool QueueStripe(const lv_area_t *area, size_t count, unsigned state, bool last_frame)
{
    uint8_t columns[] = { area->x1 >> 8, area->x1, area->x2 >> 8, area->x2 };
    uint8_t rows[] = { area->y1 >> 8, area->y1, area->y2 >> 8, area->y2 };
    Performance_Flush(last_frame);
    atomic_store(&dma_state, state);
    if (esp_lcd_panel_io_tx_param(pixel_io, 0x02002a00, columns, sizeof(columns)) != ESP_OK ||
        esp_lcd_panel_io_tx_param(pixel_io, 0x02002b00, rows, sizeof(rows)) != ESP_OK ||
        esp_lcd_panel_io_tx_color(pixel_io, 0x32002c00, dma_pixels, count * sizeof(*dma_pixels)) != ESP_OK) {
        atomic_store(&dma_state, DMA_IDLE);
        Performance_Failed();
        return false;
    }
    Performance_Queued();
    return true;
}

/* Четная ширина RGB565 сохраняет длину DMA кратной четырем байтам. */
static void RoundArea(lv_disp_drv_t *driver, lv_area_t *area)
{
    area->x1 &= ~1;
    area->x2 |= 1;
}

/* Последняя часть возвращает LVGL полосу, пока следующая может рисоваться в другой. */
static void Flush(lv_disp_drv_t *driver, const lv_area_t *area, lv_color_t *pixels)
{
    if (!panel_showing) {
        lv_disp_flush_ready(driver);
        return;
    }
    unsigned width = lv_area_get_width(area);
    lv_area_t stripe = *area;
    for (int first = area->y1; first <= area->y2; first = stripe.y2 + 1) {
        stripe.y1 = first;
        stripe.y2 = LV_MIN(first + WIDTH * DMA_ROWS / width - 1, area->y2);
        size_t count = lv_area_get_size(&stripe);
        bool last = stripe.y2 == area->y2;
        while (atomic_load(&dma_state) != DMA_IDLE)
            WaitFlush(driver);
        memcpy(dma_pixels, pixels, count * sizeof(*pixels));
        if (!QueueStripe(&stripe, count, last ? DMA_LAST : DMA_PART, last && lv_disp_flush_is_last(driver))) {
            lv_disp_flush_ready(driver);
            return;
        }
        pixels += count;
    }
}

/* Координаты одного отсчета поступают жестам и стандартным кнопкам */
static void ReadTouch(lv_indev_drv_t *driver, lv_indev_data_t *data)
{
    static lv_point_t last;
    static uint32_t last_contact;
    static bool last_down;
    int x, y;
    uint32_t contact;
    bool down = Services_Touch(&x, &y, &contact);
#ifdef PETBOX_AUDIO_DIAG
    unsigned probe_id = ReadProbeGesture(last_down, &x, &y, &down, &contact);
#endif
    if (down && last_down && contact != last_contact) {
        /* Между опросами LVGL сенсор уже успел начать новое касание */
        data->point = last;
        data->state = LV_INDEV_STATE_RELEASED;
        data->continue_reading = true;
        last_down = false;
        touch_sample(false, last.x, last.y);
        return;
    }

    last = (lv_point_t){ x, y };
    last_contact = contact;
    last_down = down;
    data->point = last;
    data->state = down ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
    touch_sample(down, last.x, last.y);
#ifdef PETBOX_AUDIO_DIAG
    if (probe_id && !down)
        atomic_store(&probe_done, probe_id);
#endif
}

/* Настраивает частоту чтения ID отдельно от частоты передачи изображения */
static esp_err_t InitPanel(void)
{
    spi_bus_config_t spi = { .sclk_io_num = 40, .data0_io_num = 46, .data1_io_num = 45,
        .data2_io_num = 42, .data3_io_num = 41, .data4_io_num = -1, .data5_io_num = -1,
        .data6_io_num = -1, .data7_io_num = -1, .max_transfer_sz = WIDTH * DMA_ROWS * 2 };
    ESP_RETURN_ON_ERROR(spi_bus_initialize(SPI2_HOST, &spi, SPI_DMA_CH_AUTO), "lcd", "SPI");

    esp_lcd_panel_io_spi_config_t link = { .cs_gpio_num = 21, .dc_gpio_num = -1,
        .pclk_hz = 3000000, .trans_queue_depth = 3, .lcd_cmd_bits = 32, .lcd_param_bits = 8,
        .flags.quad_mode = true };
    esp_lcd_panel_io_handle_t io;
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_io_spi(SPI2_HOST, &link, &io), "lcd", "ID");
    uint8_t id[4] = {0};
    esp_err_t read = esp_lcd_panel_io_rx_param(io, 0x0b000400, id, sizeof(id));
    ESP_RETURN_ON_ERROR(esp_lcd_panel_io_del(io), "lcd", "ID");
    ESP_RETURN_ON_ERROR(read, "lcd", "ID");

    /* У двух партий ST77916 различаются таблицы питания матрицы */
    st77916_vendor_config_t vendor = { .flags.use_qspi_interface = true };
    if (id[0] == 0 && id[1] == 2 && id[2] == 0x7f && id[3] == 0x7f) {
        vendor.init_cmds = vendor_specific_init_new;
        vendor.init_cmds_size = sizeof(vendor_specific_init_new) / sizeof(vendor_specific_init_new[0]);
    }

    link.pclk_hz = 80000000;
    link.on_color_trans_done = TransferDone;
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_io_spi(SPI2_HOST, &link, &io), "lcd", "QSPI");
    esp_lcd_panel_dev_config_t config = { .reset_gpio_num = -1, .rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB,
        .bits_per_pixel = 16, .vendor_config = &vendor };
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_st77916(io, &config, &panel), "lcd", "ST77916");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_reset(panel), "lcd", "RST");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_init(panel), "lcd", "ST77916");
    pixel_io = io;
    return esp_lcd_panel_disp_on_off(panel, true);
}

/* Подсветка остается выключенной до готовности графики */
static esp_err_t InitBacklight(void)
{
    ledc_timer_config_t timer = { .speed_mode = LEDC_LOW_SPEED_MODE, .duty_resolution = LEDC_TIMER_12_BIT,
        .timer_num = LEDC_TIMER_0, .freq_hz = 5000, .clk_cfg = LEDC_AUTO_CLK };
    ledc_channel_config_t light = { .gpio_num = 5, .speed_mode = LEDC_LOW_SPEED_MODE,
        .channel = LEDC_CHANNEL_0, .timer_sel = LEDC_TIMER_0 };
    ESP_RETURN_ON_ERROR(ledc_timer_config(&timer), "lcd", "PWM");
    return ledc_channel_config(&light);
}

void *Display_LvglPool(size_t size)
{
    return size == LV_MEM_SIZE ? lvgl_pool : NULL;
}

/* Объекты и две полосы отрисовки находятся в PSRAM. Буфер SPI выделяется отдельно. */
esp_err_t Display_Init(TouchSample_t sample)
{
    graphics_task = xTaskGetCurrentTaskHandle();
    touch_sample = sample;

    lvgl_pool = heap_caps_malloc(LV_MEM_SIZE, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    ESP_RETURN_ON_FALSE(lvgl_pool, ESP_ERR_NO_MEM, "lcd", "LVGL PSRAM");
    lv_color_t *pixels = heap_caps_malloc(WIDTH * DRAW_ROWS * sizeof(*pixels), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    lv_color_t *next = heap_caps_malloc(WIDTH * DRAW_ROWS * sizeof(*next), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    dma_pixels = heap_caps_malloc(WIDTH * DMA_ROWS * sizeof(*dma_pixels), MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    esp_err_t result = ESP_ERR_NO_MEM;
    if (!pixels || !next || !dma_pixels)
        goto failed;
    result = InitPanel();
    if (result == ESP_OK)
        result = InitBacklight();
    if (result != ESP_OK)
        goto failed;

    lv_init();
    lv_disp_draw_buf_init(&draw_buffer, pixels, next, WIDTH * DRAW_ROWS);
    lv_disp_drv_init(&display);
    display.hor_res = WIDTH;
    display.ver_res = WIDTH;
    display.draw_buf = &draw_buffer;
    display.flush_cb = Flush;
    display.rounder_cb = RoundArea;
    display.wait_cb = WaitFlush;
    display.render_start_cb = Performance_Start;
    if (!lv_disp_drv_register(&display))
        goto lvgl_failed;

    lv_indev_drv_init(&pointer);
    pointer.type = LV_INDEV_TYPE_POINTER;
    pointer.read_cb = ReadTouch;
    if (lv_indev_drv_register(&pointer))
        return ESP_OK;

lvgl_failed:
    /* Драйверы еще не обслуживают события, LVGL освобождает ссылки до возврата пула */
    lv_deinit();
    result = ESP_ERR_NO_MEM;
failed:
    heap_caps_free(dma_pixels);
    dma_pixels = NULL;
    heap_caps_free(next);
    heap_caps_free(pixels);
    heap_caps_free(lvgl_pool);
    lvgl_pool = NULL;
    return result;
}

/* Нулевая яркость отключает выдачу изображения, опрос касаний остается у LVGL. */
void Display_Brightness(unsigned percent)
{
    static unsigned previous = 101;
    if (percent > 100)
        percent = 100;
    if (percent && !panel_showing) {
        if (esp_lcd_panel_disp_on_off(panel, true) != ESP_OK)
            return;
        panel_showing = true;
        lv_disp_enable_invalidation(NULL, true);
        lv_obj_invalidate(lv_scr_act());
    }
    if (percent != previous &&
        ledc_set_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0, percent * 4095 / 100) == ESP_OK &&
        ledc_update_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0) == ESP_OK)
        previous = percent;
    if (!percent && !previous && panel_showing && esp_lcd_panel_disp_on_off(panel, false) == ESP_OK) {
        panel_showing = false;
        lv_disp_enable_invalidation(NULL, false);
    }
}
