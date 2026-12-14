#include "carousel_cache.h"
#include "esp_heap_caps.h"
#include <string.h>

enum {
    CACHE_WIDTH = 360,  // Ширина растра, пикселей
    CACHE_HEIGHT = 360, // Высота растра, пикселей
    CACHE_TILE_ROWS = 4, // Плитка одного шага подготовки, строк
    CACHE_PIXEL_BYTES = 3, // RGB565 и альфа, байт на пиксель
    CACHE_CAPS = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT
};

typedef enum { CACHE_EMPTY, CACHE_CAPTURE, CACHE_PACK, CACHE_READY } CacheState_t;
typedef enum { PIXEL_CLEAR, PIXEL_BLEND, PIXEL_SOLID } PixelKind_t;

typedef struct {
    uint16_t first;  // Начало интервала, пикселей
    uint16_t end;    // Исключённая правая граница, пикселей
    uint32_t offset; // Начало интервала в массиве непрозрачных пикселей
    bool solid;      // Полностью непрозрачный интервал
} CacheSpan_t;

typedef struct {
    lv_obj_t *root;          // Корень снимка
    uint8_t *pixels;         // RGB565A8 по строке и столбцу
    lv_color_t *opaque;      // Непрозрачные пиксели по индексу упаковки
    CacheSpan_t *spans;      // Интервалы в порядке обхода строк
    uint32_t rows[CACHE_HEIGHT + 1]; // Индекс первого интервала по номеру строки
    unsigned span_count;    // Число интервалов
    unsigned opaque_count;  // Число непрозрачных пикселей
} CacheImage_t;

static CacheImage_t images[2]; // Нулевой и первый корни в порядке передачи
static lv_obj_t *live[2]; // Элементы второго корня в порядке передачи
static CacheState_t state;
static unsigned image_index, row_index; // Текущий корень и строка плитки
static unsigned span_index, opaque_index; // Следующие позиции упаковки в текущем корне

void CarouselCache_Clear(void)
{
    for (unsigned index = 0; index < 2; ++index) {
        heap_caps_free(images[index].pixels);
        heap_caps_free(images[index].opaque);
        heap_caps_free(images[index].spans);
        images[index] = (CacheImage_t){0};
    }
    state = CACHE_EMPTY;
    image_index = row_index = span_index = opaque_index = 0;
    live[0] = live[1] = NULL;
}

bool CarouselCache_Ready(void)
{
    return state == CACHE_READY;
}

/* Снимок принимает корень обычного RGB565-экрана без дополнительного слоя LVGL. */
static bool RootFits(lv_obj_t *root)
{
    if (!root || LV_COLOR_DEPTH != 16 || lv_obj_has_flag(root, LV_OBJ_FLAG_HIDDEN))
        return false;
    lv_obj_update_layout(root);
    lv_area_t bounds;
    lv_obj_get_coords(root, &bounds);
    return _lv_obj_get_layer_type(root) == LV_LAYER_TYPE_NONE && !bounds.x1 && !bounds.y1 &&
        bounds.x2 == CACHE_WIDTH - 1 && bounds.y2 == CACHE_HEIGHT - 1 && !_lv_obj_get_ext_draw_size(root);
}

bool CarouselCache_Begin(lv_obj_t *first, lv_obj_t *second, lv_obj_t *second_live_a, lv_obj_t *second_live_b)
{
    CarouselCache_Clear();
    if (!RootFits(first) || !RootFits(second))
        return false;

    images[0].root = first;
    images[1].root = second;
    live[0] = second_live_a;
    live[1] = second_live_b;
    for (unsigned index = 0; index < 2; ++index) {
        images[index].pixels = heap_caps_malloc(CACHE_WIDTH * CACHE_HEIGHT * CACHE_PIXEL_BYTES, CACHE_CAPS);
        if (!images[index].pixels) {
            CarouselCache_Clear();
            return false;
        }
    }
    state = CACHE_CAPTURE;
    return true;
}

/* Снимок возвращает локальное свойство вместе с фактом его наличия. */
static void RestoreOpacity(lv_obj_t *root, lv_style_prop_t prop, bool existed, lv_style_value_t original)
{
    if (existed)
        lv_obj_set_local_style_prop(root, prop, original, LV_PART_MAIN);
    else
        lv_obj_remove_local_style_prop(root, prop, LV_PART_MAIN);
}

/* Контекст снимка ограничен плиткой, фон и живые элементы остаются отдельными. */
static bool CaptureTile(CacheImage_t *image, unsigned y, unsigned count)
{
    lv_disp_t *display = lv_disp_get_default();
    if (!display || !display->driver->draw_ctx_init || !display->driver->draw_ctx_deinit ||
        !lv_disp_is_invalidation_enabled(display))
        return false;
    lv_draw_ctx_t *context = lv_mem_alloc(display->driver->draw_ctx_size);
    if (!context)
        return false;

    lv_disp_drv_t driver;
    lv_disp_drv_init(&driver);
    driver.hor_res = CACHE_WIDTH;
    driver.ver_res = CACHE_HEIGHT;
    lv_disp_drv_use_generic_set_px_cb(&driver, LV_IMG_CF_TRUE_COLOR_ALPHA);
    lv_disp_t snapshot = { .driver = &driver };
    display->driver->draw_ctx_init(&driver, context);
    driver.draw_ctx = context;
    lv_area_t tile = {0, y, CACHE_WIDTH - 1, y + count - 1};
    uint8_t *pixels = image->pixels + y * CACHE_WIDTH * CACHE_PIXEL_BYTES;
    memset(pixels, 0, count * CACHE_WIDTH * CACHE_PIXEL_BYTES);
    context->buf = pixels;
    context->buf_area = &tile;
    context->clip_area = &tile;

    lv_obj_t *root = image->root;
    lv_style_value_t bg = {0}, img = {0}; // Локальные значения прозрачности перед снимком
    bool had_bg = lv_obj_get_local_style_prop(root, LV_STYLE_BG_OPA, &bg, LV_PART_MAIN) == LV_STYLE_RES_FOUND;
    bool had_img = lv_obj_get_local_style_prop(root, LV_STYLE_BG_IMG_OPA, &img, LV_PART_MAIN) == LV_STYLE_RES_FOUND;
    bool hidden[2] = {false}; // Элементы, которые скрыла текущая плитка
    lv_disp_enable_invalidation(display, false);
    if (image_index == 1) {
        for (unsigned index = 0; index < 2; ++index) {
            if (live[index] && !lv_obj_has_flag(live[index], LV_OBJ_FLAG_HIDDEN)) {
                lv_obj_add_flag(live[index], LV_OBJ_FLAG_HIDDEN);
                hidden[index] = true;
            }
        }
    }
    lv_obj_set_style_bg_opa(root, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_bg_img_opa(root, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_disp_t *saved = _lv_refr_get_disp_refreshing();
    _lv_refr_set_disp_refreshing(&snapshot);
    lv_obj_redraw(context, root);
    lv_draw_wait_for_finish(context);
    _lv_refr_set_disp_refreshing(saved);
    RestoreOpacity(root, LV_STYLE_BG_OPA, had_bg, bg);
    RestoreOpacity(root, LV_STYLE_BG_IMG_OPA, had_img, img);
    for (unsigned index = 0; index < 2; ++index) {
        if (hidden[index])
            lv_obj_clear_flag(live[index], LV_OBJ_FLAG_HIDDEN);
    }
    lv_disp_enable_invalidation(display, true);
    display->driver->draw_ctx_deinit(&driver, context);
    lv_mem_free(context);
    return true;
}

static PixelKind_t PixelKind(const uint8_t *pixel)
{
    lv_opa_t opacity = pixel[2];
    if (opacity >= LV_OPA_MAX)
        return PIXEL_SOLID;
    return opacity > LV_OPA_MIN ? PIXEL_BLEND : PIXEL_CLEAR;
}

static lv_color_t ReadColor(const uint8_t *pixel)
{
    return (lv_color_t){ .full = pixel[0] | (pixel[1] << 8) };
}

/* Первый проход считает интервалы, второй записывает их и непрозрачные пиксели. */
static void ScanTile(CacheImage_t *image, unsigned y, unsigned count)
{
    bool packing = state == CACHE_PACK;
    for (unsigned row = y; row < y + count; ++row) {
        if (packing)
            image->rows[row] = span_index;
        const uint8_t *pixels = image->pixels + row * CACHE_WIDTH * CACHE_PIXEL_BYTES;
        for (unsigned x = 0; x < CACHE_WIDTH;) {
            PixelKind_t kind = PixelKind(pixels + x * CACHE_PIXEL_BYTES);
            unsigned first = x++;
            while (x < CACHE_WIDTH && PixelKind(pixels + x * CACHE_PIXEL_BYTES) == kind)
                ++x;
            if (kind == PIXEL_CLEAR)
                continue;
            bool solid = kind == PIXEL_SOLID;
            if (packing) {
                image->spans[span_index++] = (CacheSpan_t){first, x, opaque_index, solid};
                if (solid) {
                    for (unsigned column = first; column < x; ++column)
                        image->opaque[opaque_index++] = ReadColor(pixels + column * CACHE_PIXEL_BYTES);
                }
            } else {
                ++image->span_count;
                if (solid)
                    image->opaque_count += x - first;
            }
        }
    }
    if (packing && y + count == CACHE_HEIGHT)
        image->rows[CACHE_HEIGHT] = span_index;
}

/* Полупрозрачные интервалы читают исходный растр, непрозрачные хранят RGB565 вплотную. */
static bool AllocateSpans(void)
{
    for (unsigned index = 0; index < 2; ++index) {
        CacheImage_t *image = &images[index];
        if (image->span_count)
            image->spans = heap_caps_malloc(image->span_count * sizeof(*image->spans), CACHE_CAPS);
        if (image->opaque_count)
            image->opaque = heap_caps_malloc(image->opaque_count * sizeof(*image->opaque), CACHE_CAPS);
        if ((image->span_count && !image->spans) || (image->opaque_count && !image->opaque))
            return false;
    }
    return true;
}

bool CarouselCache_Step(void)
{
    if (state == CACHE_READY)
        return true;
    if (state == CACHE_EMPTY)
        return false;
    if (image_index == 2) {
        if (!AllocateSpans()) {
            CarouselCache_Clear();
            return false;
        }
        state = CACHE_PACK;
        image_index = 0;
        return true;
    }

    CacheImage_t *image = &images[image_index];
    unsigned count = LV_MIN(CACHE_TILE_ROWS, CACHE_HEIGHT - row_index);
    if (state == CACHE_CAPTURE && !CaptureTile(image, row_index, count)) {
        CarouselCache_Clear();
        return false;
    }
    ScanTile(image, row_index, count);
    row_index += count;
    if (row_index == CACHE_HEIGHT) {
        row_index = span_index = opaque_index = 0;
        ++image_index;
        if (state == CACHE_PACK && image_index == 2)
            state = CACHE_READY;
    }
    return true;
}

void CarouselCache_BlendRow(unsigned slot, unsigned y, lv_color_t *dest)
{
    if (state != CACHE_READY || slot >= 2 || y >= CACHE_HEIGHT)
        return;
    const CacheImage_t *image = &images[slot];
    for (unsigned index = image->rows[y]; index < image->rows[y + 1]; ++index) {
        CacheSpan_t span = image->spans[index];
        if (span.solid) {
            memcpy(dest + span.first, image->opaque + span.offset, (span.end - span.first) * sizeof(*dest));
        } else {
            const uint8_t *pixel = image->pixels + (y * CACHE_WIDTH + span.first) * CACHE_PIXEL_BYTES;
            for (unsigned x = span.first; x < span.end; ++x, pixel += CACHE_PIXEL_BYTES)
                dest[x] = lv_color_mix(ReadColor(pixel), dest[x], pixel[2]);
        }
    }
}
