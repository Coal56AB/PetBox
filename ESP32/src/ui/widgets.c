#include "widgets.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

lv_color_t Ui_PaletteAccent(lv_color_t background)
{
    lv_color_t contrast = lv_color_brightness(background) > 128 ? lv_color_black() : lv_color_white();
    return lv_color_mix(contrast, background, 225);
}

/* Одно и то же значение сохраняет текущую область экрана чистой */
void Ui_Text(Label_t *label, const char *format, ...)
{
    if (!label->object)
        return;
    char buffer[sizeof(label->text)];
    va_list args;
    va_start(args, format);
    vsnprintf(buffer, sizeof(buffer), format, args);
    va_end(args);
    if (!strcmp(buffer, label->text))
        return;
    memcpy(label->text, buffer, strlen(buffer) + 1);
    lv_label_set_text_static(label->object, label->text);
}

/* Настраивает строку по центру видимой хорды */
lv_obj_t *Ui_Label(lv_obj_t *parent, int center_y, int width, const char *caption)
{
    lv_obj_t *label = lv_label_create(parent);
    lv_obj_set_width(label, width);
    lv_obj_set_style_text_align(label, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_color(label, lv_color_hex(WHITE), 0);
    lv_label_set_long_mode(label, LV_LABEL_LONG_CLIP);
    lv_label_set_text_static(label, caption);
    lv_obj_align(label, LV_ALIGN_TOP_MID, 0, center_y - 13);
    return label;
}

/* Плашка кнопки имеет устойчивый размер и простую зону касания */
lv_obj_t *Ui_Button(lv_obj_t *parent, int x, int y, int width, const char *caption)
{
    lv_obj_t *button = lv_btn_create(parent);
    lv_obj_remove_style_all(button);
    lv_obj_set_size(button, width, 43);
    lv_obj_set_pos(button, x - width / 2, y - 21);
    lv_obj_set_style_radius(button, 17, 0);
    lv_obj_set_style_bg_color(button, lv_color_hex(CARD), 0);
    lv_obj_set_style_bg_opa(button, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(button, lv_color_hex(0x416765), LV_STATE_PRESSED);
    lv_obj_t *label = lv_label_create(button);
    lv_label_set_text_static(label, caption);
    lv_obj_set_style_text_color(label, lv_color_hex(MINT), 0);
    lv_obj_center(label);
    return label;
}

static void Digit(lv_draw_ctx_t *ctx, int x, int y, unsigned digit, lv_draw_line_dsc_t *pen, int scale)
{
    static const uint8_t masks[] = { 0x3f, 0x06, 0x5b, 0x4f, 0x66, 0x6d, 0x7d, 0x07, 0x7f, 0x6f };
    static const uint8_t segments[7][4] = { // Сегмент и координаты концов x1, y1, x2, y2 в пикселях
        {8,0,34,0}, {42,8,42,29}, {42,45,42,66}, {8,74,34,74},
        {0,45,0,66}, {0,8,0,29}, {8,37,34,37}
    };
    for (unsigned i = 0; i < 7; ++i) {
        if (!(masks[digit] & (1u << i)))
            continue;
        lv_point_t from = { x + segments[i][0] * scale / 100, y + segments[i][1] * scale / 100 };
        lv_point_t to = { x + segments[i][2] * scale / 100, y + segments[i][3] * scale / 100 };
        lv_draw_line(ctx, pen, &from, &to);
    }
}

/* До трех цифр перед двоеточием для длительности до 180 минут */
void Ui_DigitalTimeScaled(lv_draw_ctx_t *ctx, int center_x, int top, unsigned first, unsigned second,
    uint32_t accent, int scale)
{
    lv_draw_line_dsc_t pen;
    lv_draw_line_dsc_init(&pen);
    pen.round_start = pen.round_end = 1;
    pen.width = 8 * scale / 100;
    pen.color = lv_color_hex(WHITE);
    if (first >= 100) {
        center_x += 26 * scale / 100;
        Digit(ctx, center_x - 165 * scale / 100, top, first / 100, &pen, scale);
    }
    Digit(ctx, center_x - 112 * scale / 100, top, first / 10 % 10, &pen, scale);
    Digit(ctx, center_x - 59 * scale / 100, top, first % 10, &pen, scale);
    Digit(ctx, center_x + 17 * scale / 100, top, second / 10, &pen, scale);
    Digit(ctx, center_x + 70 * scale / 100, top, second % 10, &pen, scale);
    pen.color = lv_color_hex(accent);
    for (int y = 22; y <= 52; y += 30) {
        lv_point_t from = { center_x, top + y * scale / 100 }, to = { center_x, top + (y + 2) * scale / 100 };
        lv_draw_line(ctx, &pen, &from, &to);
    }
}

void Ui_DigitalTime(lv_draw_ctx_t *ctx, int center_x, int top, unsigned first, unsigned second, uint32_t accent)
{
    Ui_DigitalTimeScaled(ctx, center_x, top, first, second, accent, 100);
}

/* Геометрия знака независима от шрифта и размера подписи */
static void DrawTransport(lv_event_t *event)
{
    const TransportButton_t *control = lv_event_get_user_data(event);
    lv_draw_ctx_t *ctx = lv_event_get_draw_ctx(event);
    lv_area_t box;
    lv_obj_get_coords(control->button, &box);
    int x = (box.x1 + box.x2 + 1) / 2, y = (box.y1 + box.y2 + 1) / 2;
    lv_draw_rect_dsc_t fill;
    lv_draw_rect_dsc_init(&fill);
    lv_obj_t *label = lv_obj_get_child(control->button, 0);
    fill.bg_color = lv_obj_get_style_text_color(label, LV_PART_MAIN);
    if (control->glyph == TRANSPORT_PLAY) {
        lv_point_t points[3] = {{x - 7, y - 10}, {x + 10, y}, {x - 7, y + 10}};
        lv_draw_triangle(ctx, &fill, points);
    }
    else if (control->glyph == TRANSPORT_PAUSE) {
        fill.radius = 1;
        lv_area_t bar = {x - 8, y - 9, x - 3, y + 9};
        lv_draw_rect(ctx, &fill, &bar);
        bar.x1 += 11;
        bar.x2 += 11;
        lv_draw_rect(ctx, &fill, &bar);
    }
    else {
        lv_area_t mark = {x - 9, y - 9, x + 9, y + 9};
        fill.radius = control->glyph == TRANSPORT_RECORD ? LV_RADIUS_CIRCLE : 2;
        if (control->glyph == TRANSPORT_RECORD)
            fill.bg_color = lv_color_hex(0xff665f);
        lv_draw_rect(ctx, &fill, &mark);
    }
}

void Ui_TransportAttach(TransportButton_t *control, lv_obj_t *label, TransportGlyph_t glyph)
{
    control->button = lv_obj_get_parent(label);
    control->glyph = glyph;
    lv_obj_set_style_text_opa(label, LV_OPA_TRANSP, 0);
    lv_obj_add_event_cb(control->button, DrawTransport, LV_EVENT_DRAW_MAIN_END, control);
}

void Ui_TransportUpdate(TransportButton_t *control, TransportGlyph_t glyph)
{
    if (glyph == control->glyph)
        return;
    control->glyph = glyph;
    lv_obj_invalidate(control->button);
}
