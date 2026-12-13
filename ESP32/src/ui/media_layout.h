#pragma once

#include "lvgl.h"

LV_FONT_DECLARE(petbox_ui_font);
LV_FONT_DECLARE(petbox_ui_title_font);
LV_FONT_DECLARE(petbox_ui_number_font);
LV_FONT_DECLARE(petbox_ui_counter_font);
LV_FONT_DECLARE(petbox_ui_caption_font);
LV_FONT_DECLARE(petbox_ui_name_font);
LV_FONT_DECLARE(petbox_ui_temperature_font);
LV_FONT_DECLARE(petbox_ui_weather_font);

enum {
    MEDIA_BACKGROUND = 0x1000000, MEDIA_SURFACE, MEDIA_SELECTED, MEDIA_TEXT, MEDIA_MUTED,
    MEDIA_ACCENT, MEDIA_TRACK, MEDIA_ON_ACCENT, MEDIA_STATUS, MEDIA_HEART, MEDIA_HUG,
    MEDIA_FLOWER, MEDIA_RECORDING, MEDIA_COLOR_END
};

lv_color_t MediaTone(uint32_t color);
void MediaStyle(lv_obj_t *object, uint32_t color, lv_style_prop_t property, lv_style_selector_t selector);

static inline void MediaColor(lv_obj_t *object, uint32_t color)
{
    MediaStyle(object, color, LV_STYLE_BG_COLOR, 0);
    lv_obj_set_style_bg_opa(object, LV_OPA_COVER, 0);
}

static inline lv_obj_t *MediaShape(lv_obj_t *parent, int x, int y, int width, int height,
    int radius, uint32_t color)
{
    lv_obj_t *object = lv_obj_create(parent);
    lv_obj_remove_style_all(object);
    lv_obj_clear_flag(object, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_pos(object, x, y);
    lv_obj_set_size(object, width, height);
    lv_obj_set_style_radius(object, radius, 0);
    MediaColor(object, color);
    return object;
}

static inline lv_obj_t *MediaMask(lv_obj_t *parent, int x, int y, const lv_img_dsc_t *mask, uint32_t color)
{
    lv_obj_t *img = lv_img_create(parent);
    lv_obj_clear_flag(img, LV_OBJ_FLAG_CLICKABLE);
    lv_img_set_src(img, mask);
    MediaStyle(img, color, LV_STYLE_IMG_RECOLOR, 0);
    lv_obj_set_style_img_recolor_opa(img, LV_OPA_COVER, 0);
    lv_obj_set_pos(img, x - mask->header.w / 2, y - mask->header.h / 2);
    return img;
}

static inline void MediaMaskColor(lv_obj_t *img, uint32_t color)
{
    lv_obj_set_style_img_recolor(img, MediaTone(color), 0);
}

static inline void MediaLabel(lv_obj_t *label, const lv_font_t *font, uint32_t color)
{
    lv_obj_set_style_text_font(label, font, 0);
    MediaStyle(label, color, LV_STYLE_TEXT_COLOR, 0);
}

/* Экраны знакомства используют одну кнопку перехода. */
static inline lv_obj_t *MediaWelcomeNext(lv_obj_t *parent)
{
    lv_obj_t *button = MediaShape(parent, 116, 295, 128, 40, 20, MEDIA_ACCENT);
    lv_obj_add_flag(button, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_t *label = lv_label_create(button);
    lv_label_set_text_static(label, "Далее");
    MediaLabel(label, &petbox_ui_font, MEDIA_ON_ACCENT);
    lv_obj_center(label);
    return button;
}

enum { MEDIA_SCROLL_WIDTH = 6, MEDIA_SCROLL_HEIGHT = 147, MEDIA_SCROLL_MIN_THUMB = 22 };

static inline lv_obj_t *MediaScrollIndicator(lv_obj_t *parent, int x, int y)
{
    lv_obj_t *track = MediaShape(parent, x, y, MEDIA_SCROLL_WIDTH, MEDIA_SCROLL_HEIGHT,
        MEDIA_SCROLL_WIDTH / 2, MEDIA_TRACK);
    lv_obj_add_flag(track, LV_OBJ_FLAG_HIDDEN);
    return MediaShape(track, 0, 0, MEDIA_SCROLL_WIDTH, MEDIA_SCROLL_MIN_THUMB,
        MEDIA_SCROLL_WIDTH / 2, MEDIA_ACCENT);
}

static inline void MediaScrollPosition(lv_obj_t *thumb, unsigned position, unsigned visible, unsigned total)
{
    lv_obj_t *track = lv_obj_get_parent(thumb);
    if (!visible || total <= visible) {
        lv_obj_add_flag(track, LV_OBJ_FLAG_HIDDEN);
        return;
    }
    lv_obj_clear_flag(track, LV_OBJ_FLAG_HIDDEN);
    unsigned height = (MEDIA_SCROLL_HEIGHT * (uint64_t)visible + total / 2) / total;
    height = LV_MAX(MEDIA_SCROLL_MIN_THUMB, height);
    unsigned range = total - visible;
    unsigned offset = ((MEDIA_SCROLL_HEIGHT - height) * (uint64_t)LV_MIN(position, range) + range / 2) / range;
    lv_obj_set_height(thumb, height);
    lv_obj_set_y(thumb, offset);
}

static inline lv_obj_t *MediaControl(lv_obj_t *root, int x, int y, int size,
    const lv_img_dsc_t *icon, bool primary, lv_obj_t **glyph, lv_event_cb_t event)
{
    lv_obj_t *button = MediaShape(root, x - size / 2, y - size / 2, size, size, size / 2,
        primary ? MEDIA_ACCENT : MEDIA_SELECTED);
    lv_obj_add_flag(button, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_t *image = MediaMask(button, size / 2, size / 2, icon, primary ? MEDIA_ON_ACCENT : MEDIA_TEXT);
    if (glyph)
        *glyph = image;
    lv_obj_add_event_cb(button, event, LV_EVENT_CLICKED, NULL);
    return button;
}
