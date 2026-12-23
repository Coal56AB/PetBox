#include "edge_hint.h"
#include "src/draw/sw/lv_draw_sw_blend.h"
#include "esp_heap_caps.h"
#include <math.h>
#include <stdlib.h>

enum { GLOW_DEPTH = EDGE_HINT_WIDTH + EDGE_HINT_SHIFT, GLOW_CENTER = 12,
    GLOW_SIGMA_DEPTH = 34, GLOW_SIGMA_LENGTH = 80, GLOW_SCALE = 1024 };

void EdgeHint_Release(EdgeHint_t *hint)
{
    heap_caps_free(hint->mask);
    hint->mask = NULL;
    hint->tones_valid = false;
}

/* Раздельные гауссовы веса создают вытянутый ореол вдоль любого края. */
bool EdgeHint_Prepare(EdgeHint_t *hint, EdgeHintSide_t side)
{
    if (hint->mask && hint->side == side)
        return true;
    EdgeHint_Release(hint);
    hint->mask = heap_caps_malloc(GLOW_DEPTH * EDGE_HINT_LENGTH, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!hint->mask)
        return false;
    hint->side = side;
    uint16_t depths[GLOW_DEPTH]; // Вес столбца от края, 0..1024
    for (unsigned depth = 0; depth < GLOW_DEPTH; ++depth) {
        float distance = ((float)depth - GLOW_CENTER) / GLOW_SIGMA_DEPTH;
        depths[depth] = (uint16_t)lroundf(GLOW_SCALE * expf(-0.5f * distance * distance));
    }
    static const uint8_t dither[4][4] = {{0, 8, 2, 10}, {12, 4, 14, 6},
        {3, 11, 1, 9}, {15, 7, 13, 5}}; // Пространственные пороги RGB565 по строке и столбцу
    for (unsigned length = 0; length < EDGE_HINT_LENGTH; ++length) {
        float distance = ((float)length - EDGE_HINT_LENGTH / 2) / GLOW_SIGMA_LENGTH;
        unsigned weight = lroundf(GLOW_SCALE * expf(-0.5f * distance * distance)) * EDGE_HINT_OPACITY;
        for (unsigned depth = 0; depth < GLOW_DEPTH; ++depth) {
            int alpha = weight * depths[depth] / (GLOW_SCALE * GLOW_SCALE);
            // Слабое упорядоченное рассеивание уменьшает видимые полосы на RGB565.
            int noise = ((int)dither[length & 3][depth & 3] - 8) / 2;
            lv_opa_t value = (lv_opa_t)LV_CLAMP(0, alpha + noise * LV_MIN(alpha, 4) / 4, EDGE_HINT_OPACITY);
            unsigned row = side == EDGE_HINT_TOP ? depth : side == EDGE_HINT_BOTTOM ? GLOW_DEPTH - 1 - depth : length;
            unsigned column = side == EDGE_HINT_RIGHT ? GLOW_DEPTH - 1 - depth : side == EDGE_HINT_LEFT ? depth : length;
            unsigned stride = side == EDGE_HINT_LEFT || side == EDGE_HINT_RIGHT ? GLOW_DEPTH : EDGE_HINT_LENGTH;
            hint->mask[row * stride + column] = value;
        }
    }
    return true;
}

/* Таблица готовых цветов обновляется только при изменении палитры или непрозрачности. */
static void PrepareTones(EdgeHint_t *hint, lv_color_t background, lv_color_t color, lv_opa_t opacity)
{
    if (hint->tones_valid && hint->opacity == opacity && hint->color.full == color.full &&
        hint->background.full == background.full)
        return;
    for (unsigned alpha = 0; alpha <= EDGE_HINT_OPACITY; ++alpha) {
        unsigned mixed = opacity == LV_OPA_COVER ? alpha : alpha * opacity >> 8;
        hint->tones[alpha] = lv_color_mix(color, background, mixed);
    }
    hint->opacity = opacity;
    hint->color = color;
    hint->background = background;
    hint->tones_valid = true;
}

void EdgeHint_Draw(EdgeHint_t *hint, lv_draw_ctx_t *context, const lv_area_t *box,
    int shift, lv_color_t color, lv_color_t background, lv_opa_t opacity, bool solid)
{
    lv_area_t clip;
    if (!hint->mask || !_lv_area_intersect(&clip, context->clip_area, box))
        return;
    lv_area_t mask = *box; // Область подготовленной маски с запасом на сдвиг
    switch (hint->side) {
    case EDGE_HINT_LEFT: mask.x1 -= shift; mask.x2 = mask.x1 + GLOW_DEPTH - 1; break;
    case EDGE_HINT_RIGHT: mask.x2 += shift; mask.x1 = mask.x2 - GLOW_DEPTH + 1; break;
    case EDGE_HINT_BOTTOM: mask.y2 += shift; mask.y1 = mask.y2 - GLOW_DEPTH + 1; break;
    case EDGE_HINT_TOP: mask.y1 -= shift; mask.y2 = mask.y1 + GLOW_DEPTH - 1; break;
    }
    if (solid) {
        if (!_lv_area_intersect(&clip, &clip, context->buf_area))
            return;
        PrepareTones(hint, background, color, opacity);
        if (context->wait_for_finish)
            context->wait_for_finish(context);
        // На ровном фоне готовые цвета сразу попадают в видимую полосу кадрового буфера.
        int stride = lv_area_get_width(context->buf_area);
        int mask_stride = lv_area_get_width(&mask);
        int width = lv_area_get_width(&clip);
        lv_color_t *pixels = (lv_color_t *)context->buf +
            (clip.y1 - context->buf_area->y1) * stride + clip.x1 - context->buf_area->x1;
        const lv_opa_t *row = hint->mask + (clip.y1 - mask.y1) * mask_stride + clip.x1 - mask.x1;
        for (int y = clip.y1; y <= clip.y2; ++y) {
            for (int x = 0; x < width; ++x)
                pixels[x] = hint->tones[row[x]];
            pixels += stride;
            row += mask_stride;
        }
        return;
    }
    // Маска смешивается с уже отрисованным фоном во всей видимой полосе LVGL.
    lv_draw_sw_blend_dsc_t blend = {.blend_area = &clip, .mask_area = &mask,
        .mask_buf = hint->mask, .mask_res = LV_DRAW_MASK_RES_CHANGED, .color = color, .opa = opacity};
    lv_draw_sw_blend(context, &blend);
}
