#include "carousel_cache.h"
#include "esp_heap_caps.h"
#include "src/draw/sw/lv_draw_sw.h"
#include <string.h>

enum {
    CACHE_WIDTH = 360,  // Ширина растра, пикселей
    CACHE_HEIGHT = 360, // Высота растра, пикселей
    CACHE_TILE_ROWS = 8, // Плитка одного шага подготовки, строк
    CACHE_PACK_ROWS = 32, // Упаковка без повторного вызова LVGL, строк за шаг
    CACHE_PIXEL_BYTES = 3, // RGB565 и альфа, байт на пиксель
    CACHE_IMAGE_COUNT = CAROUSEL_CACHE_PAGE_COUNT, // Число страниц в общем кэше
    CACHE_CAPS = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT
};

typedef enum { CACHE_EMPTY, CACHE_CAPTURE, CACHE_PACK, CACHE_READY } CacheState_t;
typedef enum { PIXEL_CLEAR, PIXEL_BLEND, PIXEL_SOLID } PixelKind_t;

typedef struct {
    uint16_t first;  // Начало интервала, пикселей
    uint16_t end;    // Исключённая правая граница, пикселей
    uint32_t offset; // Смещение в упакованных пикселях интервала
    bool solid;      // Полностью непрозрачный интервал
} CacheSpan_t;

typedef struct {
    lv_obj_t *root;          // Корень снимка
    lv_obj_t *live[CAROUSEL_CACHE_LIVE_COUNT]; // Живые элементы страницы
    uint8_t *pixels;         // RGB565A8 по строке и столбцу
    uint8_t *blended;        // Упакованные полупрозрачные пиксели RGB565A8
    lv_color_t *opaque;      // Непрозрачные пиксели по индексу упаковки
    CacheSpan_t *spans;      // Интервалы в порядке обхода строк
    uint32_t rows[CACHE_HEIGHT + 1]; // Индекс первого интервала по номеру строки
    unsigned span_count;    // Число интервалов
    unsigned blend_count;   // Число полупрозрачных пикселей
    unsigned opaque_count;  // Число непрозрачных пикселей
    bool ready;             // Упакованный растр доступен для вывода
} CacheImage_t;

static CacheImage_t images[CACHE_IMAGE_COUNT]; // Страницы в порядке карусели
static CacheState_t state;
static unsigned image_index, row_index; // Текущий корень и строка плитки
static unsigned span_index, blend_index, opaque_index; // Следующие позиции упаковки в текущем корне
static bool refreshing; // Обновляется одна страница готового набора
static bool initialized; // Полный набор снимков хотя бы раз собран

typedef struct {
    lv_opa_t *mask;          // Покрытие пикселей по строкам
    lv_obj_t *object;        // Исходная текстовая метка
    lv_coord_t width, height; // Размер маски, пикселей
    lv_coord_t field_width;  // Ширина исходного текстового поля, пикселей
    const lv_font_t *font;   // Шрифт исходной строки
    lv_label_long_mode_t mode; // Режим обрезания или прокрутки
    char text[144];          // Байты текста отрисованной строки UTF-8
} LabelMask_t;
static LabelMask_t labels[CAROUSEL_CACHE_LABEL_COUNT]; // Маски в порядке, заданном экраном

/* Перекрывающиеся полупрозрачные края требуют последовательного смешивания с фоном RGB565. */
typedef struct {
    lv_draw_sw_ctx_t sw; // Штатный программный контекст
    bool exact;          // Каждый пиксель допускает однократное смешивание
} LabelMaskDraw_t;

static void CollectLabelMask(lv_draw_ctx_t *context, const lv_draw_sw_blend_dsc_t *blend)
{
    LabelMaskDraw_t *draw = (LabelMaskDraw_t *)context;
    lv_area_t area;
    if (!draw->exact || blend->mask_res == LV_DRAW_MASK_RES_TRANSP ||
        !_lv_area_intersect(&area, blend->blend_area, context->clip_area))
        return;
    if (blend->src_buf || !blend->mask_buf || blend->opa != LV_OPA_COVER) {
        draw->exact = false;
        return;
    }
    for (int y = area.y1; y <= area.y2; ++y) {
        lv_opa_t *dest = (lv_opa_t *)context->buf + y * lv_area_get_width(context->buf_area) + area.x1;
        const lv_opa_t *src = blend->mask_buf +
            (y - blend->mask_area->y1) * lv_area_get_width(blend->mask_area) + area.x1 - blend->mask_area->x1;
        for (int x = area.x1; x <= area.x2; ++x, ++src, ++dest) {
            if (*dest && *src && *dest != LV_OPA_COVER && *src != LV_OPA_COVER) {
                draw->exact = false;
                return;
            }
            if (*src > *dest)
                *dest = *src;
        }
    }
}

static bool LabelMatches(const LabelMask_t *item, lv_obj_t *obj)
{
    return item->object == obj && item->field_width == lv_obj_get_content_width(obj) &&
        item->height == lv_obj_get_content_height(obj) && item->mode == lv_label_get_long_mode(obj) &&
        item->font == lv_obj_get_style_text_font(obj, LV_PART_MAIN) && !strcmp(item->text, lv_label_get_text(obj));
}

bool CarouselCache_PrepareLabel(unsigned slot, lv_obj_t *obj)
{
    if (slot >= CAROUSEL_CACHE_LABEL_COUNT || !obj || lv_obj_has_flag(obj, LV_OBJ_FLAG_HIDDEN))
        return false;
    LabelMask_t *item = &labels[slot];
    if (LabelMatches(item, obj))
        return false;
    heap_caps_free(item->mask);
    *item = (LabelMask_t){.object = obj, .field_width = lv_obj_get_content_width(obj),
        .height = lv_obj_get_content_height(obj), .font = lv_obj_get_style_text_font(obj, LV_PART_MAIN),
        .mode = lv_label_get_long_mode(obj)};
    const char *text = lv_label_get_text(obj);
    if (strlcpy(item->text, text, sizeof(item->text)) >= sizeof(item->text) ||
        !*text || strchr(text, '\n') || item->field_width <= 0 || item->height <= 0)
        return true;
    lv_draw_label_dsc_t desc;
    lv_draw_label_dsc_init(&desc);
    lv_obj_init_draw_label_dsc(obj, LV_PART_MAIN, &desc);
    desc.flag = ((const lv_label_t *)obj)->expand ? LV_TEXT_FLAG_EXPAND : LV_TEXT_FLAG_NONE;
    lv_bidi_calculate_align(&desc.align, &desc.bidi_dir, text);
    item->width = item->field_width;
    if (item->mode == LV_LABEL_LONG_SCROLL) {
        lv_point_t size;
        lv_txt_get_size(&size, text, desc.font, desc.letter_space, desc.line_space, LV_COORD_MAX, desc.flag);
        if (size.x > item->width) {
            desc.align = LV_TEXT_ALIGN_LEFT;
            item->width = size.x;
        }
    }
    size_t bytes = (size_t)item->width * item->height;
    if (bytes > 64 * 1024)
        return true;
    item->mask = heap_caps_calloc(bytes, 1, CACHE_CAPS);
    if (!item->mask)
        return true;
    // В маске остаётся исходная альфа глифа. Цвет и прозрачность стиля применяются при выдаче.
    desc.opa = LV_OPA_COVER;
    LabelMaskDraw_t draw = {.exact = true};
    lv_disp_t *display = lv_obj_get_disp(obj);
    lv_draw_sw_init_ctx(display->driver, &draw.sw.base_draw);
    lv_area_t area = {0, 0, item->width - 1, item->height - 1};
    draw.sw.blend = CollectLabelMask;
    draw.sw.base_draw.buf = item->mask;
    draw.sw.base_draw.buf_area = &area;
    draw.sw.base_draw.clip_area = &area;
    lv_disp_t *saved = _lv_refr_get_disp_refreshing();
    _lv_refr_set_disp_refreshing(display);
    lv_draw_label(&draw.sw.base_draw, &desc, &area, text, NULL);
    _lv_refr_set_disp_refreshing(saved);
    lv_draw_sw_deinit_ctx(display->driver, &draw.sw.base_draw);
    if (!draw.exact) {
        heap_caps_free(item->mask);
        item->mask = NULL;
    }
    return true;
}

bool CarouselCache_DrawLabel(unsigned slot, lv_obj_t *obj, lv_draw_ctx_t *context)
{
    if (slot >= CAROUSEL_CACHE_LABEL_COUNT || !labels[slot].mask || !LabelMatches(&labels[slot], obj))
        return false;
    const LabelMask_t *item = &labels[slot];
    lv_area_t field, clip;
    lv_obj_get_content_coords(obj, &field);
    if (!_lv_area_intersect(&clip, &field, context->clip_area))
        return true;
    const lv_label_t *label = (const lv_label_t *)obj;
    lv_area_t mask = {field.x1, field.y1, field.x1 + item->width - 1, field.y2};
    lv_area_move(&mask, label->offset.x, label->offset.y);
    lv_draw_label_dsc_t desc;
    lv_draw_label_dsc_init(&desc);
    lv_obj_init_draw_label_dsc(obj, LV_PART_MAIN, &desc);
    // У полупрозрачного шрифта LVGL корректирует таблицу покрытия до смешивания.
    if (desc.opa != LV_OPA_COVER)
        return false;
    lv_draw_sw_blend_dsc_t blend = {.blend_area = &mask, .mask_area = &mask, .mask_buf = item->mask,
        .mask_res = LV_DRAW_MASK_RES_CHANGED, .color = desc.color, .opa = desc.opa, .blend_mode = desc.blend_mode};
    const lv_area_t *saved = context->clip_area;
    context->clip_area = &clip;
    lv_draw_sw_blend(context, &blend);
    context->clip_area = saved;
    return true;
}

static void FreeImage(CacheImage_t *image)
{
    heap_caps_free(image->pixels);
    heap_caps_free(image->blended);
    heap_caps_free(image->opaque);
    heap_caps_free(image->spans);
    *image = (CacheImage_t){0};
}

static void ResetStep(void)
{
    row_index = span_index = blend_index = opaque_index = 0;
}

void CarouselCache_Clear(void)
{
    for (unsigned index = 0; index < CAROUSEL_CACHE_LABEL_COUNT; ++index) {
        heap_caps_free(labels[index].mask);
        labels[index] = (LabelMask_t){0};
    }
    for (unsigned index = 0; index < CACHE_IMAGE_COUNT; ++index) {
        FreeImage(&images[index]);
    }
    state = CACHE_EMPTY;
    image_index = 0;
    ResetStep();
    refreshing = false;
    initialized = false;
}

bool CarouselCache_Ready(void)
{
    if (!initialized || state != CACHE_READY || refreshing)
        return false;
    for (unsigned index = 0; index < CACHE_IMAGE_COUNT; ++index)
        if (!images[index].ready)
            return false;
    return true;
}

bool CarouselCache_Initialized(void)
{
    return initialized;
}

bool CarouselCache_PageReady(unsigned image)
{
    return image < CACHE_IMAGE_COUNT && images[image].ready && !(refreshing && image_index == image);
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

bool CarouselCache_Begin(const CarouselCachePage_t pages[CAROUSEL_CACHE_PAGE_COUNT])
{
    CarouselCache_Clear();
    if (!pages)
        return false;
    for (unsigned index = 0; index < CACHE_IMAGE_COUNT; ++index) {
        if (!RootFits(pages[index].root)) {
            CarouselCache_Clear();
            return false;
        }
        images[index].root = pages[index].root;
        for (unsigned item = 0; item < CAROUSEL_CACHE_LIVE_COUNT; ++item)
            images[index].live[item] = pages[index].live[item];
    }
    // Все страницы используют один рабочий растр последовательно.
    images[0].pixels = heap_caps_malloc(CACHE_WIDTH * CACHE_HEIGHT * CACHE_PIXEL_BYTES, CACHE_CAPS);
    if (!images[0].pixels) {
        CarouselCache_Clear();
        return false;
    }
    initialized = false;
    state = CACHE_CAPTURE;
    return true;
}

bool CarouselCache_RefreshBegin(unsigned index, const CarouselCachePage_t *page)
{
    if (state != CACHE_READY || refreshing || index >= CACHE_IMAGE_COUNT || !page || !RootFits(page->root))
        return false;
    FreeImage(&images[index]);
    images[index].root = page->root;
    for (unsigned item = 0; item < CAROUSEL_CACHE_LIVE_COUNT; ++item)
        images[index].live[item] = page->live[item];
    images[index].pixels = heap_caps_malloc(CACHE_WIDTH * CACHE_HEIGHT * CACHE_PIXEL_BYTES, CACHE_CAPS);
    if (!images[index].pixels) {
        FreeImage(&images[index]);
        state = CACHE_READY;
        return false;
    }
    image_index = index;
    ResetStep();
    refreshing = true;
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
    bool hidden[CAROUSEL_CACHE_LIVE_COUNT] = {false}; // Живые элементы, скрытые на время снимка
    lv_disp_enable_invalidation(display, false);
    for (unsigned index = 0; index < CAROUSEL_CACHE_LIVE_COUNT; ++index) {
        if (image->live[index] && !lv_obj_has_flag(image->live[index], LV_OBJ_FLAG_HIDDEN)) {
            lv_obj_add_flag(image->live[index], LV_OBJ_FLAG_HIDDEN);
            hidden[index] = true;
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
    for (unsigned index = 0; index < CAROUSEL_CACHE_LIVE_COUNT; ++index) {
        if (hidden[index])
            lv_obj_clear_flag(image->live[index], LV_OBJ_FLAG_HIDDEN);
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

/* Первый проход считает интервалы и пиксели, второй упаковывает их по типу. */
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
                unsigned offset = solid ? opaque_index : blend_index;
                image->spans[span_index++] = (CacheSpan_t){first, x, offset, solid};
                if (solid) {
                    for (unsigned column = first; column < x; ++column)
                        image->opaque[opaque_index++] = ReadColor(pixels + column * CACHE_PIXEL_BYTES);
                } else {
                    for (unsigned column = first; column < x; ++column) {
                        memcpy(image->blended + blend_index * CACHE_PIXEL_BYTES,
                            pixels + column * CACHE_PIXEL_BYTES, CACHE_PIXEL_BYTES);
                        ++blend_index;
                    }
                }
            } else {
                ++image->span_count;
                if (solid)
                    image->opaque_count += x - first;
                else
                    image->blend_count += x - first;
            }
        }
    }
    if (packing && y + count == CACHE_HEIGHT)
        image->rows[CACHE_HEIGHT] = span_index;
}

/* Одна страница хранит только заполненные интервалы пикселей. */
static bool AllocateSpans(CacheImage_t *image)
{
    if (image->span_count)
        image->spans = heap_caps_malloc(image->span_count * sizeof(*image->spans), CACHE_CAPS);
    if (image->blend_count)
        image->blended = heap_caps_malloc(image->blend_count * CACHE_PIXEL_BYTES, CACHE_CAPS);
    if (image->opaque_count)
        image->opaque = heap_caps_malloc(image->opaque_count * sizeof(*image->opaque), CACHE_CAPS);
    return (!image->span_count || image->spans) && (!image->blend_count || image->blended) &&
        (!image->opaque_count || image->opaque);
}

bool CarouselCache_Step(void)
{
    if (state == CACHE_READY)
        return true;
    if (state == CACHE_EMPTY)
        return false;
    CacheImage_t *image = &images[image_index];
    unsigned limit = state == CACHE_PACK ? CACHE_PACK_ROWS : CACHE_TILE_ROWS;
    unsigned count = LV_MIN(limit, CACHE_HEIGHT - row_index);
    if (state == CACHE_CAPTURE && !CaptureTile(image, row_index, count)) {
        if (refreshing) {
            FreeImage(image);
            state = CACHE_READY;
            refreshing = false;
        } else
            CarouselCache_Clear();
        return false;
    }
    ScanTile(image, row_index, count);
    row_index += count;
    if (row_index == CACHE_HEIGHT) {
        row_index = span_index = blend_index = opaque_index = 0;
        if (state == CACHE_CAPTURE) {
            if (!AllocateSpans(image)) {
                if (refreshing) {
                    FreeImage(image);
                    state = CACHE_READY;
                    refreshing = false;
                } else
                    CarouselCache_Clear();
                return false;
            }
            state = CACHE_PACK;
        } else {
            // Упакованный снимок готов, рабочий растр переходит следующей странице.
            uint8_t *pixels = image->pixels;
            image->pixels = NULL;
            image->ready = true;
            if (refreshing) {
                heap_caps_free(pixels);
                state = CACHE_READY;
                refreshing = false;
            } else if (++image_index == CACHE_IMAGE_COUNT) {
                heap_caps_free(pixels);
                state = CACHE_READY;
                initialized = true;
            } else {
                images[image_index].pixels = pixels;
                state = CACHE_CAPTURE;
                ResetStep();
            }
        }
    }
    return true;
}

/* Один интервал содержит только непрозрачный цвет либо только цвет с альфой. */
static inline void BlendPixels(const CacheImage_t *image, bool solid, unsigned offset,
                               unsigned count, lv_color_t *dest)
{
    if (solid) {
        memcpy(dest, image->opaque + offset, count * sizeof(*dest));
    } else {
        const uint8_t *pixel = image->blended + offset * CACHE_PIXEL_BYTES;
        for (unsigned x = 0; x < count; ++x, pixel += CACHE_PIXEL_BYTES)
            dest[x] = lv_color_mix(ReadColor(pixel), dest[x], pixel[2]);
    }
}

void CarouselCache_BlendRow(unsigned slot, unsigned y, lv_color_t *dest)
{
    if (!CarouselCache_PageReady(slot) || y >= CACHE_HEIGHT)
        return;
    const CacheImage_t *image = &images[slot];
    for (unsigned index = image->rows[y]; index < image->rows[y + 1]; ++index) {
        CacheSpan_t span = image->spans[index];
        BlendPixels(image, span.solid, span.offset, span.end - span.first, dest + span.first);
    }
}

void CarouselCache_BlendRowFrom(unsigned slot, unsigned y, unsigned first, lv_color_t *dest)
{
    if (!CarouselCache_PageReady(slot) || y >= CACHE_HEIGHT)
        return;
    const CacheImage_t *image = &images[slot];
    // Интервалы строки отсортированы по X. Закрытая лицом часть не участвует в композиции.
    unsigned index = image->rows[y], end = image->rows[y + 1];
    if (index < end && image->spans[index].end <= first) {
        unsigned upper = end;
        while (index < upper) {
            unsigned middle = index + (upper - index) / 2;
            if (image->spans[middle].end <= first)
                index = middle + 1;
            else
                upper = middle;
        }
    }
    for (; index < end; ++index) {
        CacheSpan_t span = image->spans[index];
        unsigned begin = LV_MAX(first, span.first);
        unsigned offset = span.offset + (begin - span.first);
        BlendPixels(image, span.solid, offset, span.end - begin, dest + (begin - first));
    }
}
