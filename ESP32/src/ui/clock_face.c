#include "clock_face.h"

#include <string.h>

#include "network/weather_screen.h"
#include "network/weather_service.h"
#include "widgets.h"

LV_FONT_DECLARE(lv_font_montserrat_48);
LV_FONT_DECLARE(petbox_font);

#include "clock_digits.inc"

enum { CENTER = 180, RIM = 168, AMBER = 0xffba70, TICK_DIM = 0x42616a, WEATHER_Y = 214,
    WEATHER_ICON_WIDTH = 36, WEATHER_ICON_HEIGHT = 35, WEATHER_ICON_SCALE = 43, WEATHER_GAP = 3,
    COMPACT_WEATHER_Y = 224, COMPACT_ICON_WIDTH = 60, COMPACT_ICON_HEIGHT = 57, COMPACT_ICON_SCALE = 70,
    COMPACT_TIME_Y = 160, COMPACT_TIME_WEATHER_Y = 149, COMPACT_DIGIT_SCALE = 125,
    TIME_TEXT_WIDTH = 200,
    FOCUS_ICON_WIDTH = 164, FOCUS_ICON_HEIGHT = 115, FOCUS_ICON_Y = 61, FOCUS_ICON_SCALE = 150,
    FOCUS_TEMP_WIDTH = 260, FOCUS_TEMP_Y = 174, FOCUS_TIME_Y = 261 };
static int shown_minute = -1, shown_second = -1;
static int shown_weather_code = -1, shown_temperature;
static bool shown_text_font, shown_weather, shown_focus, shown_compact;
static Label_t text_time, weather_temperature;
static lv_obj_t *weather_icon;
static lv_font_t weather_numbers;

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
    if (shown_focus)
        return;
    lv_point_t center = { box.x1 + CENTER, box.y1 + CENTER };
    lv_draw_ctx_t *ctx = lv_event_get_draw_ctx(event);
    lv_draw_line_dsc_t pen;
    lv_draw_line_dsc_init(&pen);
    pen.round_start = pen.round_end = 1;
    int marks = lv_obj_has_state(lv_event_get_target(event), LV_STATE_USER_1) ? 60 : 0;
    for (int tick = 0; tick < marks; ++tick) {
        bool major = tick % 5 == 0;
        bool active = tick == shown_second;
        lv_point_t from = DialPoint(center, tick, RIM - (active ? 16 : major ? 11 : 4));
        lv_point_t to = DialPoint(center, tick, RIM);
        pen.width = active ? 5 : major ? 4 : 2;
        pen.color = lv_color_hex(active ? AMBER : tick < shown_second ? MINT : TICK_DIM);
        lv_draw_line(ctx, &pen, &from, &to);
    }
    if (shown_minute < 0 || shown_text_font)
        return;

    int scale = shown_compact ? COMPACT_DIGIT_SCALE : 100;
    int top = shown_compact ? box.y1 + (shown_weather ? COMPACT_TIME_WEATHER_Y : COMPACT_TIME_Y) - 46 :
        center.y - (shown_weather ? 60 : 43);
    Ui_DigitalTimeScaled(ctx, center.x, top, shown_minute / 60, shown_minute % 60, AMBER, scale);
}

static void DrawWeatherIcon(lv_event_t *event)
{
    if (shown_weather_code < 0)
        return;
    lv_area_t box;
    lv_obj_get_coords(lv_event_get_target(event), &box);
    int center_y = shown_focus ? 51 : (shown_compact ? COMPACT_ICON_HEIGHT : WEATHER_ICON_HEIGHT) / 2;
    lv_point_t center = {(box.x1 + box.x2 + 1) / 2, box.y1 + center_y};
    WeatherScreen_DrawIcon(lv_event_get_draw_ctx(event), center, (unsigned)shown_weather_code,
        shown_focus ? FOCUS_ICON_SCALE : shown_compact ? COMPACT_ICON_SCALE : WEATHER_ICON_SCALE);
}

static bool UpdateWeather(bool enabled, bool focus, bool compact)
{
    WeatherStatus_t status = {0};
    if (enabled)
        Weather_Status(&status);
    if (!status.available) {
        if (shown_weather) {
            lv_obj_add_flag(weather_temperature.object, LV_OBJ_FLAG_HIDDEN);
            lv_obj_add_flag(weather_icon, LV_OBJ_FLAG_HIDDEN);
        }
        return false;
    }

    int tenths = status.forecast.current_deci_c;
    int displayed = focus ? tenths : (tenths + (tenths < 0 ? -5 : 5)) / 10;
    bool layout_changed = !shown_weather || shown_focus != focus || shown_compact != compact;
    int width = compact ? COMPACT_ICON_WIDTH : WEATHER_ICON_WIDTH;
    int height = compact ? COMPACT_ICON_HEIGHT : WEATHER_ICON_HEIGHT;
    int center_y = compact ? COMPACT_WEATHER_Y : WEATHER_Y;
    if (layout_changed) {
        lv_obj_set_size(weather_icon, focus ? FOCUS_ICON_WIDTH : width, focus ? FOCUS_ICON_HEIGHT : height);
        lv_obj_set_y(weather_icon, focus ? FOCUS_ICON_Y : center_y - height / 2);
        lv_obj_set_y(weather_temperature.object, focus ? FOCUS_TEMP_Y : center_y - 13);
        lv_obj_set_style_text_font(weather_temperature.object, focus ? &lv_font_montserrat_48 : &weather_numbers, 0);
    }

    if (layout_changed || displayed != shown_temperature) {
        shown_temperature = displayed;
        if (focus) {
            unsigned magnitude = tenths < 0 ? -tenths : tenths;
            Ui_Text(&weather_temperature, "%s%u,%u \xc2\xb0" "C", tenths < 0 ? "-" : "",
                magnitude / 10, magnitude % 10);
            lv_obj_set_x(weather_icon, CENTER - FOCUS_ICON_WIDTH / 2);
            lv_obj_set_width(weather_temperature.object, FOCUS_TEMP_WIDTH);
            lv_obj_set_x(weather_temperature.object, CENTER - FOCUS_TEMP_WIDTH / 2);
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
    if (shown_weather_code != (int)status.forecast.code) {
        shown_weather_code = status.forecast.code;
        lv_obj_invalidate(weather_icon);
    }
    if (!shown_weather) {
        lv_obj_clear_flag(weather_icon, LV_OBJ_FLAG_HIDDEN);
        lv_obj_clear_flag(weather_temperature.object, LV_OBJ_FLAG_HIDDEN);
    }
    return true;
}

void ClockFace_Build(lv_obj_t *screen)
{
    lv_obj_add_event_cb(screen, DrawDial, LV_EVENT_DRAW_MAIN_END, NULL);

    text_time.object = Ui_Label(screen, CENTER, TIME_TEXT_WIDTH, "");
    lv_obj_set_style_text_font(text_time.object, &lv_font_montserrat_48, 0);
    lv_obj_add_flag(text_time.object, LV_OBJ_FLAG_HIDDEN);

    weather_numbers = petbox_font;
    weather_numbers.fallback = &lv_font_montserrat_14;
    weather_temperature.object = lv_label_create(screen);
    lv_obj_set_style_text_align(weather_temperature.object, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_font(weather_temperature.object, &weather_numbers, 0);
    lv_obj_set_style_text_color(weather_temperature.object, lv_color_hex(MINT), 0);
    lv_obj_set_y(weather_temperature.object, WEATHER_Y - 13);
    lv_obj_add_flag(weather_temperature.object, LV_OBJ_FLAG_HIDDEN);

    weather_icon = lv_obj_create(screen);
    lv_obj_remove_style_all(weather_icon);
    lv_obj_set_size(weather_icon, WEATHER_ICON_WIDTH, WEATHER_ICON_HEIGHT);
    lv_obj_set_y(weather_icon, WEATHER_Y - WEATHER_ICON_HEIGHT / 2);
    lv_obj_clear_flag(weather_icon, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(weather_icon, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_event_cb(weather_icon, DrawWeatherIcon, LV_EVENT_DRAW_MAIN_END, NULL);
}

bool ClockFace_Update(lv_obj_t *screen, const struct tm *date, bool valid, bool text_font, bool show_weather,
    bool weather_focus)
{
    int minute = valid ? date->tm_hour * 60 + date->tm_min : -1;
    bool compact = !lv_obj_has_state(screen, LV_STATE_USER_1);
    bool weather = UpdateWeather(show_weather, weather_focus && valid, compact);
    bool focus = weather_focus && valid && weather;
    int second = valid && !focus && !compact ? date->tm_sec : -1;
    bool arrangement_changed = shown_text_font != text_font || shown_weather != weather || shown_focus != focus ||
        shown_compact != compact;
    if (!arrangement_changed && shown_minute == minute && shown_second == second)
        return focus;

    bool text_was_visible = (shown_text_font || shown_focus) && shown_minute >= 0;
    if ((text_font || focus) && valid) {
        if (shown_minute != minute || !text_was_visible)
            Ui_Text(&text_time, "%02d:%02d", date->tm_hour, date->tm_min);
        if (arrangement_changed || !text_was_visible) {
            const lv_font_t *font = focus ? &petbox_font : compact ? &clock_large_font : &lv_font_montserrat_48;
            int center_y = focus ? FOCUS_TIME_Y : compact ? (weather ? COMPACT_TIME_WEATHER_Y : COMPACT_TIME_Y) :
                CENTER - (weather ? 17 : 0);
            lv_obj_set_style_text_font(text_time.object, font, 0);
            lv_obj_set_y(text_time.object, center_y - font->line_height / 2);
        }
        if (!text_was_visible)
            lv_obj_clear_flag(text_time.object, LV_OBJ_FLAG_HIDDEN);
    }
    else if (text_was_visible)
        lv_obj_add_flag(text_time.object, LV_OBJ_FLAG_HIDDEN);

    /* За обычную секунду обновляются лишь две соседние метки */
    if (!arrangement_changed && minute == shown_minute && shown_second >= 0 && second == shown_second + 1) {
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
    return focus;
}
