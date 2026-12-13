#include "clock_face.h"

#include <stdio.h>
#include <string.h>

#include "network/weather_screen.h"
#include "network/weather_service.h"
#include "widgets.h"

LV_FONT_DECLARE(lv_font_montserrat_48);
LV_FONT_DECLARE(petbox_font);
LV_FONT_DECLARE(petbox_ui_temperature_font);

#include "clock_digits.inc"

enum { CENTER = 180, RIM = 168, WEATHER_Y = 214,
    WEATHER_ICON_WIDTH = 36, WEATHER_ICON_HEIGHT = 35, WEATHER_ICON_SCALE = 43, WEATHER_GAP = 3,
    COMPACT_WEATHER_Y = 207, COMPACT_ICON_WIDTH = 60, COMPACT_ICON_HEIGHT = 57, COMPACT_ICON_SCALE = 70,
    COMPACT_TIME_Y = 145, COMPACT_TIME_WEATHER_Y = 136, COMPACT_DIGIT_SCALE = 125,
    DETAIL_TEXT_SCALE = 170, COMPACT_TEXT_SCALE = 175, FOCUS_TEXT_SCALE = 40,
    FOCUS_ICON_WIDTH = 100, FOCUS_ICON_HEIGHT = 100, FOCUS_ICON_Y = 100, FOCUS_ICON_SCALE = 135,
    FOCUS_TEMP_WIDTH = 140, FOCUS_TEMP_Y = 123, FOCUS_TIME_Y = 59, FOCUS_ICON_X = 121, FOCUS_TEMP_X = 218 };
enum { SLIDE_HALF_MS = 210, SLIDE_SHIFT_PX = 12 };
static int shown_minute = -1, shown_second = -1;
static lv_obj_t *sleep_backdrop; // Фон часов поверх лица
static lv_obj_t *sleep_content; // Область времени и погоды
static int sleep_minute = -1; // Минуты от полуночи, -1 при неизвестном времени
static int sleep_weather_code = -1; // Код погодных условий, -1 без прогноза
static int sleep_temperature; // Текущая температура, целые градусы Цельсия
static int shown_weather_code = -1, shown_temperature;
static bool shown_text_font, shown_weather, shown_focus, shown_compact;
static ClockAnimation_t shown_animation;
static int morph_tenths; // Последняя текущая температура, десятые доли градуса
static Label_t weather_temperature;
static lv_obj_t *weather_icon;
static lv_font_t weather_numbers;
static int slide_ms; // Положение между видами, мс
static int64_t slide_tick_ms = -1; // Последнее обновление перехода, мс
static int slide_shift; // Вертикальное смещение времени и погоды, пиксели
static lv_opa_t slide_opacity = LV_OPA_COVER;
static bool slide_target; // Целевой крупный вид погоды

void ClockFace_ResetTransition(void)
{
    slide_ms = 0;
    slide_tick_ms = -1;
    slide_target = false;
}

bool ClockFace_Animating(void)
{
    return slide_ms != (slide_target ? 2 * SLIDE_HALF_MS : 0);
}

lv_opa_t ClockFace_Opacity(void)
{
    return slide_opacity;
}

/* Порядок элементов и шрифты меняются в середине, когда предыдущий вид уже затух. */
static bool SlideStep(bool enabled, bool weather_focus, ClockAnimation_t animation, int64_t now_ms)
{
    if (!enabled)
        slide_ms = 0;
    else if (animation == CLOCK_ANIMATION_CUT)
        slide_ms = weather_focus ? 2 * SLIDE_HALF_MS : 0;
    else if (slide_target == weather_focus && slide_tick_ms >= 0 && now_ms > slide_tick_ms) {
        int elapsed_ms = (int)LV_MIN(now_ms - slide_tick_ms, 2 * SLIDE_HALF_MS);
        slide_ms = LV_CLAMP(0, slide_ms + (weather_focus ? elapsed_ms : -elapsed_ms), 2 * SLIDE_HALF_MS);
    }
    slide_tick_ms = now_ms;
    slide_target = enabled && weather_focus;
    bool focus = slide_ms == SLIDE_HALF_MS ? weather_focus : slide_ms > SLIDE_HALF_MS;
    int distance_ms = LV_ABS(slide_ms - SLIDE_HALF_MS);
    int fraction = 1000 * distance_ms / SLIDE_HALF_MS;
    int eased = fraction * fraction * (3000 - 2 * fraction) / 1000000;
    slide_opacity = (lv_opa_t)((LV_OPA_COVER * eased + 500) / 1000);
    int shift = (SLIDE_SHIFT_PX * (SLIDE_HALF_MS - distance_ms)) / SLIDE_HALF_MS;
    slide_shift = focus ? -shift : shift;
    return focus;
}

/* Готовая композиция смешивается с фоном один раз, включая пересечения штрихов. */
static void DrawSlideFade(lv_event_t *event)
{
    if (shown_animation != CLOCK_ANIMATION_FADE || slide_opacity == LV_OPA_COVER)
        return;
    lv_obj_t *overlay = lv_event_get_target(event);
    lv_area_t box;
    lv_obj_get_coords(overlay, &box);
    lv_draw_rect_dsc_t fade;
    lv_draw_rect_dsc_init(&fade);
    fade.bg_color = lv_obj_get_style_bg_color(lv_obj_get_parent(overlay), LV_PART_MAIN);
    fade.bg_opa = LV_OPA_COVER - slide_opacity;
    lv_draw_rect(lv_event_get_draw_ctx(event), &fade, &box);
}

typedef struct {
    const lv_font_t *source; // Исходный шрифт одного вида
    uint8_t *bitmap;        // Временный буфер одного глифа в 4 битах на пиксель
    int scale;              // Масштаб шрифта, проценты
} ScaledFont_t;

enum { GLYPH_BYTES = 3072 };

static int Scaled(int pixels, int scale)
{
    return (pixels * scale + (pixels < 0 ? -50 : 50)) / 100;
}

static bool ScaledGlyph(const lv_font_t *font, lv_font_glyph_dsc_t *glyph, uint32_t letter, uint32_t next)
{
    const ScaledFont_t *state = font->dsc;
    if (!lv_font_get_glyph_dsc(state->source, glyph, letter, next) || glyph->bpp != 4)
        return false;
    int scale = state->scale;
    glyph->adv_w = Scaled(glyph->adv_w, scale);
    glyph->ofs_x = Scaled(glyph->ofs_x, scale);
    glyph->ofs_y = Scaled(glyph->ofs_y, scale);
    glyph->box_w = Scaled(glyph->box_w, scale);
    glyph->box_h = Scaled(glyph->box_h, scale);
    return glyph->box_w * glyph->box_h <= 2 * GLYPH_BYTES;
}

static unsigned GlyphPixel(const uint8_t *bitmap, unsigned width, unsigned x, unsigned y)
{
    unsigned index = y * width + x;
    return (bitmap[index / 2] >> (index % 2 ? 0 : 4)) & 15;
}

/* Центр крайнего пикселя при увеличении остаётся в пределах исходного глифа. */
static unsigned GlyphCoordinate(unsigned index, unsigned size, unsigned source)
{
    int coordinate = ((2 * (int)index + 1) * (int)source - (int)size) * 128 / (int)size;
    return LV_CLAMP(0, coordinate, ((int)source - 1) * 256);
}

/* Выборка исходного сглаженного глифа сохраняет форму при изменении размера. */
static const uint8_t *ScaledBitmap(const lv_font_t *font, uint32_t letter)
{
    const ScaledFont_t *state = font->dsc;
    lv_font_glyph_dsc_t glyph;
    if (!lv_font_get_glyph_dsc(state->source, &glyph, letter, 0))
        return NULL;
    const uint8_t *bitmap = lv_font_get_glyph_bitmap(glyph.resolved_font, letter);
    unsigned width = Scaled(glyph.box_w, state->scale);
    unsigned height = Scaled(glyph.box_h, state->scale);
    if (!bitmap || !width || !height || width * height > 2 * GLYPH_BYTES)
        return NULL;
    for (unsigned y = 0; y < height; ++y) {
        unsigned peak_y = GlyphCoordinate(y, height, glyph.box_h);
        unsigned y0 = peak_y / 256, y1 = LV_MIN(y0 + 1, glyph.box_h - 1u);
        unsigned dy = peak_y % 256;
        for (unsigned x = 0; x < width; ++x) {
            unsigned peak_x = GlyphCoordinate(x, width, glyph.box_w);
            unsigned x0 = peak_x / 256, x1 = LV_MIN(x0 + 1, glyph.box_w - 1u);
            unsigned dx = peak_x % 256;
            unsigned top = GlyphPixel(bitmap, glyph.box_w, x0, y0) * (256 - dx) +
                GlyphPixel(bitmap, glyph.box_w, x1, y0) * dx;
            unsigned bottom = GlyphPixel(bitmap, glyph.box_w, x0, y1) * (256 - dx) +
                GlyphPixel(bitmap, glyph.box_w, x1, y1) * dx;
            unsigned pixel = (top * (256 - dy) + bottom * dy + 32768) / 65536;
            unsigned index = y * width + x;
            if (index % 2)
                state->bitmap[index / 2] |= pixel;
            else
                state->bitmap[index / 2] = pixel << 4;
        }
    }
    return state->bitmap;
}

static void DrawText(lv_draw_ctx_t *ctx, int x, int y, const lv_font_t *font, const char *text, int scale, lv_color_t color)
{
    ScaledFont_t data = {.source = font, .scale = scale};
    lv_font_t scaled = {
        .get_glyph_dsc = ScaledGlyph, .get_glyph_bitmap = ScaledBitmap, .dsc = &data,
        .line_height = Scaled(font->line_height, scale), .base_line = Scaled(font->base_line, scale),
    };
    if (scale != 100)
        font = &scaled;
    int width = lv_txt_get_width(text, strlen(text), font, 0, LV_TEXT_FLAG_NONE);
    lv_area_t box = {x - width / 2, y - font->line_height / 2,
        x - width / 2 + width, y + font->line_height / 2};
    lv_area_t visible;
    if (!_lv_area_intersect(&visible, &box, ctx->clip_area))
        return;
    if (scale != 100) {
        data.bitmap = lv_mem_buf_get(GLYPH_BYTES);
        if (!data.bitmap)
            return;
    }
    lv_draw_label_dsc_t label;
    lv_draw_label_dsc_init(&label);
    label.font = font;
    label.color = color;
    lv_draw_label(ctx, &label, &box, text, NULL);
    if (data.bitmap)
        lv_mem_buf_release(data.bitmap);
}

/* Время занимает широкую хорду, краткая погода выровнена по центру под ним. */
static void DrawSleep(lv_event_t *event)
{
    lv_draw_ctx_t *context = lv_event_get_draw_ctx(event);
    lv_area_t box;
    lv_obj_get_coords(lv_event_get_target(event), &box);
    int x = (box.x1 + box.x2 + 1) / 2;
    int y = box.y1 + (sleep_weather_code < 0 ? 82 : 50);
    char time[16] = "--:--"; // Местное время по позиции знака
    if (sleep_minute >= 0)
        snprintf(time, sizeof(time), "%02d:%02d", sleep_minute / 60, sleep_minute % 60);
    DrawText(context, x, y, sleep_minute >= 0 ? &clock_large_font : &lv_font_montserrat_48,
        time, 155, lv_color_white());
    if (sleep_weather_code < 0)
        return;

    char temperature[16]; // Округленная температура по позиции байта UTF-8
    snprintf(temperature, sizeof(temperature), "%s%u°", sleep_temperature < 0 ? "−" : "",
        (unsigned)LV_ABS(sleep_temperature));
    int width = lv_txt_get_width(temperature, strlen(temperature), &petbox_ui_temperature_font, 0, LV_TEXT_FLAG_NONE);
    int left = x - (64 + width) / 2;
    y = box.y1 + 127;
    WeatherScreen_DrawIconOnBlack(context, (lv_point_t){left + 26, y}, (unsigned)sleep_weather_code, 78);
    DrawText(context, left + 64 + width / 2, y, &petbox_ui_temperature_font, temperature, 100, lv_color_white());
}

void ClockFace_BuildSleep(lv_obj_t *screen)
{
    sleep_backdrop = lv_obj_create(screen);
    lv_obj_remove_style_all(sleep_backdrop);
    lv_obj_set_size(sleep_backdrop, lv_pct(100), lv_pct(100));
    lv_obj_center(sleep_backdrop);
    lv_obj_set_style_bg_color(sleep_backdrop, lv_color_black(), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(sleep_backdrop, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_clear_flag(sleep_backdrop, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(sleep_backdrop, LV_OBJ_FLAG_HIDDEN);

    sleep_content = lv_obj_create(sleep_backdrop);
    lv_obj_remove_style_all(sleep_content);
    lv_obj_clear_flag(sleep_content, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(sleep_content, 300, 180);
    lv_obj_center(sleep_content);
    lv_obj_add_event_cb(sleep_content, DrawSleep, LV_EVENT_DRAW_MAIN_END, NULL);
}

void ClockFace_ShowSleep(bool visible, const struct tm *date, bool valid)
{
    if (!visible) {
        lv_obj_add_flag(sleep_backdrop, LV_OBJ_FLAG_HIDDEN);
        return;
    }

    WeatherStatus_t status;
    Weather_Status(&status);
    int minute = valid ? date->tm_hour * 60 + date->tm_min : -1;
    int code = status.available ? (int)status.forecast.code : -1;
    int tenths = status.forecast.current_deci_c;
    int temperature = (tenths + (tenths < 0 ? -5 : 5)) / 10;
    if (sleep_minute != minute || sleep_weather_code != code || sleep_temperature != temperature) {
        sleep_minute = minute;
        sleep_weather_code = code;
        sleep_temperature = temperature;
        lv_obj_invalidate(sleep_content);
    }
    lv_obj_clear_flag(sleep_backdrop, LV_OBJ_FLAG_HIDDEN);
}

static int Ease(int fraction)
{
    return fraction * fraction * (3000 - 2 * fraction) / 1000000;
}

static int Between(int from, int to, int fraction)
{
    return from + (to - from) * fraction / 1000;
}

/* Малое время сохраняет выбранный шрифт и геометрию сегментов во всех переходах. */
static void DrawTime(lv_draw_ctx_t *ctx, const lv_area_t *box, int progress, int shift)
{
    if (shown_minute < 0)
        return;
    int x = box->x1 + CENTER;
    int top_y = shown_compact ? (shown_weather ? COMPACT_TIME_WEATHER_Y : COMPACT_TIME_Y) :
        CENTER - (shown_weather ? 24 : 0);
    int time_y = box->y1 + Between(top_y, FOCUS_TIME_Y, progress) + shift;
    if (shown_text_font) {
        char text[16];
        snprintf(text, sizeof(text), "%02d:%02d", shown_minute / 60, shown_minute % 60);
        int full_scale = shown_compact ? COMPACT_TEXT_SCALE : DETAIL_TEXT_SCALE;
        DrawText(ctx, x, time_y, shown_compact ? &clock_large_font : &lv_font_montserrat_48,
            text, Between(full_scale, FOCUS_TEXT_SCALE, progress), Ui_ThemeTone(UI_TONE_TEXT));
    }
    else {
        int scale = Between(shown_compact ? COMPACT_DIGIT_SCALE : 100, 27, progress);
        Ui_DigitalTimeScaled(ctx, x, time_y - Scaled(37, scale),
            shown_minute / 60, shown_minute % 60, scale);
    }
}

/* Значок и температура меняют место через точку. */
static void DrawMorph(lv_draw_ctx_t *ctx, const lv_area_t *box)
{
    int phase = 1000 * slide_ms / (2 * SLIDE_HALF_MS);
    int x = box->x1 + CENTER;
    DrawTime(ctx, box, Ease(phase), 0);
    if (!shown_weather) {
        if (shown_focus)
            DrawText(ctx, x, box->y1 + FOCUS_TEMP_Y, &petbox_font, "Нет прогноза", 100, Ui_ThemeTone(UI_TONE_MUTED));
        return;
    }

    int fraction = Ease(LV_ABS(2 * phase - 1000)) / 10;
    if (fraction < 10)
        return;
    bool focus = phase >= 500;
    int width = shown_compact ? COMPACT_ICON_WIDTH : WEATHER_ICON_WIDTH;
    int center_y = shown_compact ? COMPACT_WEATHER_Y : WEATHER_Y;
    int small_scale = shown_compact ? COMPACT_ICON_SCALE : WEATHER_ICON_SCALE;
    char small[16], detailed[20];
    int tenths = morph_tenths;
    unsigned magnitude = tenths < 0 ? -tenths : tenths;
    snprintf(small, sizeof(small), "%d\xc2\xb0", (tenths + (tenths < 0 ? -5 : 5)) / 10);
    snprintf(detailed, sizeof(detailed), "%s%u\xc2\xb0", tenths < 0 ? "-" : "", (magnitude + 5) / 10);
    int text_width = lv_txt_get_width(small, strlen(small), &weather_numbers, 0, LV_TEXT_FLAG_NONE);
    int small_x = x - (WEATHER_GAP + text_width) / 2;
    int icon_x = focus ? box->x1 + FOCUS_ICON_X : small_x;
    int icon_y = box->y1 + (focus ? FOCUS_ICON_Y + 51 : center_y + 24 * phase / 500);
    int scale = Scaled(focus ? FOCUS_ICON_SCALE : small_scale, fraction);
    if (scale >= 10)
        WeatherScreen_DrawIcon(ctx, (lv_point_t){icon_x, icon_y}, shown_weather_code, scale);
    int caption_x = focus ? box->x1 + FOCUS_TEMP_X : icon_x + Scaled((width + text_width) / 2 + WEATHER_GAP, fraction);
    int caption_y = focus ? icon_y + Scaled(FOCUS_TEMP_Y + 26 - (FOCUS_ICON_Y + 51), fraction) : icon_y;
    DrawText(ctx, caption_x, caption_y, focus ? &lv_font_montserrat_48 : &weather_numbers,
        focus ? detailed : small, fraction, Ui_ThemeTone(UI_TONE_TEXT));
}

/* Отсчет по часовой стрелке от верхней метки */
static lv_point_t DialPoint(lv_point_t center, int second, int radius)
{
    int angle = second * 6;
    return (lv_point_t){ center.x + lv_trigo_sin(angle) * radius / 32768,
        center.y - lv_trigo_cos(angle) * radius / 32768 };
}

/* Штрихи и цифры рисуются в координатах экрана с учетом анимации перехода */
static void DrawDial(lv_event_t *event)
{
    lv_area_t box;
    lv_obj_get_coords(lv_event_get_target(event), &box);
    bool morph = shown_animation == CLOCK_ANIMATION_MORPH;
    if (!morph && slide_opacity == LV_OPA_TRANSP)
        return;
    lv_point_t center = { box.x1 + CENTER, box.y1 + CENTER };
    lv_draw_ctx_t *ctx = lv_event_get_draw_ctx(event);
    lv_draw_line_dsc_t pen;
    lv_draw_line_dsc_init(&pen);
    pen.round_start = pen.round_end = 1;
    int marks = !shown_focus && lv_obj_has_state(lv_event_get_target(event), LV_STATE_USER_1) ? 60 : 0;
    for (int tick = 0; tick < marks; ++tick) {
        bool major = tick % 5 == 0;
        bool active = tick == shown_second;
        lv_point_t from = DialPoint(center, tick, RIM - (active ? 16 : major ? 11 : 4));
        lv_point_t to = DialPoint(center, tick, RIM);
        pen.width = active ? 5 : major ? 4 : 2;
        pen.color = Ui_ThemeTone(active ? UI_TONE_ACCENT : tick < shown_second ? UI_TONE_TEXT : UI_TONE_LINE);
        if (morph && slide_opacity != LV_OPA_COVER)
            pen.color = lv_color_mix(pen.color, Ui_ThemeTone(UI_TONE_SCREEN), slide_opacity);
        lv_draw_line(ctx, &pen, &from, &to);
    }
    if (morph)
        DrawMorph(ctx, &box);
    else if (shown_focus || shown_text_font)
        DrawTime(ctx, &box, shown_focus ? 1000 : 0, slide_shift);
    else if (shown_minute >= 0 && !shown_text_font) {
        int scale = shown_compact ? COMPACT_DIGIT_SCALE : 100;
        int top = shown_compact ? box.y1 + (shown_weather ? COMPACT_TIME_WEATHER_Y : COMPACT_TIME_Y) - 46 :
            center.y - (shown_weather ? 60 : 43);
        Ui_DigitalTimeScaled(ctx, center.x, top + slide_shift, shown_minute / 60, shown_minute % 60, scale);
    }
}

static void DrawWeatherIcon(lv_event_t *event)
{
    if (shown_weather_code < 0 || slide_opacity == LV_OPA_TRANSP)
        return;
    lv_area_t box;
    lv_obj_get_coords(lv_event_get_target(event), &box);
    int center_y = shown_focus ? 51 : (shown_compact ? COMPACT_ICON_HEIGHT : WEATHER_ICON_HEIGHT) / 2;
    lv_point_t center = {(box.x1 + box.x2 + 1) / 2, box.y1 + center_y};
    WeatherScreen_DrawIcon(lv_event_get_draw_ctx(event), center, (unsigned)shown_weather_code,
        shown_focus ? FOCUS_ICON_SCALE : shown_compact ? COMPACT_ICON_SCALE : WEATHER_ICON_SCALE);
}

static void UpdateWeather(const WeatherStatus_t *status, bool focus, bool compact, bool slide_changed)
{
    if (!status->available) {
        lv_obj_add_flag(weather_icon, LV_OBJ_FLAG_HIDDEN);
        if (focus && (shown_weather || !shown_focus || shown_animation == CLOCK_ANIMATION_MORPH || slide_changed)) {
            Ui_Text(&weather_temperature, "Нет прогноза");
            lv_obj_set_style_text_font(weather_temperature.object, &petbox_font, 0);
            lv_obj_set_width(weather_temperature.object, FOCUS_TEMP_WIDTH);
            lv_obj_set_x(weather_temperature.object, CENTER - FOCUS_TEMP_WIDTH / 2);
            lv_obj_set_y(weather_temperature.object, FOCUS_TEMP_Y - slide_shift);
            lv_obj_clear_flag(weather_temperature.object, LV_OBJ_FLAG_HIDDEN);
        }
        else if (!focus)
            lv_obj_add_flag(weather_temperature.object, LV_OBJ_FLAG_HIDDEN);
        return;
    }

    int tenths = status->forecast.current_deci_c;
    int displayed = focus ? tenths : (tenths + (tenths < 0 ? -5 : 5)) / 10;
    bool layout_changed = !shown_weather || shown_focus != focus || shown_compact != compact ||
        shown_animation == CLOCK_ANIMATION_MORPH;
    int width = compact ? COMPACT_ICON_WIDTH : WEATHER_ICON_WIDTH;
    int height = compact ? COMPACT_ICON_HEIGHT : WEATHER_ICON_HEIGHT;
    int center_y = compact ? COMPACT_WEATHER_Y : WEATHER_Y;
    if (layout_changed) {
        lv_obj_set_size(weather_icon, focus ? FOCUS_ICON_WIDTH : width, focus ? FOCUS_ICON_HEIGHT : height);
        lv_obj_set_style_text_font(weather_temperature.object, focus ? &lv_font_montserrat_48 : &weather_numbers, 0);
    }
    if (layout_changed || slide_changed) {
        lv_obj_set_y(weather_icon, (focus ? FOCUS_ICON_Y : center_y - height / 2) - slide_shift);
        lv_obj_set_y(weather_temperature.object, (focus ? FOCUS_TEMP_Y : center_y - 13) - slide_shift);
    }

    if (layout_changed || displayed != shown_temperature) {
        shown_temperature = displayed;
        if (focus) {
            unsigned magnitude = tenths < 0 ? -tenths : tenths;
            Ui_Text(&weather_temperature, "%s%u\xc2\xb0", tenths < 0 ? "-" : "", (magnitude + 5) / 10);
            lv_obj_set_x(weather_icon, FOCUS_ICON_X - FOCUS_ICON_WIDTH / 2);
            lv_obj_set_width(weather_temperature.object, FOCUS_TEMP_WIDTH);
            lv_obj_set_x(weather_temperature.object, FOCUS_TEMP_X - FOCUS_TEMP_WIDTH / 2);
        }
        else {
            Ui_Text(&weather_temperature, "%d\xc2\xb0", displayed);
            int text_width = lv_txt_get_width(weather_temperature.text, strlen(weather_temperature.text),
                &weather_numbers, 0, LV_TEXT_FLAG_NONE);
            int group_left = CENTER - (width + WEATHER_GAP + text_width) / 2;
            lv_obj_set_x(weather_icon, group_left);
            lv_obj_set_width(weather_temperature.object, text_width);
            lv_obj_set_x(weather_temperature.object, group_left + width + WEATHER_GAP);
        }
    }
    if (shown_weather_code != (int)status->forecast.code) {
        shown_weather_code = status->forecast.code;
        lv_obj_invalidate(weather_icon);
    }
    if (layout_changed) {
        lv_obj_clear_flag(weather_icon, LV_OBJ_FLAG_HIDDEN);
        lv_obj_clear_flag(weather_temperature.object, LV_OBJ_FLAG_HIDDEN);
    }
}

void ClockFace_Build(lv_obj_t *screen)
{
    lv_obj_add_event_cb(screen, DrawDial, LV_EVENT_DRAW_MAIN_END, NULL);

    weather_numbers = petbox_font;
    weather_numbers.fallback = &lv_font_montserrat_14;
    weather_temperature.object = Ui_Label(screen, WEATHER_Y, LV_SIZE_CONTENT, "");
    lv_obj_set_style_text_font(weather_temperature.object, &weather_numbers, 0);
    lv_obj_align(weather_temperature.object, LV_ALIGN_TOP_LEFT, 0, WEATHER_Y - 13);
    lv_obj_add_flag(weather_temperature.object, LV_OBJ_FLAG_HIDDEN);

    weather_icon = lv_obj_create(screen);
    lv_obj_remove_style_all(weather_icon);
    lv_obj_set_size(weather_icon, WEATHER_ICON_WIDTH, WEATHER_ICON_HEIGHT);
    lv_obj_set_y(weather_icon, WEATHER_Y - WEATHER_ICON_HEIGHT / 2);
    lv_obj_clear_flag(weather_icon, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(weather_icon, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_event_cb(weather_icon, DrawWeatherIcon, LV_EVENT_DRAW_MAIN_END, NULL);

    /* Соседние кнопки и подписи экрана создаются над затуханием циферблата. */
    lv_obj_t *slide_fade = lv_obj_create(screen);
    lv_obj_remove_style_all(slide_fade);
    lv_obj_set_size(slide_fade, lv_pct(100), lv_pct(100));
    lv_obj_center(slide_fade);
    lv_obj_clear_flag(slide_fade, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_event_cb(slide_fade, DrawSlideFade, LV_EVENT_DRAW_MAIN_END, NULL);
}

bool ClockFace_Update(lv_obj_t *screen, const struct tm *date, bool valid, bool text_font, bool show_weather,
    bool weather_focus, bool force_weather, ClockAnimation_t animation, int64_t now_ms)
{
    int minute = valid ? date->tm_hour * 60 + date->tm_min : -1;
    bool compact = !lv_obj_has_state(screen, LV_STATE_USER_1);
    WeatherStatus_t status = {0};
    if (show_weather)
        Weather_Status(&status);
    bool weather = status.available;
    lv_opa_t previous_opacity = slide_opacity;
    int previous_shift = slide_shift;
    int previous_slide = slide_ms;
    bool focus = SlideStep((valid && weather) || force_weather, weather_focus, animation, now_ms);
    bool slide_changed = previous_opacity != slide_opacity || previous_shift != slide_shift;
    bool morph = animation == CLOCK_ANIMATION_MORPH;
    bool weather_changed = shown_weather_code != (int)status.forecast.code || morph_tenths != status.forecast.current_deci_c;
    if (morph) {
        lv_obj_add_flag(weather_icon, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(weather_temperature.object, LV_OBJ_FLAG_HIDDEN);
        shown_weather_code = status.forecast.code;
        morph_tenths = status.forecast.current_deci_c;
        slide_changed |= previous_slide != slide_ms || (weather && weather_changed);
    }
    else
        UpdateWeather(&status, focus, compact, slide_changed);
    int second = valid && !focus && !compact ? date->tm_sec : -1;
    bool arrangement_changed = shown_text_font != text_font || shown_weather != weather || shown_focus != focus ||
        shown_compact != compact || shown_animation != animation;
    if (!arrangement_changed && !slide_changed && shown_minute == minute && shown_second == second)
        return focus;

    /* За обычную секунду обновляются лишь две соседние метки */
    if (!arrangement_changed && !slide_changed && minute == shown_minute && shown_second >= 0 && second == shown_second + 1) {
        lv_area_t box;
        lv_obj_get_coords(screen, &box);
        lv_point_t center = { box.x1 + CENTER, box.y1 + CENTER };
        for (int tick = shown_second; tick <= second; ++tick) {
            lv_point_t middle = DialPoint(center, tick, RIM - 8);
            lv_area_t mark = { middle.x - 13, middle.y - 13, middle.x + 13, middle.y + 13 };
            lv_obj_invalidate_area(screen, &mark);
        }
    }
    else
        lv_obj_invalidate(screen);
    shown_minute = minute;
    shown_second = second;
    shown_text_font = text_font;
    shown_weather = weather;
    shown_focus = focus;
    shown_compact = compact;
    shown_animation = animation;
    return focus;
}
