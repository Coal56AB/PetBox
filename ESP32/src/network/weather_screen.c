#include "weather_screen.h"

#include <stdio.h>
#include <stdlib.h>
#include <time.h>

#include "ui/widgets.h"
#include "weather_service.h"

LV_FONT_DECLARE(petbox_font);
LV_FONT_DECLARE(lv_font_montserrat_48);

enum { TAP_CDEG = 10, HOLD_CDEG = 100, REQUEST_ERROR_MS = 3000 };
typedef enum { SKY_HIDDEN, SKY_SUN, SKY_PARTLY, SKY_CLOUD, SKY_FOG, SKY_RAIN, SKY_SNOW, SKY_THUNDER } Sky_t;
typedef enum { WEATHER_UPDATE, WEATHER_LOCATION, WEATHER_SAVE_LOCATION } WeatherAction_t;
typedef enum { LATITUDE, LONGITUDE, COORDINATE_COUNT } Coordinate_t;
typedef enum { FORECAST_DETAILED, FORECAST_COMPACT, FORECAST_EMPTY } ForecastLayout_t;
typedef struct {
    lv_draw_ctx_t *context; // Контекст LVGL
    lv_point_t center;     // Центр в координатах кадра, пиксели
    int scale;             // Масштаб исходной геометрии, проценты
    bool on_black;         // Значок расположен на черном фоне сна
} WeatherGlyph_t;

static lv_obj_t *forecast_panel, *editor_panel, *icon, *refresh_button, *place_button, *source;
static Label_t temperature, daily_range, summary, editor_message;
static Label_t location_values[COORDINATE_COUNT]; // Текст по типу координаты
static lv_font_t weather_font;
static int shown_code = -1;
static int shown_layout = -1;
static bool editing, compact_forecast;
static const char *request_error;
static uint32_t request_error_at;    // Момент ошибки, отсчет LVGL, мс
static uint32_t pending_serial;      // Номер ожидаемой команды места
static int draft[COORDINATE_COUNT];   // Черновик по типу координаты, сотые доли градуса
static int pending[COORDINATE_COUNT]; // Сохраненный запрос по типу координаты, сотые доли градуса

/* Погодные коды объединяют близкие по виду условия */
static Sky_t WeatherIcon(unsigned code)
{
    if (code <= 1)
        return SKY_SUN;
    if (code == 2)
        return SKY_PARTLY;
    if (code == 3)
        return SKY_CLOUD;
    if (code == 45 || code == 48)
        return SKY_FOG;
    if ((code >= 51 && code <= 67) || (code >= 80 && code <= 82))
        return SKY_RAIN;
    if ((code >= 71 && code <= 77) || code == 85 || code == 86)
        return SKY_SNOW;
    if (code >= 95 && code <= 99)
        return SKY_THUNDER;
    return SKY_HIDDEN;
}

const char *WeatherScreen_Condition(unsigned code)
{
    switch (WeatherIcon(code)) {
    case SKY_SUN: return "Ясно";
    case SKY_PARTLY: return "Переменная облачность";
    case SKY_CLOUD: return "Пасмурно";
    case SKY_FOG: return "Туман";
    case SKY_RAIN: return "Дождь";
    case SKY_SNOW: return "Снег";
    case SKY_THUNDER: return "Гроза";
    default: return "";
    }
}

static lv_color_t GlyphColor(const WeatherGlyph_t *glyph, UiTone_t tone)
{
    lv_color_t color = Ui_ThemeTone(tone);
    return glyph->on_black ? Ui_ReadableColor(lv_color_to32(color), 0x000000, 4.5f) : color;
}

static void Shape(const WeatherGlyph_t *glyph, int x, int y, int width, int height, int radius, UiTone_t tone)
{
    lv_draw_rect_dsc_t fill;
    lv_draw_rect_dsc_init(&fill);
    fill.bg_color = GlyphColor(glyph, tone);
    fill.bg_opa = LV_OPA_COVER;
    fill.radius = radius == LV_RADIUS_CIRCLE ? radius : radius * glyph->scale / 100;
    int left = glyph->center.x + x * glyph->scale / 100;
    int top = glyph->center.y + y * glyph->scale / 100;
    lv_area_t box = {left, top, left + width * glyph->scale / 100 - 1, top + height * glyph->scale / 100 - 1};
    lv_draw_rect(glyph->context, &fill, &box);
}

static void Stroke(const WeatherGlyph_t *glyph, int x, int y, int to_x, int to_y, UiTone_t tone)
{
    lv_draw_line_dsc_t pen;
    lv_draw_line_dsc_init(&pen);
    pen.color = GlyphColor(glyph, tone);
    pen.width = (3 * glyph->scale + 50) / 100;
    pen.round_start = pen.round_end = 1;
    lv_point_t from = {glyph->center.x + x * glyph->scale / 100, glyph->center.y + y * glyph->scale / 100};
    lv_point_t to = {glyph->center.x + to_x * glyph->scale / 100, glyph->center.y + to_y * glyph->scale / 100};
    lv_draw_line(glyph->context, &pen, &from, &to);
}

static void DrawIcon(lv_draw_ctx_t *context, lv_point_t center, unsigned code, int scale, bool on_black)
{
    Sky_t sky = WeatherIcon(code);
    if (sky == SKY_HIDDEN)
        return;
    WeatherGlyph_t glyph = {context, center, scale, on_black};
    if (sky == SKY_SUN || sky == SKY_PARTLY) {
        int sun_x = sky == SKY_PARTLY ? -18 : 0;
        int sun_y = sky == SKY_PARTLY ? -7 : 0;
        Shape(&glyph, sun_x - 14, sun_y - 14, 29, 29, LV_RADIUS_CIRCLE, UI_TONE_ACCENT);
        for (int angle = 0; angle < 360; angle += 45) {
            int cos = lv_trigo_cos(angle), sin = lv_trigo_sin(angle);
            Stroke(&glyph, sun_x + cos * 20 / 32767, sun_y + sin * 20 / 32767,
                sun_x + cos * 25 / 32767, sun_y + sin * 25 / 32767, UI_TONE_ACCENT);
        }
        if (sky == SKY_SUN)
            return;
    }

    /* Туман остается приглушенным, осадки различаются формой штрихов. */
    UiTone_t cloud = sky == SKY_FOG ? UI_TONE_LINE : UI_TONE_MUTED;
    Shape(&glyph, -28, -2, 58, 21, 10, cloud);
    Shape(&glyph, -17, -13, 23, 23, LV_RADIUS_CIRCLE, cloud);
    Shape(&glyph, -3, -20, 32, 32, LV_RADIUS_CIRCLE, cloud);

    if (sky == SKY_FOG) {
        Stroke(&glyph, -25, 25, 24, 25, UI_TONE_MUTED);
        Stroke(&glyph, -18, 32, 17, 32, UI_TONE_MUTED);
    }
    else if (sky == SKY_RAIN || sky == SKY_SNOW) {
        for (int shift = -16; shift <= 16; shift += 16) {
            if (sky == SKY_RAIN)
                Stroke(&glyph, shift + 2, 24, shift - 3, 33, UI_TONE_ACCENT);
            else {
                Stroke(&glyph, shift - 3, 27, shift + 3, 27, UI_TONE_TEXT);
                Stroke(&glyph, shift, 24, shift, 30, UI_TONE_TEXT);
            }
        }
    }
    else if (sky == SKY_THUNDER) {
        Stroke(&glyph, 1, 20, -6, 29, UI_TONE_STATUS);
        Stroke(&glyph, -6, 29, 5, 29, UI_TONE_STATUS);
        Stroke(&glyph, 5, 29, -1, 36, UI_TONE_STATUS);
    }
}

void WeatherScreen_DrawIcon(lv_draw_ctx_t *context, lv_point_t center, unsigned code, int scale)
{
    DrawIcon(context, center, code, scale, false);
}

void WeatherScreen_DrawIconOnBlack(lv_draw_ctx_t *context, lv_point_t center, unsigned code, int scale)
{
    DrawIcon(context, center, code, scale, true);
}

static void DrawWeather(lv_event_t *event)
{
    if (shown_code < 0)
        return;
    lv_area_t box;
    lv_obj_get_coords(lv_event_get_target(event), &box);
    bool enlarged = shown_layout == FORECAST_COMPACT;
    lv_point_t center = {(box.x1 + box.x2 + 1) / 2, box.y1 + (enlarged ? 48 : 31)};
    WeatherScreen_DrawIcon(lv_event_get_draw_ctx(event), center, (unsigned)shown_code, enlarged ? 150 : 100);
}

void WeatherScreen_SetCompact(bool compact)
{
    compact_forecast = compact;
}

static void SetEditing(bool open)
{
    editing = open;
    if (open) {
        lv_obj_add_flag(forecast_panel, LV_OBJ_FLAG_HIDDEN);
        lv_obj_clear_flag(editor_panel, LV_OBJ_FLAG_HIDDEN);
    }
    else {
        lv_obj_add_flag(editor_panel, LV_OBJ_FLAG_HIDDEN);
        lv_obj_clear_flag(forecast_panel, LV_OBJ_FLAG_HIDDEN);
    }
    Ui_Text(&editor_message, "");
}

bool WeatherScreen_Editing(void)
{
    return editing;
}

bool WeatherScreen_Back(void)
{
    if (!editing)
        return false;
    SetEditing(false);
    WeatherScreen_Refresh();
    return true;
}

void WeatherScreen_Leave(void)
{
    if (editing)
        SetEditing(false);
    request_error = NULL;
}

/* Долгое нажатие ускоряет настройку в десять раз */
static void ChangeCoordinate(lv_event_t *event)
{
    int argument = (int)(intptr_t)lv_event_get_user_data(event);
    Coordinate_t axis = abs(argument) - 1;
    int step = lv_event_get_code(event) == LV_EVENT_SHORT_CLICKED ? TAP_CDEG : HOLD_CDEG;
    int limit = axis == LATITUDE ? WEATHER_LAT_LIMIT : WEATHER_LON_LIMIT;
    draft[axis] += argument > 0 ? step : -step;
    draft[axis] = LV_CLAMP(-limit, draft[axis], limit);
    Ui_Text(&editor_message, "");
    WeatherScreen_Refresh();
}

static void ClickWeather(lv_event_t *event)
{
    WeatherAction_t action = (WeatherAction_t)(uintptr_t)lv_event_get_user_data(event);
    switch (action) {
    case WEATHER_UPDATE:
        request_error = Weather_Refresh() ? NULL : "Попробуйте ещё раз";
        request_error_at = lv_tick_get();
        break;
    case WEATHER_LOCATION: {
        WeatherStatus_t status;
        Weather_Status(&status);
        draft[LATITUDE] = pending_serial ? pending[LATITUDE] : status.latitude_cdeg;
        draft[LONGITUDE] = pending_serial ? pending[LONGITUDE] : status.longitude_cdeg;
        SetEditing(true);
        break;
    }
    case WEATHER_SAVE_LOCATION:
        if (!Weather_SetLocation(draft[LATITUDE], draft[LONGITUDE], &pending_serial)) {
            Ui_Text(&editor_message, "Место не сохранено");
            return;
        }
        pending[LATITUDE] = draft[LATITUDE];
        pending[LONGITUDE] = draft[LONGITUDE];
        request_error = NULL;
        SetEditing(false);
        break;
    }
    WeatherScreen_Refresh();
}

static lv_obj_t *Panel(lv_obj_t *screen)
{
    lv_obj_t *panel = lv_obj_create(screen);
    lv_obj_remove_style_all(panel);
    lv_obj_set_size(panel, 360, 360);
    lv_obj_clear_flag(panel, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    return panel;
}

static lv_obj_t *WeatherButton(lv_obj_t *panel, int x, int y, int width, const char *caption, WeatherAction_t action)
{
    lv_obj_t *button = lv_obj_get_parent(Ui_Button(panel, x, y, width, caption));
    lv_obj_add_event_cb(button, ClickWeather, LV_EVENT_CLICKED, (void *)(uintptr_t)action);
    return button;
}

/* Знак кнопки кодирует направление, модуль задает номер координаты */
static void CoordinateButton(int x, int y, const char *caption, int argument)
{
    lv_obj_t *button = lv_obj_get_parent(Ui_Button(editor_panel, x, y, 52, caption));
    void *data = (void *)(intptr_t)argument;
    lv_obj_add_event_cb(button, ChangeCoordinate, LV_EVENT_SHORT_CLICKED, data);
    lv_obj_add_event_cb(button, ChangeCoordinate, LV_EVENT_LONG_PRESSED, data);
    lv_obj_add_event_cb(button, ChangeCoordinate, LV_EVENT_LONG_PRESSED_REPEAT, data);
}

void WeatherScreen_Build(lv_obj_t *screen)
{
    /* Резервный шрифт дает знак градуса, сохраняя проектный вид цифр */
    weather_font = petbox_font;
    weather_font.fallback = &lv_font_montserrat_14;

    forecast_panel = Panel(screen);
    Ui_Label(forecast_panel, 40, 190, "Погода");
    icon = lv_obj_create(forecast_panel);
    lv_obj_remove_style_all(icon);
    lv_obj_set_size(icon, 120, 71);
    lv_obj_set_pos(icon, 120, 73);
    lv_obj_clear_flag(icon, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_event_cb(icon, DrawWeather, LV_EVENT_DRAW_MAIN_END, NULL);
    temperature.object = Ui_Label(forecast_panel, 154, 200, "");
    lv_obj_set_style_text_font(temperature.object, &weather_font, 0);
    daily_range.object = Ui_Label(forecast_panel, 184, 310, "");
    summary.object = Ui_Label(forecast_panel, 217, 320, "");
    refresh_button = WeatherButton(forecast_panel, 110, 266, 136, "Обновить", WEATHER_UPDATE);
    place_button = WeatherButton(forecast_panel, 248, 266, 112, "Место", WEATHER_LOCATION);
    source = Ui_Label(forecast_panel, 310, 184, "Open-Meteo");
    Ui_ThemeStyle(source, UI_TONE_MUTED, LV_PART_MAIN);

    editor_panel = Panel(screen);
    Ui_Label(editor_panel, 40, 190, "Место");
    static const char *const names[COORDINATE_COUNT] = {"Широта", "Долгота"};
    for (unsigned axis = 0; axis < COORDINATE_COUNT; ++axis) {
        int y = 124 + 82 * (int)axis;
        Ui_Label(editor_panel, y - 32, 180, names[axis]);
        location_values[axis].object = Ui_Label(editor_panel, y, 162, "");
        lv_obj_set_style_text_font(location_values[axis].object, &weather_font, 0);
        CoordinateButton(77, y, "-", -(int)(axis + 1));
        CoordinateButton(283, y, "+", (int)(axis + 1));
    }
    editor_message.object = Ui_Label(editor_panel, 244, 270, "");
    lv_obj_t *done = WeatherButton(editor_panel, 180, 285, 142, "Готово", WEATHER_SAVE_LOCATION);
    Ui_ThemeStyle(done, UI_TONE_ACCENT, LV_PART_MAIN);
    SetEditing(false);
}

/* Целочисленная запись сохраняет знак у координат и температур между нулем и единицей */
static void Decimal(char *text, size_t capacity, int value, unsigned digits)
{
    unsigned magnitude = (unsigned)abs(value);
    unsigned scale = digits == 1 ? 10 : 100;
    snprintf(text, capacity, "%s%u,%0*u", value < 0 ? "-" : "", magnitude / scale, (int)digits, magnitude % scale);
}

/* Крупный прогноз и состояние без данных занимают разные области круга. */
static void SetForecastLayout(ForecastLayout_t layout)
{
    if (shown_layout == (int)layout)
        return;
    shown_layout = layout;

    bool large = layout == FORECAST_COMPACT;
    bool empty = layout == FORECAST_EMPTY;
    lv_obj_set_size(icon, large ? 160 : 120, large ? 108 : 71);
    lv_obj_set_pos(icon, large ? 100 : 120, large ? 71 : 73);
    lv_obj_invalidate(icon);
    lv_obj_set_width(temperature.object, large ? 260 : 200);
    lv_obj_set_style_text_font(temperature.object, large ? &lv_font_montserrat_48 : &weather_font, 0);
    lv_obj_set_y(temperature.object, large ? 173 : 154 - 13);
    lv_obj_set_y(refresh_button, (empty ? 221 : large ? 272 : 266) - 21);
    lv_obj_set_y(place_button, (empty ? 221 : large ? 272 : 266) - 21);
    lv_obj_set_y(source, (empty ? 290 : large ? 315 : 310) - 13);
}

void WeatherScreen_Refresh(void)
{
    if (editing) {
        for (unsigned axis = 0; axis < COORDINATE_COUNT; ++axis) {
            char text[16];
            Decimal(text, sizeof(text), draft[axis], 2);
            Ui_Text(&location_values[axis], "%s\xc2\xb0", text);
        }
        return;
    }

    WeatherStatus_t status;
    Weather_Status(&status);
    if (pending_serial && status.location_serial == pending_serial) {
        pending_serial = 0;
        if (!status.location_saved) {
            request_error = "Не удалось сохранить город";
            request_error_at = lv_tick_get();
        }
    }
    bool available = status.available && !pending_serial;
    ForecastLayout_t layout = compact_forecast ? (available ? FORECAST_COMPACT : FORECAST_EMPTY) : FORECAST_DETAILED;
    SetForecastLayout(layout);
    int status_y = available ? (compact_forecast ? 234 : 217) : (compact_forecast ? 150 : 167);
    lv_obj_set_y(summary.object, status_y - 13);
    int next = available ? (int)status.forecast.code : -1;
    if (next != shown_code) {
        shown_code = next;
        lv_obj_invalidate(icon);
    }
    bool can_refresh = status.configured && !pending_serial;
    if (can_refresh)
        lv_obj_clear_flag(refresh_button, LV_OBJ_FLAG_HIDDEN);
    else
        lv_obj_add_flag(refresh_button, LV_OBJ_FLAG_HIDDEN);
    lv_obj_set_x(place_button, (can_refresh ? 248 : 180) - 56);

    if (available) {
        char current[16], low[16], high[16];
        Decimal(current, sizeof(current), status.forecast.current_deci_c, 1);
        Ui_Text(&temperature, "%s \xc2\xb0" "C", current);
        if (compact_forecast)
            Ui_Text(&daily_range, "");
        else {
            Decimal(low, sizeof(low), status.forecast.min_deci_c, 1);
            Decimal(high, sizeof(high), status.forecast.max_deci_c, 1);
            Ui_Text(&daily_range, "Мин %s   Макс %s", low, high);
        }
    }
    else {
        Ui_Text(&temperature, "");
        Ui_Text(&daily_range, "");
    }

    static const char *const phases[] = {
        [WEATHER_READY] = "", [WEATHER_OFFLINE] = "Нет сети", [WEATHER_WAIT_CLOCK] = "Настраиваю время...",
        [WEATHER_FETCHING] = "Обновление", [WEATHER_ERROR] = "Не удалось обновить погоду"
    };
    if (request_error && lv_tick_elaps(request_error_at) >= REQUEST_ERROR_MS)
        request_error = NULL;
    const char *message = pending_serial ? "Сохраняется место" :
        request_error ? request_error : !status.configured ? "Выберите место" : phases[status.phase];
    if (!compact_forecast && available && !*message && status.received_utc > 0 && status.received_utc <= INT64_C(253402300799)) {
        time_t local = status.received_utc + status.forecast.utc_offset_seconds;
        struct tm date;
        if (gmtime_r(&local, &date)) {
            Ui_Text(&summary, "%02d.%02d %02d:%02d", date.tm_mday, date.tm_mon + 1,
                date.tm_hour, date.tm_min);
            return;
        }
    }
    Ui_Text(&summary, "%s", *message || available ? message : "Нет прогноза");
}
