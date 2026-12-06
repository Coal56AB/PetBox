#include "widgets.h"
#include "media_layout.h"

LV_FONT_DECLARE(lv_font_montserrat_48);
LV_FONT_DECLARE(petbox_font);

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

static lv_style_t theme[UI_TONE_COUNT]; // Общие стили по UiTone_t
static lv_color_t colors[UI_TONE_COUNT]; // Цвета отрисовки по UiTone_t
static bool theme_ready;
static uint32_t theme_rgb;

static const lv_style_prop_t media_properties[] = {
    LV_STYLE_BG_COLOR, LV_STYLE_TEXT_COLOR, LV_STYLE_IMG_RECOLOR, LV_STYLE_ARC_COLOR
}; // Свойство по номеру канала
static lv_style_t media_styles[MEDIA_COLOR_END - MEDIA_BACKGROUND][4]; // Роль, затем канал
static lv_color_t media_colors[MEDIA_COLOR_END - MEDIA_BACKGROUND]; // Цвет по роли

static float LinearChannel(unsigned channel)
{
    float value = channel / 255.0f;
    return value <= 0.04045f ? value / 12.92f : powf((value + 0.055f) / 1.055f, 2.4f);
}

static float Luminance(lv_color_t color)
{
    uint32_t rgb = lv_color_to32(color);
    return 0.2126f * LinearChannel((rgb >> 16) & 255) +
        0.7152f * LinearChannel((rgb >> 8) & 255) + 0.0722f * LinearChannel(rgb & 255);
}

/* Выбирает читаемый тон по относительной яркости, включая квантование дисплея. */
static lv_color_t Contrast(lv_color_t background, unsigned hue, unsigned saturation)
{
    lv_color_t light = lv_color_hsv_to_rgb(hue, saturation, 100);
    lv_color_t dark = lv_color_hsv_to_rgb(hue, saturation, 17);
    float base = Luminance(background) + 0.05f;
    float lighter = (Luminance(light) + 0.05f) / base;
    float darker = base / (Luminance(dark) + 0.05f);
    if (lighter >= 4.5f || darker >= 4.5f)
        return lighter >= darker ? light : dark;

    bool prefer_light = base < 0.179f + 0.05f;
    lv_color_t limit = prefer_light ? lv_color_white() : lv_color_black();
    lv_color_t tint = prefer_light ? light : dark;
    for (unsigned weight = 64; weight < 255; weight += 64) {
        lv_color_t blend = lv_color_mix(limit, tint, weight);
        float sample = Luminance(blend) + 0.05f;
        if (LV_MAX(sample, base) >= LV_MIN(sample, base) * 4.5f)
            return blend;
    }
    return limit;
}

lv_color_t Ui_PaletteAccent(lv_color_t background)
{
    if (theme_ready && colors[UI_TONE_SCREEN].full == background.full)
        return colors[UI_TONE_ACCENT];
    lv_color_hsv_t hue = lv_color_to_hsv(background);
    return Contrast(background, hue.s > 8 ? hue.h : 270, 24);
}

/* Самые яркие насыщенные цвета смягчаются только при заливке всего экрана. */
lv_color_t Ui_ThemeBackground(uint32_t rgb)
{
    lv_color_hsv_t hsv = lv_color_rgb_to_hsv((rgb >> 16) & 255, (rgb >> 8) & 255, rgb & 255);
    if (hsv.v <= 65 || hsv.s <= 58)
        return lv_color_hex(rgb);
    unsigned saturation = hsv.s - (hsv.s - 58) * (hsv.v - 65) / 35;
    return lv_color_hsv_to_rgb(hsv.h, saturation, hsv.v);
}

/* Выбранный цвет сохраняет оттенок, когда для видимости меняется его яркость. */
lv_color_t Ui_ReadableColor(uint32_t rgb, uint32_t background, float minimum)
{
    lv_color_t color = lv_color_hex(rgb), base = lv_color_hex(background);
    float fill = Luminance(color) + 0.05f, surface = Luminance(base) + 0.05f;
    if (LV_MAX(fill, surface) >= LV_MIN(fill, surface) * minimum)
        return color;
    lv_color_hsv_t hsv = lv_color_rgb_to_hsv((rgb >> 16) & 255, (rgb >> 8) & 255, rgb & 255);
    lv_color_t readable = Contrast(base, hsv.h, hsv.s < 8 ? 0 : LV_CLAMP(22, hsv.s, 42));
    for (unsigned weight = 64; weight <= 256; weight += 32) {
        lv_color_t blend = lv_color_mix(readable, color, LV_MIN(weight, 255));
        fill = Luminance(blend) + 0.05f;
        if (LV_MAX(fill, surface) >= LV_MIN(fill, surface) * minimum)
            return blend;
    }
    return readable;
}

/* Цвет роли обновляется и у уже построенных экранов. */
static void SetMediaPalette(unsigned hue)
{
    lv_color_t base = colors[UI_TONE_SCREEN];
    lv_color_t foreground = colors[UI_TONE_TEXT];
    lv_color_t active = colors[UI_TONE_ACTIVE];
    lv_color_t accent = colors[UI_TONE_ACCENT];
    uint32_t card = lv_color_to32(active);
    uint32_t screen = lv_color_to32(base);
    lv_color_t palette[] = {
        base, colors[UI_TONE_CARD], active, foreground, colors[UI_TONE_MUTED], accent,
        colors[UI_TONE_LINE], Contrast(accent, hue, 22), colors[UI_TONE_STATUS],
        Ui_ReadableColor(0xffa19b, card, 3.0f), Ui_ReadableColor(0xffc975, card, 3.0f),
        Ui_ReadableColor(0xdac0ff, card, 3.0f), Ui_ReadableColor(0xf48e82, screen, 3.0f)
    }; // Цвет по роли MEDIA_BACKGROUND...MEDIA_RECORDING
    for (unsigned role = 0; role < (sizeof(media_colors) / sizeof(*media_colors)); ++role) {
        media_colors[role] = palette[role];
        for (unsigned channel = 0; channel < (sizeof(media_properties) / sizeof(*media_properties)); ++channel) {
            lv_style_t *style = &media_styles[role][channel];
            if (lv_style_is_empty(style))
                continue;
            lv_style_set_prop(style, media_properties[channel], (lv_style_value_t){ .color = palette[role] });
        }
    }
}

lv_color_t MediaTone(uint32_t color)
{
    if (color < MEDIA_BACKGROUND || color >= MEDIA_COLOR_END)
        return lv_color_hex(color);
    if (!theme_ready)
        Ui_ThemeSet(BACKGROUND);
    return media_colors[color - MEDIA_BACKGROUND];
}

void MediaStyle(lv_obj_t *object, uint32_t color, lv_style_prop_t property, lv_style_selector_t selector)
{
    lv_style_value_t value = { .color = MediaTone(color) };
    if (color >= MEDIA_BACKGROUND && color < MEDIA_COLOR_END) {
        for (unsigned channel = 0; channel < (sizeof(media_properties) / sizeof(*media_properties)); ++channel) {
            if (media_properties[channel] != property)
                continue;
            lv_style_t *style = &media_styles[color - MEDIA_BACKGROUND][channel];
            if (lv_style_is_empty(style))
                lv_style_set_prop(style, property, value);
            lv_obj_add_style(object, style, selector);
            return;
        }
    }
    lv_obj_set_local_style_prop(object, property, value, selector);
}

/* Построенные страницы сохраняют ссылки на общие стили при смене палитры. */
void Ui_ThemeSet(uint32_t rgb)
{
    lv_color_t background = Ui_ThemeBackground(rgb);
    if (theme_ready && theme_rgb == rgb)
        return;
    if (!theme_ready) {
        for (unsigned index = 0; index < UI_TONE_COUNT; ++index)
            lv_style_init(&theme[index]);
        for (unsigned role = 0; role < sizeof(media_styles) / sizeof(*media_styles); ++role)
            for (unsigned channel = 0; channel < sizeof(media_properties) / sizeof(*media_properties); ++channel)
                lv_style_init(&media_styles[role][channel]);
        theme_ready = true;
    }

    theme_rgb = rgb;
    lv_color_hsv_t hsv = lv_color_rgb_to_hsv((rgb >> 16) & 255, (rgb >> 8) & 255, rgb & 255);
    unsigned hue = hsv.s > 8 ? hsv.h : 270;
    lv_color_t foreground = Contrast(background, hue, 12);
    colors[UI_TONE_SCREEN] = background;
    colors[UI_TONE_CARD] = lv_color_mix(foreground, background, 37);
    colors[UI_TONE_ACTIVE] = lv_color_mix(foreground, background, 66);
    colors[UI_TONE_ACCENT] = Contrast(background, hue, 29);
    colors[UI_TONE_MUTED] = Contrast(background, hue, 19);
    colors[UI_TONE_STATUS] = Contrast(background, (hue + 29) % 360, 32);
    colors[UI_TONE_TEXT] = foreground;
    colors[UI_TONE_LINE] = lv_color_mix(colors[UI_TONE_ACCENT], background, 108);
    colors[UI_TONE_STATUS_TEXT] = colors[UI_TONE_STATUS];
    for (unsigned index = 0; index < UI_TONE_COUNT; ++index) {
        lv_color_t text = colors[index];
        if (index <= UI_TONE_ACCENT || index == UI_TONE_STATUS) {
            text = Contrast(colors[index], hue, index == UI_TONE_SCREEN ? 12 : 22);
            lv_style_set_bg_color(&theme[index], colors[index]);
            lv_style_set_border_color(&theme[index], index == UI_TONE_ACCENT || index == UI_TONE_STATUS ?
                text : colors[UI_TONE_LINE]);
        }
        lv_style_set_text_color(&theme[index], text);
    }
    SetMediaPalette(hue);
    lv_obj_report_style_change(NULL);
}

lv_color_t Ui_ThemeTone(UiTone_t tone)
{
    if (!theme_ready)
        Ui_ThemeSet(BACKGROUND);
    return colors[tone];
}

void Ui_ThemeStyle(lv_obj_t *object, UiTone_t tone, lv_style_selector_t selector)
{
    if (!theme_ready)
        Ui_ThemeSet(BACKGROUND);
    lv_obj_add_style(object, &theme[tone], selector);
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
    /* Троеточие меняет строку LVGL, поэтому исходный текст хранится отдельно. */
    if (lv_label_get_long_mode(label->object) == LV_LABEL_LONG_DOT)
        lv_label_set_text(label->object, label->text);
    else
        lv_label_set_text_static(label->object, label->text);
}

/* Настраивает строку по центру видимой хорды */
lv_obj_t *Ui_Label(lv_obj_t *parent, int center_y, int width, const char *caption)
{
    lv_obj_t *label = lv_label_create(parent);
    lv_obj_set_width(label, width);
    lv_obj_set_style_text_align(label, LV_TEXT_ALIGN_CENTER, 0);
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
    Ui_ThemeStyle(button, UI_TONE_CARD, LV_PART_MAIN);
    lv_obj_set_style_bg_opa(button, LV_OPA_COVER, 0);
    Ui_ThemeStyle(button, UI_TONE_ACTIVE, LV_STATE_PRESSED);
    Ui_ThemeStyle(button, UI_TONE_ACTIVE, LV_STATE_CHECKED);
    lv_obj_t *label = lv_label_create(button);
    lv_label_set_text_static(label, caption);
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
    int scale)
{
    lv_draw_line_dsc_t pen;
    lv_draw_line_dsc_init(&pen);
    pen.round_start = pen.round_end = 1;
    pen.width = 8 * scale / 100;
    pen.color = Ui_ThemeTone(UI_TONE_TEXT);
    if (first >= 100) {
        center_x += 26 * scale / 100;
        Digit(ctx, center_x - 165 * scale / 100, top, first / 100, &pen, scale);
    }
    Digit(ctx, center_x - 112 * scale / 100, top, first / 10 % 10, &pen, scale);
    Digit(ctx, center_x - 59 * scale / 100, top, first % 10, &pen, scale);
    Digit(ctx, center_x + 17 * scale / 100, top, second / 10, &pen, scale);
    Digit(ctx, center_x + 70 * scale / 100, top, second % 10, &pen, scale);
    pen.color = Ui_ThemeTone(UI_TONE_ACCENT);
    for (int y = 22; y <= 52; y += 30) {
        lv_point_t from = { center_x, top + y * scale / 100 };
        // При малом масштабе LVGL пропускает штрих нулевой длины.
        lv_point_t to = { center_x, from.y + LV_MAX(1, (y + 2) * scale / 100 - y * scale / 100) };
        lv_draw_line(ctx, &pen, &from, &to);
    }
}

void Ui_DigitalTime(lv_draw_ctx_t *ctx, int center_x, int top, unsigned first, unsigned second)
{
    Ui_DigitalTimeScaled(ctx, center_x, top, first, second, 100);
}

/* Рисует ломаные стрелки в пределах пиктограммы. */
static void DrawMusicMode(lv_draw_ctx_t *ctx, int x, int y, TransportGlyph_t glyph, lv_color_t color)
{
    static const lv_point_t shuffle[][2] = {
        {{-10,-6},{-6,-6}}, {{-6,-6},{6,6}}, {{6,6},{10,6}},
        {{-10,6},{-6,6}}, {{-6,6},{-2,2}}, {{2,-2},{6,-6}}, {{6,-6},{10,-6}},
        {{7,-9},{10,-6}}, {{7,-3},{10,-6}}, {{7,3},{10,6}}, {{7,9},{10,6}}
    }; // Отрезки перемешивания
    static const lv_point_t repeat[][2] = {
        {{-10,1},{-10,-6}}, {{-10,-6},{10,-6}}, {{7,-9},{10,-6}}, {{7,-3},{10,-6}},
        {{10,-1},{10,6}}, {{10,6},{-10,6}}, {{-7,3},{-10,6}}, {{-7,9},{-10,6}}
    }; // Отрезки повтора
    const lv_point_t (*segments)[2] = glyph == TRANSPORT_SHUFFLE ? shuffle : repeat;
    unsigned count = glyph == TRANSPORT_SHUFFLE ? sizeof(shuffle) / sizeof(*shuffle) :
        sizeof(repeat) / sizeof(*repeat);
    lv_draw_line_dsc_t pen;
    lv_draw_line_dsc_init(&pen);
    pen.color = color;
    pen.width = 2;
    pen.round_start = pen.round_end = 1;
    for (unsigned index = 0; index < count; ++index) {
        lv_point_t from = { x + segments[index][0].x, y + segments[index][0].y };
        lv_point_t to = { x + segments[index][1].x, y + segments[index][1].y };
        lv_draw_line(ctx, &pen, &from, &to);
    }
    if (glyph == TRANSPORT_REPEAT_ONE) {
        lv_point_t top = { x, y - 2 }, bottom = { x, y + 2 };
        lv_point_t flag = { x - 2, y - 1 };
        lv_draw_line(ctx, &pen, &flag, &top);
        lv_draw_line(ctx, &pen, &top, &bottom);
    }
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
    fill.bg_color = lv_obj_has_state(control->button, LV_STATE_DISABLED) ?
        Ui_ThemeTone(UI_TONE_LINE) : lv_obj_get_style_text_color(label, LV_PART_MAIN);
    if (control->glyph >= TRANSPORT_SHUFFLE) {
        bool active = lv_obj_has_state(control->button, LV_STATE_CHECKED);
        bool pressed = lv_obj_has_state(control->button, LV_STATE_PRESSED);
        lv_color_t background = Ui_ThemeTone(pressed ? UI_TONE_ACTIVE : UI_TONE_SCREEN);
        lv_color_t color = active ? Ui_ThemeTone(UI_TONE_ACCENT) :
            lv_color_mix(Ui_ThemeTone(UI_TONE_MUTED), background, LV_OPA_50);
        DrawMusicMode(ctx, x, y - 2, control->glyph, color);
        if (active) {
            fill.bg_color = color;
            fill.radius = LV_RADIUS_CIRCLE;
            lv_area_t dot = { x - 2, y + 11, x + 2, y + 15 };
            lv_draw_rect(ctx, &fill, &dot);
        }
    }
    else if (control->glyph == TRANSPORT_PLAY) {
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
    else if (control->glyph == TRANSPORT_PREVIOUS || control->glyph == TRANSPORT_NEXT) {
        int direction = control->glyph == TRANSPORT_NEXT ? 1 : -1;
        lv_point_t points[3] = {{x - 9 * direction, y - 9}, {x + 3 * direction, y}, {x - 9 * direction, y + 9}};
        lv_draw_triangle(ctx, &fill, points);
        int bar_x = x + 7 * direction;
        fill.radius = 1;
        lv_area_t bar = {bar_x - 2, y - 9, bar_x + 2, y + 9};
        lv_draw_rect(ctx, &fill, &bar);
    }
    else {
        lv_area_t mark = {x - 9, y - 9, x + 9, y + 9};
        fill.radius = control->glyph == TRANSPORT_RECORD ? LV_RADIUS_CIRCLE : 2;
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
    if (glyph == TRANSPORT_STOP || glyph == TRANSPORT_PAUSE)
        lv_obj_add_state(control->button, LV_STATE_CHECKED);
    else
        lv_obj_clear_state(control->button, LV_STATE_CHECKED);
    lv_obj_invalidate(control->button);
}


/* Полоса скрывает внешнюю часть соседних цифр и сохраняет ярким выбранное время. */
static void TimeWheelFade(lv_event_t *event)
{
    lv_area_t bounds;
    lv_obj_get_coords(lv_event_get_target(event), &bounds);
    lv_draw_ctx_t *context = lv_event_get_draw_ctx(event);
    lv_draw_rect_dsc_t fade;
    lv_draw_rect_dsc_init(&fade);
    fade.bg_color = Ui_ThemeTone(UI_TONE_SCREEN);
    enum { SOLID_ROWS = 13, FADE_ROWS = 19 };
    for (int dy = 0; dy < SOLID_ROWS + FADE_ROWS; ++dy) {
        fade.bg_opa = LV_MIN(255, (SOLID_ROWS + FADE_ROWS - dy) * 255 / FADE_ROWS);
        lv_area_t top = {bounds.x1 + 8, bounds.y1 + dy, bounds.x2 - 8, bounds.y1 + dy};
        lv_area_t bottom = {bounds.x1 + 8, bounds.y2 - dy, bounds.x2 - 8, bounds.y2 - dy};
        lv_draw_rect(context, &fade, &top);
        lv_draw_rect(context, &fade, &bottom);
    }
}

lv_obj_t *Ui_TimeWheel(lv_obj_t *viewport, unsigned count, Label_t *value)
{
    char options[181 * 4]; // До трех цифр и перевод строки по значению
    unsigned used = 0;
    for (unsigned index = 0; index < count; ++index)
        used += snprintf(options + used, sizeof(options) - used, "%s%02u", index ? "\n" : "", index);
    lv_obj_t *wheel = lv_roller_create(viewport);
    lv_roller_set_options(wheel, options, LV_ROLLER_MODE_NORMAL);
    lv_obj_set_style_bg_opa(wheel, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_border_width(wheel, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_all(wheel, 0, LV_PART_MAIN);
    lv_obj_set_style_bg_opa(wheel, LV_OPA_TRANSP, LV_PART_SELECTED);
    lv_obj_set_style_text_opa(wheel, LV_OPA_TRANSP, LV_PART_SELECTED);
    lv_obj_set_style_text_font(wheel, &petbox_font, LV_PART_MAIN);
    lv_obj_set_style_text_font(wheel, &petbox_font, LV_PART_SELECTED);
    lv_obj_set_style_text_line_space(wheel, 12, LV_PART_MAIN);
    lv_obj_set_style_text_line_space(wheel, 12, LV_PART_SELECTED);
    Ui_ThemeStyle(wheel, UI_TONE_MUTED, LV_PART_MAIN);
    lv_obj_update_layout(viewport);
    int width = lv_obj_get_width(viewport);
    lv_obj_set_size(wheel, width, lv_obj_get_height(viewport) + 10);
    lv_obj_center(wheel);
    lv_obj_add_event_cb(viewport, TimeWheelFade, LV_EVENT_DRAW_POST_END, NULL);

    value->object = lv_label_create(viewport);
    lv_obj_clear_flag(value->object, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_text_font(value->object, &lv_font_montserrat_48, 0);
    lv_obj_set_width(value->object, width);
    lv_obj_set_style_text_align(value->object, LV_TEXT_ALIGN_CENTER, 0);
    Ui_ThemeStyle(value->object, UI_TONE_TEXT, LV_PART_MAIN);
    lv_obj_center(value->object);
    return wheel;
}


#include "menu_icons.inc"

lv_obj_t *Ui_MenuIcon(lv_obj_t *parent, UiMenuIcon_t icon, lv_color_t color)
{
    static const lv_img_dsc_t *const images[] = {
        &kitten, &speaker, &wifi, &device_icon, &mic_icon, &heart_icon, &hug_icon, &flower_icon
    }; // Маска по номеру UiMenuIcon_t
    lv_obj_t *object = lv_img_create(parent);
    lv_img_set_src(object, images[icon]);
    lv_obj_set_style_img_recolor(object, color, 0);
    lv_obj_set_style_img_recolor_opa(object, LV_OPA_COVER, 0);
    lv_obj_clear_flag(object, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_center(object);
    return object;
}
