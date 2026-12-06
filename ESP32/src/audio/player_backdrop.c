#include "audio/player_backdrop.h"
#include "ui/media_layout.h"
#include "ui/widgets.h"
#include "esp_heap_caps.h"
#include <string.h>

static lv_img_dsc_t backdrop; // Подготовленный фон плеера в PSRAM

const lv_img_dsc_t *PlayerBackdrop_RasterSource(lv_obj_t *screen)
{
    return backdrop.data && lv_obj_get_style_bg_img_src(screen, LV_PART_MAIN) == &backdrop ?
        &backdrop : NULL;
}

typedef struct {
    uint32_t red, green, blue; // Взвешенные суммы каналов sRGB
    uint32_t weight;          // Сумма весов выборки
} PlayerBackdropSample_t;

/* Редкая выборка цветных участков сохраняет оттенок обложки и обходится без буфера. */
static lv_color_hsv_t PlayerBackdrop_Sample(const uint16_t *pixels, unsigned width,
                                                   unsigned first, unsigned end)
{
    PlayerBackdropSample_t sample = {0};
    unsigned dx = LV_MAX(1, width / 12);
    unsigned dy = LV_MAX(1, (end - first) / 6);
    for (unsigned y = first + dy / 2; y < end; y += dy) {
        for (unsigned x = dx / 2; x < width; x += dx) {
            uint16_t value = pixels[(size_t)y * width + x];
#if LV_COLOR_16_SWAP
            value = (uint16_t)(value >> 8 | value << 8);
#endif
            unsigned r5 = value >> 11;
            unsigned g6 = (value >> 5) & 63;
            unsigned b5 = value & 31;
            unsigned red = (r5 << 3) | (r5 >> 2);
            unsigned green = (g6 << 2) | (g6 >> 4);
            unsigned blue = (b5 << 3) | (b5 >> 2);
            unsigned high = LV_MAX(red, LV_MAX(green, blue));
            unsigned low = LV_MIN(red, LV_MIN(green, blue));
            unsigned weight = 8 + (high - low) / 4;
            sample.red += red * weight;
            sample.green += green * weight;
            sample.blue += blue * weight;
            sample.weight += weight;
        }
    }
    return lv_color_rgb_to_hsv(sample.red / sample.weight, sample.green / sample.weight,
                               sample.blue / sample.weight);
}

static lv_color_t PlayerBackdrop_Tone(lv_color_hsv_t cover, lv_color_hsv_t base)
{
    if (cover.s < 8)
        return lv_color_hsv_to_rgb(base.h, base.s, base.v);

    unsigned saturation = LV_CLAMP(24, cover.s * 3 / 4, 69);
    unsigned value = LV_CLAMP(15, base.v / 3 + cover.v / 4 + 8, 41);
    return lv_color_hsv_to_rgb(cover.h, saturation, value);
}

/* Для каждой точки градиента проверяется предельная яркость по всем трём каналам. */
static bool PlayerBackdrop_Readable(lv_color_t top, lv_color_t bottom)
{
    lv_color32_t a = {.full = lv_color_to32(top)}, b = {.full = lv_color_to32(bottom)};
    lv_color_t limit = lv_color_make(LV_MAX(a.ch.red, b.ch.red), LV_MAX(a.ch.green, b.ch.green),
        LV_MAX(a.ch.blue, b.ch.blue));
    lv_color_t text = lv_color_white();
    return Ui_ReadableColor(lv_color_to32(text), lv_color_to32(limit), 4.5f).full == text.full;
}

/* Один растр используется на всех кадрах и полосах до смены цвета. */
static void PlayerBackdrop_Raster(lv_obj_t *screen, lv_color_t top, lv_color_t bottom)
{
    lv_disp_t *display = lv_obj_get_disp(screen);
    unsigned width = lv_disp_get_hor_res(display);
    unsigned height = lv_disp_get_ver_res(display);
    if (!backdrop.data) {
        backdrop.data_size = (size_t)width * height * sizeof(lv_color_t);
        backdrop.data = heap_caps_malloc(backdrop.data_size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!backdrop.data)
            return;
        backdrop.header.cf = LV_IMG_CF_TRUE_COLOR;
        backdrop.header.w = width;
        backdrop.header.h = height;
    }

    static const uint8_t thresholds[4][4] = { // Порог округления по строке и столбцу узора
        {0, 8, 2, 10}, {12, 4, 14, 6}, {3, 11, 1, 9}, {15, 7, 13, 5}
    };
    lv_color32_t a = {.full = lv_color_to32(top)}, b = {.full = lv_color_to32(bottom)};
    lv_color_t *pixels = (lv_color_t *)backdrop.data;
    unsigned span = LV_MAX(1, height - 1);
    for (unsigned y = 0; y < height; ++y) {
        unsigned red = (a.ch.red * (span - y) + b.ch.red * y) * 31 * 16 / (span * 255);
        unsigned green = (a.ch.green * (span - y) + b.ch.green * y) * 63 * 16 / (span * 255);
        unsigned blue = (a.ch.blue * (span - y) + b.ch.blue * y) * 31 * 16 / (span * 255);
        lv_color_t *row = pixels + (size_t)y * width;
        unsigned seed = LV_MIN(width, PLAYER_BACKDROP_REPEAT);
        for (unsigned x = 0; x < seed; ++x) {
            unsigned offset = thresholds[y & 3][x];
            row[x] = lv_color_make(((red + offset) >> 4) << 3,
                ((green + offset) >> 4) << 2, ((blue + offset) >> 4) << 3);
        }
        for (unsigned filled = seed, count; filled < width; filled += count) {
            count = LV_MIN(filled, width - filled);
            memcpy(row + filled, row, count * sizeof(*row));
        }
    }
    lv_obj_set_style_bg_img_src(screen, &backdrop, LV_PART_MAIN);
    lv_obj_invalidate(screen);
}

/* Пока обложка не загружена, тёмный цвет сохраняет контраст белых элементов. */
void PlayerBackdrop_Set(lv_obj_t *screen, bool enabled, const uint16_t *pixels, unsigned width, unsigned height)
{
    if (!enabled) {
        lv_obj_remove_local_style_prop(screen, LV_STYLE_BG_IMG_SRC, LV_PART_MAIN);
        lv_obj_remove_local_style_prop(screen, LV_STYLE_BG_COLOR, LV_PART_MAIN);
        return;
    }

    lv_color_t base = MediaTone(MEDIA_BACKGROUND);
    lv_color_hsv_t anchor = lv_color_to_hsv(base);
    if (lv_color_brightness(base) > 85) {
        anchor.v = 13;
        base = lv_color_hsv_to_rgb(anchor.h, anchor.s, anchor.v);
    }
    lv_obj_set_style_bg_color(screen, base, LV_PART_MAIN);
    if (!pixels || !width || !height) {
        lv_obj_remove_local_style_prop(screen, LV_STYLE_BG_IMG_SRC, LV_PART_MAIN);
        return;
    }

    lv_color_hsv_t upper = PlayerBackdrop_Sample(pixels, width, 0, height - height / 3);
    lv_color_hsv_t lower = PlayerBackdrop_Sample(pixels, width, height / 3, height);
    lv_color_t upper_tone = PlayerBackdrop_Tone(upper, anchor);
    lv_color_t lower_tone = PlayerBackdrop_Tone(lower, anchor);

    lv_color_t top = base, bottom = base;
    for (unsigned blend = 204; blend >= 17; blend -= 17) {
        lv_color_t a = lv_color_mix(upper_tone, base, blend);
        lv_color_t b = lv_color_mix(lower_tone, base, blend / 2);
        if (PlayerBackdrop_Readable(a, b)) {
            top = a;
            bottom = b;
            break;
        }
    }
    PlayerBackdrop_Raster(screen, top, bottom);
}
