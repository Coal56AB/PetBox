#include "display_port.h"
#include "lvgl_pool.h"
#include "sensors/services.h"
#include "diagnostics/performance.h"

#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include "driver/ledc.h"
#include "driver/spi_master.h"
#include "esp_check.h"
#include "esp_heap_caps.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_st77916.h"
#include "esp_timer.h"
#include "panel_table.inc"
#ifdef PETBOX_AUDIO_DIAG
#include "freertos/semphr.h"
#endif

/* Широкие полосы LVGL сокращают число обходов объектов. Буфер SPI остается во внутренней SRAM. */
enum { WIDTH = 360, DRAW_ROWS = 36, DMA_ROWS = 12 };
#ifdef PETBOX_AUDIO_DIAG
static atomic_bool probe_continue_frame = true; // Стенд проверяет продолжение записи GRAM

void Display_ProbeContinueFrame(bool enabled)
{
    atomic_store(&probe_continue_frame, enabled);
}
#endif

/* Диагностическая сборка позволяет сравнить способ передачи цельного окна. */
static bool ContinueFrame(void)
{
#ifdef PETBOX_AUDIO_DIAG
    return atomic_load(&probe_continue_frame);
#else
    return true;
#endif
}
enum { DIRECT_FRAME_PRIORITY = 5 }; // Приоритет сборки кадра над обработкой имени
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
static bool direct_active; // Полосами дисплея владеет прямой вывод

enum { SLIDE_FRAME_US = 14000, REVERSE_FRAME_US = 16000 }; // Минимальные интервалы кадров, мкс
static lv_color_t *slide_pixels;      // RGB565 входящего экрана по индексу y * WIDTH + x
static lv_indev_t *slide_pointer;     // Устройство ввода на время прямого вывода
static int64_t slide_started_us;      // Начало движения, мкс
static int64_t slide_next_us;         // Ближайшее обновление, мкс
static int64_t slide_duration_us;     // Длительность движения, мкс
static unsigned slide_width;          // Видимая ширина входящего экрана, пиксели

static lv_color_t *reverse_cache; // Переданные пиксели сохраняемой страницы по индексу y * WIDTH + x
static lv_obj_t *cache_screen;    // Источник сохранённого растра и его штатных обновлений
static lv_obj_t *reverse_target;  // Неподвижная страница под уходящим растром
static lv_color_t *push_outgoing; // RGB565 уходящего экрана по индексу y * WIDTH + x
static lv_obj_t *slide_dots;       // Неподвижные точки входящей вкладки
static bool push_left;           // Направление движения экранов
static lv_color_t *push_prepared; // RGB565 предварительно снятого экрана по индексу y * WIDTH + x
static lv_obj_t *push_prepared_screen; // Источник предварительного растра

void Display_ForgetSlide(void)
{
    if (reverse_cache)
        heap_caps_free(reverse_cache);
    reverse_cache = NULL;
    cache_screen = NULL;
}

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
static _Atomic(lv_color_t *) probe_frame; // Буфер запроса из задачи USB
static lv_color_t *probe_render; // Буфер активного снимка в задаче графики
static unsigned probe_pixels; // Число отрисованных пикселей снимка
static atomic_bool probe_frame_ok;

enum { SHADOW_OFF, SHADOW_BEGIN, SHADOW_ON, SHADOW_END };
enum { SHADOW_TIMEOUT_MS = 1500 }; // Срок ответа на команду USB, мс
static atomic_uint shadow_state; // Запрос USB и подтверждённое состояние графической задачи
static lv_color_t *shadow_pixels; // Пиксели успешно поставленных полос по индексу y * WIDTH + x
static StaticSemaphore_t shadow_lock_storage; // Память блокировки между записью полосы и чтением USB
static SemaphoreHandle_t shadow_lock; // Владелец растра на время копирования
static int shadow_rows; // Число начальных полноширинных строк, -1 при ошибке передачи
static bool shadow_last; // Полоса завершает целый кадр

/* USB запрашивает смену режима. Буфер выделяет и освобождает графическая задача. */
bool Display_ProbeShadow(bool enable)
{
    unsigned goal = enable ? SHADOW_ON : SHADOW_OFF;
    if (atomic_load(&shadow_state) == goal)
        return true;
    if (enable && !Display_HasTransfer())
        return false;
    unsigned request = enable ? SHADOW_BEGIN : SHADOW_END;
    atomic_store(&shadow_state, request);
    int64_t deadline = esp_timer_get_time() + SHADOW_TIMEOUT_MS * 1000;
    while (atomic_load(&shadow_state) == request && esp_timer_get_time() < deadline)
        vTaskDelay(1);
    if (enable)
        atomic_compare_exchange_strong(&shadow_state, &request, SHADOW_END);
    return atomic_load(&shadow_state) == goal;
}

/* Чтение допускается после последней полосы. Предыдущие частичные кадры уже лежат в растре. */
static bool ReadShadow(lv_color_t *pixels)
{
    int64_t deadline = esp_timer_get_time() + SHADOW_TIMEOUT_MS * 1000;
    while (esp_timer_get_time() < deadline) {
        if (xSemaphoreTake(shadow_lock, 1) == pdTRUE) {
            bool failed = shadow_rows < 0;
            // Последняя полоса уже в очереди. Следующая запись в растр ждёт снимка USB.
            while (!failed && shadow_last && atomic_load(&dma_state) != DMA_IDLE && esp_timer_get_time() < deadline)
                vTaskDelay(1);
            bool ready = !failed && shadow_last && atomic_load(&dma_state) == DMA_IDLE;
            if (ready)
                memcpy(pixels, shadow_pixels, WIDTH * WIDTH * sizeof(*pixels));
            xSemaphoreGive(shadow_lock);
            if (ready || failed)
                return ready;
        }
        vTaskDelay(1);
    }
    return false;
}

bool Display_ProbeFrame(lv_color_t *pixels)
{
    if (atomic_load(&shadow_state) == SHADOW_ON)
        return ReadShadow(pixels);
    if (!Display_HasTransfer())
        return false;
    atomic_store(&probe_frame_ok, false);
    atomic_store(&probe_frame, pixels);
    while (atomic_load(&probe_frame))
        vTaskDelay(pdMS_TO_TICKS(10));
    return atomic_load(&probe_frame_ok);
}

void Display_ProbePoll(void)
{
    unsigned state = atomic_load(&shadow_state);
    if (state == SHADOW_BEGIN || state == SHADOW_END) {
        heap_caps_free(shadow_pixels);
        shadow_pixels = NULL;
        if (state == SHADOW_BEGIN && panel_showing && !slide_pixels && !direct_active &&
            lv_disp_is_invalidation_enabled(NULL)) {
            if (!shadow_lock)
                shadow_lock = xSemaphoreCreateMutexStatic(&shadow_lock_storage);
            if (shadow_lock)
                shadow_pixels = heap_caps_malloc(WIDTH * WIDTH * sizeof(*shadow_pixels),
                    MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
            if (shadow_pixels) {
                shadow_rows = 0;
                shadow_last = false;
                lv_obj_invalidate(lv_layer_top());
                lv_refr_now(NULL);
                int64_t deadline = esp_timer_get_time() + SHADOW_TIMEOUT_MS * 1000;
                while (atomic_load(&dma_state) != DMA_IDLE && esp_timer_get_time() < deadline)
                    vTaskDelay(1);
                if (shadow_rows != WIDTH || !shadow_last || atomic_load(&dma_state) != DMA_IDLE) {
                    heap_caps_free(shadow_pixels);
                    shadow_pixels = NULL;
                }
            }
        }
        unsigned result = shadow_pixels ? SHADOW_ON : SHADOW_OFF;
        atomic_compare_exchange_strong(&shadow_state, &state, result);
    }
    // Полный снимок ждёт возврата инвалидирования и загрузки конечного экрана.
    if (slide_pixels || direct_active)
        return;
    probe_render = atomic_load(&probe_frame);
    if (!probe_render)
        return;
    if (panel_showing) {
        probe_pixels = 0;
        // Верхний слой неподвижен и охватывает обе страницы во время сдвига.
        lv_obj_invalidate(lv_layer_top());
        lv_refr_now(NULL);
        atomic_store(&probe_frame_ok, probe_pixels == WIDTH * WIDTH);
    }
    probe_render = NULL;
    atomic_store(&probe_frame, NULL);
}

unsigned Display_ProbeBrightness(void)
{
    return (ledc_get_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0) * 100 + 2047) / 4095;
}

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

/* Первая полоса задаёт окно области, следующие могут продолжить запись GRAM. */
static bool QueueStripe(const lv_area_t *area, size_t count, unsigned state, bool last_frame, bool set_columns, int window_end_y)
{
    uint8_t columns[] = { area->x1 >> 8, area->x1, area->x2 >> 8, area->x2 };
    int end_row = window_end_y >= 0 ? window_end_y : area->y2;
    uint8_t rows[] = { area->y1 >> 8, area->y1, end_row >> 8, end_row };
    // После первого окна WRMEMC продолжает запись в следующую строку GRAM.
    bool continuation = window_end_y >= 0 && !set_columns;
    Performance_Flush(last_frame);
    atomic_store(&dma_state, state);
    if ((set_columns && esp_lcd_panel_io_tx_param(pixel_io, 0x02002a00, columns, sizeof(columns)) != ESP_OK) ||
        (!continuation && esp_lcd_panel_io_tx_param(pixel_io, 0x02002b00, rows, sizeof(rows)) != ESP_OK) ||
        esp_lcd_panel_io_tx_color(pixel_io, continuation ? 0x32003c00 : 0x32002c00,
            dma_pixels, count * sizeof(*dma_pixels)) != ESP_OK) {
        atomic_store(&dma_state, DMA_IDLE);
        Performance_Failed();
#ifdef PETBOX_AUDIO_DIAG
        if (shadow_pixels) {
            xSemaphoreTake(shadow_lock, portMAX_DELAY);
            shadow_rows = -1;
            xSemaphoreGive(shadow_lock);
        }
#endif
        return false;
    }
    Performance_Queued();
#ifdef PETBOX_AUDIO_DIAG
    if (shadow_pixels) {
        unsigned width = lv_area_get_width(area);
        xSemaphoreTake(shadow_lock, portMAX_DELAY);
        for (int y = area->y1; y <= area->y2; ++y)
            memcpy(shadow_pixels + y * WIDTH + area->x1, dma_pixels + (y - area->y1) * width,
                width * sizeof(*shadow_pixels));
        if (shadow_rows == area->y1 && width == WIDTH)
            shadow_rows = area->y2 + 1;
        shadow_last = last_frame;
        xSemaphoreGive(shadow_lock);
    }
#endif
    return true;
}

bool Display_DirectBegin(void)
{
    if (!panel_showing || direct_active || slide_pixels || !lv_disp_is_invalidation_enabled(NULL))
        return false;
    while (atomic_load(&dma_state) != DMA_IDLE)
        WaitFlush(&display);
    _lv_inv_area(NULL, NULL);
    lv_disp_enable_invalidation(NULL, false);
    direct_active = true;
    return true;
}

bool Display_DirectPending(void)
{
#ifdef PETBOX_AUDIO_DIAG
    return atomic_load(&probe_frame) != NULL;
#else
    return false;
#endif
}

/* Следующая полоса готовится в PSRAM во время передачи предыдущей. */
bool Display_DirectFrame(DisplayDirectFill_t fill, DisplayDirectOverlay_t overlay)
{
    if (!direct_active || !panel_showing || !fill)
        return false;
    // Между кадрами и при удержании пальца действует обычный приоритет графики.
    UBaseType_t priority = uxTaskPriorityGet(NULL);
    if (priority < DIRECT_FRAME_PRIORITY)
        vTaskPrioritySet(NULL, DIRECT_FRAME_PRIORITY);
    lv_draw_ctx_t *context = display.draw_ctx;
    void *saved_buf = context->buf;
    lv_area_t *saved_area = context->buf_area;
    const lv_area_t *saved_clip = context->clip_area;
    lv_disp_t *saved_display = _lv_refr_get_disp_refreshing();
    _lv_refr_set_disp_refreshing(lv_disp_get_default());
#ifdef PETBOX_AUDIO_DIAG
    lv_color_t *capture = atomic_load(&probe_frame);
#endif
    lv_color_t *pixels = draw_buffer.buf1;
    bool ok = true;
    bool continuous = ContinueFrame();
    Performance_Start(&display);
    for (unsigned y = 0; y < WIDTH && ok; y += DMA_ROWS) {
        unsigned rows = LV_MIN(DMA_ROWS, WIDTH - y);
        lv_area_t stripe = {0, y, WIDTH - 1, y + rows - 1};
        fill(y, rows, pixels);
        if (overlay) {
            context->buf = pixels;
            context->buf_area = &stripe;
            context->clip_area = &stripe;
            overlay(context, &stripe);
            lv_draw_wait_for_finish(context);
        }
#ifdef PETBOX_AUDIO_DIAG
        if (capture)
            memcpy(capture + y * WIDTH, pixels, rows * WIDTH * sizeof(*pixels));
#endif
        while (atomic_load(&dma_state) != DMA_IDLE)
            WaitFlush(&display);
        memcpy(dma_pixels, pixels, rows * WIDTH * sizeof(*pixels));
        ok = QueueStripe(&stripe, rows * WIDTH, DMA_PART, y + rows == WIDTH, y == 0, continuous ? WIDTH - 1 : -1);
    }
    context->buf = saved_buf;
    context->buf_area = saved_area;
    context->clip_area = saved_clip;
    _lv_refr_set_disp_refreshing(saved_display);
#ifdef PETBOX_AUDIO_DIAG
    if (capture) {
        while (atomic_load(&dma_state) != DMA_IDLE)
            WaitFlush(&display);
        atomic_store(&probe_frame_ok, ok);
        atomic_store(&probe_frame, NULL);
    }
#endif
    if (priority < DIRECT_FRAME_PRIORITY)
        vTaskPrioritySet(NULL, priority);
    if (!ok)
        Display_DirectEnd();
    return ok;
}

void Display_DirectEnd(void)
{
    if (!direct_active)
        return;
    while (atomic_load(&dma_state) != DMA_IDLE)
        WaitFlush(&display);
    direct_active = false;
    if (panel_showing) {
        lv_disp_enable_invalidation(NULL, true);
        lv_obj_invalidate(lv_scr_act());
        lv_obj_invalidate(lv_layer_top());
    }
}

/* На время сдвига задача графики владеет полосой, а LVGL ждёт загрузки конечной страницы. */
static void StartSlide(lv_color_t *pixels, unsigned duration_ms)
{
    while (atomic_load(&dma_state) != DMA_IDLE)
        WaitFlush(&display);
    _lv_inv_area(NULL, NULL);
    lv_disp_enable_invalidation(NULL, false);
    lv_indev_enable(slide_pointer, false);
    slide_pixels = pixels;
    slide_started_us = esp_timer_get_time();
    slide_next_us = slide_started_us;
    slide_duration_us = (int64_t)duration_ms * 1000;
    slide_width = 0;
}

bool Display_SlideBegin(lv_obj_t *incoming, unsigned duration_ms)
{
    if (!incoming || !duration_ms || !panel_showing || slide_pixels || !lv_disp_is_invalidation_enabled(NULL))
        return false;
    unsigned bytes = WIDTH * WIDTH * sizeof(lv_color_t);
    lv_color_t *pixels = heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    lv_img_dsc_t image;
    if (!pixels || lv_snapshot_take_to_buf(incoming, LV_IMG_CF_TRUE_COLOR, &image, pixels, bytes) != LV_RES_OK ||
        image.header.w != WIDTH || image.header.h != WIDTH) {
        heap_caps_free(pixels);
        return false;
    }
    cache_screen = incoming;
    StartSlide(pixels, duration_ms);
    return true;
}

/* Непрозрачный экран заполняет растр целиком без предварительной очистки. */
static lv_color_t *CapturePush(lv_obj_t *screen)
{
    if (display.set_px_cb || display.screen_transp || _lv_obj_get_layer_type(screen) != LV_LAYER_TYPE_NONE ||
        lv_obj_has_flag(screen, LV_OBJ_FLAG_HIDDEN))
        return NULL;
    // После штатного сдвига скрытый экран может остаться за границей дисплея.
    lv_obj_set_pos(screen, 0, 0);
    lv_obj_update_layout(screen);
    lv_area_t bounds;
    lv_obj_get_coords(screen, &bounds);
    if (bounds.x1 || bounds.y1 || bounds.x2 != WIDTH - 1 || bounds.y2 != WIDTH - 1)
        return NULL;
    lv_cover_check_info_t cover = {.res = LV_COVER_RES_COVER, .area = &bounds};
    lv_event_send(screen, LV_EVENT_COVER_CHECK, &cover);
    if (cover.res != LV_COVER_RES_COVER)
        return NULL;

    lv_color_t *pixels = heap_caps_malloc(WIDTH * WIDTH * sizeof(*pixels), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!pixels)
        return NULL;
    lv_draw_ctx_t *context = display.draw_ctx;
    void *saved_buf = context->buf;
    lv_area_t *saved_area = context->buf_area;
    const lv_area_t *saved_clip = context->clip_area;
    lv_disp_t *saved_display = _lv_refr_get_disp_refreshing();
    _lv_refr_set_disp_refreshing(lv_disp_get_default());
    context->buf = pixels;
    context->buf_area = &bounds;
    context->clip_area = &bounds;
    lv_obj_redraw(context, screen);
    lv_draw_wait_for_finish(context);
    context->buf = saved_buf;
    context->buf_area = saved_area;
    context->clip_area = saved_clip;
    _lv_refr_set_disp_refreshing(saved_display);
    return pixels;
}

void Display_DiscardPush(void)
{
    heap_caps_free(push_prepared);
    push_prepared = NULL;
    push_prepared_screen = NULL;
}

bool Display_PreparePush(lv_obj_t *screen)
{
    Display_DiscardPush();
    if (!screen || !panel_showing || slide_pixels || !lv_disp_is_invalidation_enabled(NULL))
        return false;
    push_prepared = CapturePush(screen);
    if (push_prepared)
        push_prepared_screen = screen;
    return push_prepared != NULL;
}

static lv_color_t *TakePush(lv_obj_t *screen)
{
    if (screen != push_prepared_screen)
        return CapturePush(screen);
    lv_color_t *pixels = push_prepared;
    push_prepared = NULL;
    push_prepared_screen = NULL;
    return pixels;
}

bool Display_PushBegin(lv_obj_t *outgoing, lv_obj_t *incoming, lv_obj_t *dots,
    unsigned duration_ms, bool left)
{
    if (!outgoing || !incoming || !duration_ms || !panel_showing || slide_pixels ||
        !lv_disp_is_invalidation_enabled(NULL))
        return false;
    lv_color_t *pixels = TakePush(incoming);
    if (!pixels)
        return false;
    push_outgoing = TakePush(outgoing);
    if (!push_outgoing) {
        heap_caps_free(pixels);
        return false;
    }
    slide_dots = dots;
    push_left = left;
    StartSlide(pixels, duration_ms);
    return true;
}

/* Край левой вкладки открывает точки после ухода лица и закрывает их при обратном движении. */
void Display_DrawPushDots(lv_draw_ctx_t *context, lv_obj_t *dots, int width)
{
    if (!dots || width <= WIDTH * 3 / 4)
        return;
    lv_area_t bounds, clip;
    lv_obj_get_coords(dots, &bounds);
    if (width <= bounds.x1 || !_lv_area_intersect(&clip, context->clip_area, &bounds))
        return;
    clip.x2 = LV_MIN(clip.x2, width - 1);
    if (clip.x1 > clip.x2)
        return;
    const lv_area_t *saved = context->clip_area;
    context->clip_area = &clip;
    lv_draw_mask_fade_param_t mask;
    int16_t id = -1;
    if (width < WIDTH) {
        unsigned start = WIDTH * 3 / 4;
        lv_opa_t opacity = LV_OPA_COVER * (width - start) / (WIDTH - start);
        lv_draw_mask_fade_init(&mask, &bounds, opacity, bounds.y1, opacity, bounds.y2);
        id = lv_draw_mask_add(&mask, NULL);
    }
    if (width >= WIDTH || id >= 0) {
        lv_obj_redraw(context, dots);
        lv_draw_wait_for_finish(context);
    }
    if (id >= 0)
        lv_draw_mask_remove_id(id);
    context->clip_area = saved;
}

/* Два растра делят полосу. Индикатор карусели сохраняет координаты. */
static bool DrawPushFrame(unsigned width)
{
    unsigned left_count = push_left ? WIDTH - width : width;
    const lv_color_t *left = push_left ? push_outgoing + width : slide_pixels + WIDTH - width;
    const lv_color_t *right = push_left ? slide_pixels : push_outgoing;
    lv_draw_ctx_t *context = display.draw_ctx;
    void *saved_buf = context->buf;
    lv_area_t *saved_area = context->buf_area;
    const lv_area_t *saved_clip = context->clip_area;
    lv_disp_t *saved_display = _lv_refr_get_disp_refreshing();
    _lv_refr_set_disp_refreshing(lv_disp_get_default());
    bool ok = true;
    bool continuous = ContinueFrame();
#ifdef PETBOX_AUDIO_DIAG
    lv_color_t *capture = atomic_load(&probe_frame);
#endif
    for (unsigned y = 0; y < WIDTH && ok; y += DMA_ROWS) {
        unsigned rows = LV_MIN(DMA_ROWS, WIDTH - y);
        while (atomic_load(&dma_state) != DMA_IDLE)
            WaitFlush(&display);
        for (unsigned row = 0; row < rows; ++row) {
            unsigned offset = (y + row) * WIDTH;
            lv_color_t *dest = dma_pixels + row * WIDTH;
            if (left_count)
                memcpy(dest, left + offset, left_count * sizeof(*dest));
            if (left_count < WIDTH)
                memcpy(dest + left_count, right + offset, (WIDTH - left_count) * sizeof(*dest));
        }
        lv_area_t stripe = {0, y, WIDTH - 1, y + rows - 1};
        if (slide_dots) {
            context->buf = dma_pixels;
            context->buf_area = &stripe;
            context->clip_area = &stripe;
            Display_DrawPushDots(context, slide_dots, left_count);
        }
#ifdef PETBOX_AUDIO_DIAG
        if (capture)
            memcpy(capture + y * WIDTH, dma_pixels, rows * WIDTH * sizeof(*capture));
#endif
        ok = QueueStripe(&stripe, rows * WIDTH, DMA_PART, y + rows == WIDTH, !continuous || y == 0, continuous ? WIDTH - 1 : -1);
    }
    context->buf = saved_buf;
    context->buf_area = saved_area;
    context->clip_area = saved_clip;
    _lv_refr_set_disp_refreshing(saved_display);
#ifdef PETBOX_AUDIO_DIAG
    if (capture) {
        while (atomic_load(&dma_state) != DMA_IDLE)
            WaitFlush(&display);
        atomic_store(&probe_frame_ok, ok);
        atomic_store(&probe_frame, NULL);
    }
#endif
    return ok;
}

bool Display_ReverseSlideBegin(lv_obj_t *incoming, lv_obj_t *dots, unsigned duration_ms)
{
    if (!incoming || !duration_ms || incoming == lv_scr_act() || slide_pixels || !panel_showing ||
        !lv_disp_is_invalidation_enabled(NULL))
        return false;
    // После вложенного перехода родительская страница могла остаться вне экрана.
    lv_obj_set_pos(incoming, 0, 0);
    lv_obj_update_layout(incoming);
    lv_area_t bounds;
    lv_obj_get_coords(incoming, &bounds);
    if (bounds.x1 || bounds.y1 || bounds.x2 != WIDTH - 1 || bounds.y2 != WIDTH - 1)
        return false;
    lv_refr_now(NULL);
    if (!reverse_cache || cache_screen != lv_scr_act()) {
        // Уход во вложенный экран расходует прежний растр. Снимок нужен только при возврате.
        Display_ForgetSlide();
        reverse_cache = CapturePush(lv_scr_act());
        if (!reverse_cache)
            return false;
    }
    StartSlide(reverse_cache, duration_ms);
    reverse_cache = NULL;
    cache_screen = NULL;
    reverse_target = incoming;
    slide_dots = dots;
    if (dots) {
        // Верхний слой появляется только после выдачи соответствующей части страницы.
        lv_obj_set_style_opa(dots, LV_OPA_TRANSP, 0);
        lv_obj_clear_flag(dots, LV_OBJ_FLAG_HIDDEN);
        lv_obj_update_layout(dots);
    }
    return true;
}

/* Неизменившаяся левая часть уже в панели. LVGL рисует только новую вертикальную полосу. */
static bool DrawReverseFrame(unsigned from, unsigned to)
{
    lv_area_t dots;
    bool show_dots = false;
    if (slide_dots) {
        lv_obj_get_coords(slide_dots, &dots);
        show_dots = dots.x1 >= 0 && dots.x1 < WIDTH && to > (unsigned)dots.x1;
        if (show_dots) {
            // Ранее раскрытая часть индикатора тоже обновляется при изменении яркости.
            from = LV_MIN(from, (unsigned)dots.x1 & ~1u);
            lv_obj_set_style_opa(slide_dots, LV_OPA_COVER * (to - dots.x1) / (WIDTH - dots.x1), 0);
        }
    }
    unsigned reveal = to - from;
    unsigned width = WIDTH - from;
    lv_color_t *patch = draw_buffer.buf1;
    lv_draw_ctx_t *ctx = display.draw_ctx;
    void *saved_buf = ctx->buf;
    lv_area_t *saved_area = ctx->buf_area;
    const lv_area_t *saved_clip = ctx->clip_area;
    lv_disp_t *saved_display = _lv_refr_get_disp_refreshing();
    _lv_refr_set_disp_refreshing(lv_disp_get_default());
    bool ok = true;
    bool continuous = ContinueFrame();
    for (unsigned y = 0; y < WIDTH && ok;) {
        unsigned rows = LV_MIN(WIDTH - y, WIDTH * DRAW_ROWS / reveal);
        lv_area_t area = {from, y, to - 1, y + rows - 1};
        ctx->buf = patch;
        ctx->buf_area = &area;
        ctx->clip_area = &area;
        lv_obj_redraw(ctx, reverse_target);
        lv_area_t dot_clip;
        if (show_dots && _lv_area_intersect(&dot_clip, &area, &dots)) {
            ctx->clip_area = &dot_clip;
            lv_obj_redraw(ctx, slide_dots);
        }
        lv_draw_wait_for_finish(ctx);
        for (unsigned start = 0; start < rows;) {
            unsigned count = LV_MIN(rows - start, WIDTH * DMA_ROWS / width);
            while (atomic_load(&dma_state) != DMA_IDLE)
                WaitFlush(&display);
            for (unsigned row = 0; row < count; ++row) {
                lv_color_t *dest = dma_pixels + row * width;
                memcpy(dest, patch + (start + row) * reveal, reveal * sizeof(*dest));
                memcpy(dest + reveal, slide_pixels + (y + start + row) * WIDTH, (WIDTH - to) * sizeof(*dest));
            }
            lv_area_t stripe = {from, y + start, WIDTH - 1, y + start + count - 1};
            if (!QueueStripe(&stripe, count * width, DMA_PART, stripe.y2 == WIDTH - 1,
                !continuous || stripe.y1 == 0, continuous ? WIDTH - 1 : -1)) {
                ok = false;
                break;
            }
            start += count;
        }
        y += rows;
    }
    ctx->buf = saved_buf;
    ctx->buf_area = saved_area;
    ctx->clip_area = saved_clip;
    _lv_refr_set_disp_refreshing(saved_display);
    return ok;
}

bool Display_SlideStep(bool cancel)
{
    if (!slide_pixels)
        return false;
    int64_t now = esp_timer_get_time();
    if (cancel || !panel_showing) {
        Display_ForgetSlide();
        slide_width = WIDTH;
    }
    if (slide_width < WIDTH) {
        if (now < slide_next_us || atomic_load(&dma_state) != DMA_IDLE)
            return true;
        int64_t elapsed = LV_MIN(now - slide_started_us, slide_duration_us);
        unsigned width = (unsigned)(WIDTH * elapsed / slide_duration_us) & ~1u;
        if (reverse_target && slide_dots) {
            // Замедление оставляет время для плавного появления индикатора справа.
            lv_anim_t position = {
                .start_value = 0, .end_value = WIDTH,
                .time = slide_duration_us / 1000, .act_time = elapsed / 1000,
            };
            width = (unsigned)lv_anim_path_ease_out(&position) & ~1u;
            if (elapsed < slide_duration_us && width >= WIDTH)
                width = WIDTH - 2;
        }
        if (push_outgoing) {
            lv_anim_t position = {
                .start_value = 0, .end_value = push_left ? -WIDTH : WIDTH,
                .time = slide_duration_us / 1000, .act_time = elapsed / 1000,
            };
            int32_t offset = lv_anim_path_linear(&position);
            width = push_left ? -offset : offset;
        }
        if (width == slide_width)
            return true;
        slide_next_us = now + (reverse_target ? REVERSE_FRAME_US : SLIDE_FRAME_US);
        if (push_outgoing) {
            Performance_Start(&display);
            if (!DrawPushFrame(width))
                goto finish;
            slide_width = width;
            return true;
        }
        if (reverse_target) {
            Performance_Start(&display);
            if (!DrawReverseFrame(slide_width, width))
                goto finish;
            slide_width = width;
            return true;
        }
        slide_width = width;
        unsigned capacity = WIDTH * DMA_ROWS / width;
        Performance_Start(&display);
        // Буфер содержит целые строки видимой части. Левая подложка уже в памяти дисплея.
        bool continuous = ContinueFrame();
        for (unsigned y = 0; y < WIDTH; y += capacity) {
            unsigned rows = LV_MIN(capacity, WIDTH - y);
            while (atomic_load(&dma_state) != DMA_IDLE)
                WaitFlush(&display);
            for (unsigned row = 0; row < rows; ++row)
                memcpy(dma_pixels + row * width, slide_pixels + (y + row) * WIDTH, width * sizeof(*dma_pixels));
            lv_area_t stripe = {WIDTH - width, y, WIDTH - 1, y + rows - 1};
            if (!QueueStripe(&stripe, width * rows, DMA_PART, y + rows == WIDTH, !continuous || y == 0, continuous ? WIDTH - 1 : -1))
                goto finish;
        }
        return true;
    }
    if (atomic_load(&dma_state) != DMA_IDLE)
        return true;
    if (cache_screen) {
        reverse_cache = slide_pixels;
        slide_pixels = NULL;
    }
finish:
    heap_caps_free(push_outgoing);
    push_outgoing = NULL;
    if (slide_dots)
        lv_obj_remove_local_style_prop(slide_dots, LV_STYLE_OPA, 0);
    slide_dots = NULL;
    reverse_target = NULL;
    if (!reverse_cache)
        cache_screen = NULL;
    heap_caps_free(slide_pixels);
    slide_pixels = NULL;
    lv_disp_enable_invalidation(NULL, true);
    lv_indev_wait_release(slide_pointer);
    lv_indev_enable(slide_pointer, true);
    lv_obj_invalidate(lv_scr_act());
    return false;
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
#ifdef PETBOX_AUDIO_DIAG
    // Полосы штатного кадра занимают свои позиции в снимке.
    if (probe_render) {
        for (int row = area->y1; row <= area->y2; ++row)
            memcpy(probe_render + row * WIDTH + area->x1, pixels + (row - area->y1) * width,
                width * sizeof(*pixels));
        probe_pixels += lv_area_get_size(area);
    }
#endif
    lv_area_t stripe = *area;
    bool continuous = ContinueFrame();
    for (int first = area->y1; first <= area->y2; first = stripe.y2 + 1) {
        stripe.y1 = first;
        stripe.y2 = LV_MIN(first + WIDTH * DMA_ROWS / width - 1, area->y2);
        size_t count = lv_area_get_size(&stripe);
        bool last = stripe.y2 == area->y2;
        while (atomic_load(&dma_state) != DMA_IDLE)
            WaitFlush(driver);
        memcpy(dma_pixels, pixels, count * sizeof(*pixels));
        if (!QueueStripe(&stripe, count, last ? DMA_LAST : DMA_PART, last && lv_disp_flush_is_last(driver),
            !continuous || first == area->y1, continuous ? area->y2 : -1)) {
            Display_ForgetSlide();
            lv_disp_flush_ready(driver);
            return;
        }
        if (reverse_cache && lv_scr_act() == cache_screen)
            for (int row = stripe.y1; row <= stripe.y2; ++row)
                memcpy(reverse_cache + row * WIDTH + stripe.x1, dma_pixels + (row - stripe.y1) * width,
                    width * sizeof(*pixels));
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

#if defined(PETBOX_AUDIO_DIAG) && defined(PETBOX_SILENT_DIAG)
/* Стенд сравнивает содержимое GRAM после обычной записи и WRMEMC до включения подсветки. */
static bool ProbeGramPattern(esp_lcd_panel_io_handle_t io, uint16_t top, uint16_t bottom,
                             bool continuous, uint8_t *readback, size_t bytes)
{
    uint8_t columns[] = {0, 100, 0, 103};
    uint8_t rows[] = {0, 100, 0, continuous ? 103 : 101};
    uint16_t *pixels = (uint16_t *)dma_pixels;
    for (unsigned index = 0; index < 8; ++index) {
        pixels[index] = top;
        pixels[index + 8] = bottom;
    }
    if (esp_lcd_panel_io_tx_param(io, 0x02002a00, columns, sizeof(columns)) != ESP_OK ||
        esp_lcd_panel_io_tx_param(io, 0x02002b00, rows, sizeof(rows)) != ESP_OK ||
        esp_lcd_panel_io_tx_color(io, 0x32002c00, pixels, 16) != ESP_OK)
        return false;
    if (!continuous) {
        rows[1] = 102;
        rows[3] = 103;
        if (esp_lcd_panel_io_tx_param(io, 0x02002b00, rows, sizeof(rows)) != ESP_OK)
            return false;
    }
    if (esp_lcd_panel_io_tx_color(io, continuous ? 0x32003c00 : 0x32002c00, pixels + 8, 16) != ESP_OK)
        return false;
    rows[1] = 100;
    rows[3] = 103;
    return esp_lcd_panel_io_tx_param(io, 0x02002b00, rows, sizeof(rows)) == ESP_OK &&
        esp_lcd_panel_io_rx_param(io, 0x0b002e00, readback, bytes) == ESP_OK;
}

static void ProbeGramContinue(esp_lcd_panel_io_handle_t io)
{
    uint8_t ordinary_a[52] = {0}, ordinary_b[52] = {0}, continued_a[52] = {0}, continued_b[52] = {0};
    bool read = ProbeGramPattern(io, 0x00f8, 0xe007, false, ordinary_a, sizeof(ordinary_a)) &&
        ProbeGramPattern(io, 0x1f00, 0xffff, false, ordinary_b, sizeof(ordinary_b)) &&
        ProbeGramPattern(io, 0x00f8, 0xe007, true, continued_a, sizeof(continued_a)) &&
        ProbeGramPattern(io, 0x1f00, 0xffff, true, continued_b, sizeof(continued_b));
    // Первый байт RAMRD неопределён, следующие 32 байта соответствуют 16 пикселям RGB565.
    const uint8_t expected_a[] = {0xf8, 0x00, 0x07, 0xe0};
    const uint8_t expected_b[] = {0x00, 0x1f, 0xff, 0xff};
    bool expected = true;
    for (unsigned index = 0; index < 32; ++index) {
        unsigned color = (index / 16) * 2 + index % 2;
        expected &= ordinary_a[index + 1] == expected_a[color] && ordinary_b[index + 1] == expected_b[color];
    }
    bool same = !memcmp(ordinary_a + 1, continued_a + 1, 32) &&
        !memcmp(ordinary_b + 1, continued_b + 1, 32);
    printf("PETGRAM read=%u expected=%u same=%u\n", read, expected, same);
    atomic_store(&probe_continue_frame, read && expected && same);
}
#endif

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

    esp_lcd_panel_dev_config_t config = { .reset_gpio_num = -1, .rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB,
        .bits_per_pixel = 16, .vendor_config = &vendor };
#if defined(PETBOX_AUDIO_DIAG) && defined(PETBOX_SILENT_DIAG)
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_io_spi(SPI2_HOST, &link, &io), "lcd", "GRAM");
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_st77916(io, &config, &panel), "lcd", "GRAM");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_reset(panel), "lcd", "GRAM");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_init(panel), "lcd", "GRAM");
    ProbeGramContinue(io);
    ESP_RETURN_ON_ERROR(esp_lcd_panel_del(panel), "lcd", "GRAM");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_io_del(io), "lcd", "GRAM");
#endif
    link.pclk_hz = 80000000;
    link.on_color_trans_done = TransferDone;
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_io_spi(SPI2_HOST, &link, &io), "lcd", "QSPI");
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
    slide_pointer = lv_indev_drv_register(&pointer);
    if (slide_pointer)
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
    if (!percent && !previous)
        Display_DirectEnd();
    if (!percent && !previous && panel_showing && esp_lcd_panel_disp_on_off(panel, false) == ESP_OK) {
        panel_showing = false;
        lv_disp_enable_invalidation(NULL, false);
    }
}
