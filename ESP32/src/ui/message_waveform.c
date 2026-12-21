#include "message_waveform.h"

#include <string.h>
#include "media_layout.h"

/* Вертикальные штрихи показывают нормализованные пики последовательных участков WAV. */
void MessageWaveform_Draw(const MessageWaveform_t *view, lv_draw_ctx_t *context, const lv_area_t *bounds)
{
    lv_area_t visible;
    int width = lv_area_get_width(bounds), height = lv_area_get_height(bounds);
    if (width <= 0 || height <= 0 || !_lv_area_intersect(&visible, bounds, context->clip_area))
        return;
    lv_draw_rect_dsc_t bar;
    lv_draw_rect_dsc_init(&bar);
    bar.bg_opa = LV_OPA_COVER;
    bar.radius = 1;
    int thickness = LV_CLAMP(1, width / MESSAGE_WAVEFORM_BARS - 2, 4);
    for (unsigned index = 0; index < MESSAGE_WAVEFORM_BARS; ++index) {
        int x = bounds->x1 + (int)(2 * index + 1) * width / (2 * MESSAGE_WAVEFORM_BARS);
        int length = 2 + (int)(height - 2) * (view->ready ? view->peaks[index] : 0) / 255;
        int y = bounds->y1 + (height - length) / 2;
        lv_area_t area = {x - thickness / 2, y, x + (thickness - 1) / 2, y + length - 1};
        bar.bg_color = MediaTone(index * 100 < view->progress * MESSAGE_WAVEFORM_BARS ? MEDIA_ACCENT : MEDIA_MUTED);
        lv_draw_rect(context, &bar, &area);
    }
}

static void DrawWaveform(lv_event_t *event)
{
    MessageWaveform_t *view = lv_event_get_user_data(event);
    lv_area_t bounds;
    lv_obj_get_coords(view->object, &bounds);
    MessageWaveform_Draw(view, lv_event_get_draw_ctx(event), &bounds);
}

void MessageWaveform_Build(MessageWaveform_t *view, lv_obj_t *parent, int x, int y, int width, int height)
{
    view->object = lv_obj_create(parent);
    lv_obj_remove_style_all(view->object);
    lv_obj_clear_flag(view->object, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_pos(view->object, x, y);
    lv_obj_set_size(view->object, width, height);
    lv_obj_add_event_cb(view->object, DrawWaveform, LV_EVENT_DRAW_MAIN, view);
}

void MessageWaveform_Set(MessageWaveform_t *view, const uint8_t peaks[MESSAGE_WAVEFORM_BARS], bool ready, unsigned progress)
{
    progress = LV_MIN(progress, 100u);
    if (view->ready == ready && view->progress == progress && !memcmp(view->peaks, peaks, sizeof(view->peaks)))
        return;
    memcpy(view->peaks, peaks, sizeof(view->peaks));
    view->ready = ready;
    view->progress = progress;
    lv_obj_invalidate(view->object);
}
