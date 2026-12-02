#include "utility_art.h"
#include "widgets.h"

#include <stdio.h>
#include <string.h>

enum { LEVEL_SAMPLES = 33, NOISE_BAR_WIDTH = 106 };
static unsigned timer_seconds, timer_degrees;
static bool timer_has_duration;
static bool timer_running;
static uint8_t levels[LEVEL_SAMPLES]; // Уровень от старого к новому, проценты
static bool record_red;
static int64_t last_sample_ms;
static unsigned disc_phase, disc_volume;
static bool spinning;
static unsigned scale_degrees, scale_field;
static unsigned noise_width; // Заполненная часть шкалы микрофона, пиксели
static bool noise_visible, noise_above_gate;
static unsigned memory_percent[MEMORY_COUNT]; // Свободная память по MemoryKind_t, проценты
static int battery_charge = -1, battery_voltage_mv = -1;

typedef struct {
    lv_draw_ctx_t *ctx;     // Контекст текущей полосы отрисовки
    lv_point_t origin;      // Начало экрана во время перехода, пиксели
} Surface_t;

static Surface_t Surface(lv_event_t *event)
{
    lv_area_t box;
    lv_obj_get_coords(lv_event_get_target(event), &box);
    return (Surface_t){ lv_event_get_draw_ctx(event), {box.x1, box.y1} };
}

static void Panel(Surface_t s, int x, int y, int w, int h, int radius, UiTone_t tone)
{
    lv_draw_rect_dsc_t rect;
    lv_draw_rect_dsc_init(&rect);
    rect.bg_color = Ui_ThemeTone(tone);
    rect.radius = radius;
    lv_area_t area = { s.origin.x + x, s.origin.y + y, s.origin.x + x + w - 1, s.origin.y + y + h - 1 };
    lv_draw_rect(s.ctx, &rect, &area);
}

static void Arc(Surface_t s, int x, int y, int radius, int width, int start, int span, UiTone_t tone)
{
    if (span <= 0)
        return;

    lv_draw_arc_dsc_t pen;
    lv_draw_arc_dsc_init(&pen);
    pen.width = width;
    pen.rounded = true;
    pen.color = Ui_ThemeTone(tone);
    lv_point_t center = { s.origin.x + x, s.origin.y + y };
    lv_draw_arc(s.ctx, &pen, &center, radius, start % 360, (start + span) % 360);
}

static void Stroke(Surface_t s, int x1, int y1, int x2, int y2, int width, UiTone_t tone)
{
    lv_draw_line_dsc_t pen;
    lv_draw_line_dsc_init(&pen);
    pen.round_start = pen.round_end = 1;
    pen.width = width;
    pen.color = Ui_ThemeTone(tone);
    lv_point_t a = {s.origin.x + x1, s.origin.y + y1}, b = {s.origin.x + x2, s.origin.y + y2};
    lv_draw_line(s.ctx, &pen, &a, &b);
}

/* Координаты относятся к экрану, LVGL переводит область в буфер дисплея */
static void RefreshArea(lv_obj_t *screen, int x1, int y1, int x2, int y2)
{
    lv_area_t box;
    lv_obj_get_coords(screen, &box);
    lv_area_t dirty = {box.x1 + x1, box.y1 + y1, box.x1 + x2, box.y1 + y2};
    lv_obj_invalidate_area(screen, &dirty);
}

/* Внешняя дуга убывает вместе с остатком времени */
static void DrawTimer(lv_event_t *event)
{
    Surface_t s = Surface(event);
    if (timer_has_duration && lv_obj_has_state(lv_event_get_target(event), LV_STATE_USER_1)) {
        Arc(s, 180, 180, 168, 7, 139, 262, UI_TONE_CARD);
        Arc(s, 180, 180, 168, 7, 139, timer_degrees, timer_running ? UI_TONE_ACCENT : UI_TONE_LINE);
    }
    Ui_DigitalTime(s.ctx, s.origin.x + 180, s.origin.y + 95, timer_seconds / 60, timer_seconds % 60);
}

void TimerArt_Update(lv_obj_t *screen, unsigned seconds, unsigned duration_min, bool running)
{
    unsigned degrees = duration_min ? 262 * seconds / (duration_min * 60) : 0;
    if (lv_obj_has_state(screen, LV_STATE_USER_1) &&
        (degrees != timer_degrees || timer_has_duration != (duration_min != 0) || (duration_min && running != timer_running)))
        lv_obj_invalidate(screen);
    else if (seconds != timer_seconds)
        RefreshArea(screen, 34, 88, 325, 175);
    timer_degrees = degrees;
    timer_has_duration = duration_min != 0;
    timer_running = running;
    timer_seconds = seconds;
}

/* Капсула показывает огибающую измеренного уровня за последние несколько секунд */
static void DrawRecorder(lv_event_t *event)
{
    Surface_t s = Surface(event);
    if (!lv_obj_has_state(lv_event_get_target(event), LV_STATE_USER_1)) {
        UiTone_t tone = record_red ? UI_TONE_STATUS : UI_TONE_ACCENT;
        Panel(s, 158, 70, 44, 65, 22, tone);
        Arc(s, 180, 115, 34, 5, 0, 180, tone);
        Stroke(s, 180, 148, 180, 166, 5, tone);
        Stroke(s, 161, 167, 199, 167, 5, tone);
        return;
    }
    Panel(s, 43, 76, 274, 95, 35, UI_TONE_CARD);
    for (unsigned i = 0; i < LEVEL_SAMPLES; ++i) {
        int half = 1 + levels[i] * 38 / 100;
        int x = 68 + 7 * i;
        Panel(s, x, 123 - half, 4, 2 * half, 2, record_red ? UI_TONE_STATUS : UI_TONE_ACCENT);
    }
}

void RecorderArt_Update(lv_obj_t *screen, unsigned level, bool active, bool recording, int64_t now_ms)
{
    bool changed = recording != record_red;
    record_red = recording;
    if (!lv_obj_has_state(screen, LV_STATE_USER_1)) {
        last_sample_ms = 0;
        if (changed)
            RefreshArea(screen, 139, 67, 221, 174);
        return;
    }
    if (!active || now_ms - last_sample_ms > 500) {
        for (unsigned i = 0; i < LEVEL_SAMPLES; ++i)
            changed |= levels[i] != 0;
        memset(levels, 0, sizeof(levels));
    }
    if (active && now_ms - last_sample_ms >= 80) {
        uint8_t sample = (uint8_t)LV_MIN(level, 100u);
        changed |= levels[LEVEL_SAMPLES - 1] != sample || memcmp(levels, levels + 1, LEVEL_SAMPLES - 1) != 0;
        memmove(levels, levels + 1, LEVEL_SAMPLES - 1);
        levels[LEVEL_SAMPLES - 1] = sample;
        last_sample_ms = now_ms;
    }
    if (changed)
        RefreshArea(screen, 66, 82, 298, 164);
}

/* Дорожки и этикетка пластинки движутся только во время музыки */
static void DrawPlayer(lv_event_t *event)
{
    Surface_t s = Surface(event);
    if (!lv_obj_has_state(lv_event_get_target(event), LV_STATE_USER_1)) {
        UiTone_t tone = spinning ? UI_TONE_ACCENT : UI_TONE_LINE;
        Stroke(s, 166, 153, 166, 94, 7, tone);
        Stroke(s, 166, 94, 215, 80, 8, tone);
        Stroke(s, 215, 80, 215, 139, 7, tone);
        Panel(s, 137, 145, 33, 22, 11, tone);
        Panel(s, 186, 131, 33, 22, 11, tone);
        return;
    }
    Panel(s, 62, 70, 236, 111, 32, UI_TONE_CARD);
    Panel(s, 96, 74, 104, 104, 52, UI_TONE_SCREEN);
    for (int r = 30; r <= 47; r += 6) {
        Arc(s, 148, 126, r, 2, 0, 359, UI_TONE_CARD);
        Arc(s, 148, 126, r, 2, disc_phase + 195, 40, UI_TONE_LINE);
    }
    Panel(s, 128, 106, 40, 40, 20, UI_TONE_MUTED);
    int angle = (int)disc_phase;
    int x = 148 + lv_trigo_cos(angle) * 12 / 32768, y = 126 + lv_trigo_sin(angle) * 12 / 32768;
    Panel(s, x - 2, y - 2, 4, 4, 2, UI_TONE_SCREEN);
    Panel(s, 145, 123, 6, 6, 3, UI_TONE_SCREEN);
    int tip_x = spinning ? 181 : 208;
    Stroke(s, 224, 90, 217, 132, 4, UI_TONE_TEXT);
    Stroke(s, 217, 132, tip_x, 146, 4, UI_TONE_TEXT);
    Panel(s, tip_x - 5, 143, 10, 7, 2, UI_TONE_ACCENT);
    Panel(s, 217, 83, 14, 14, 7, UI_TONE_LINE);
    for (int i = 0; i < 10; ++i)
        Panel(s, 255, 148 - 6 * i, 14, 3, 1, disc_volume > (unsigned)i * 10 ? UI_TONE_ACCENT : UI_TONE_LINE);
}

void PlayerArt_Update(lv_obj_t *screen, bool playing, unsigned volume, int64_t now_ms)
{
    unsigned phase = playing && lv_obj_has_state(screen, LV_STATE_USER_1) ? (unsigned)(now_ms / 120 % 60) * 6 : disc_phase;
    if (phase != disc_phase || spinning != playing || disc_volume != volume)
        RefreshArea(screen, 95, 72, 275, 179);
    spinning = playing;
    disc_phase = phase;
    disc_volume = volume;
}

/* Дуга соответствует диапазону параметра, нижние точки отмечают его место в списке */
static void DrawSettings(lv_event_t *event)
{
    Surface_t s = Surface(event);
    if (!lv_obj_has_state(lv_event_get_target(event), LV_STATE_USER_1))
        return;
    Arc(s, 180, 154, 94, 6, 235, 70, UI_TONE_CARD);
    Arc(s, 180, 154, 94, 6, 235, scale_degrees, UI_TONE_ACCENT);
    if (noise_visible) {
        int x = 180 - NOISE_BAR_WIDTH / 2;
        Panel(s, x, 193, NOISE_BAR_WIDTH, 5, 2, UI_TONE_CARD);
        if (noise_width)
            Panel(s, x, 193, noise_width, 5, 2, noise_above_gate ? UI_TONE_STATUS : UI_TONE_ACCENT);
        Panel(s, 179, 193, 2, 5, 0, UI_TONE_TEXT);
    }
    for (unsigned i = 0; i < SET_COUNT; ++i) {
        int x = 180 + (2 * (int)i - (SET_COUNT - 1)) * 7;
        int width = i == scale_field ? 13 : 5;
        Panel(s, x - width / 2, 301, width, 5, 2, i == scale_field ? UI_TONE_ACCENT : UI_TONE_LINE);
    }
}

void SettingsArt_Update(lv_obj_t *screen, Setting_t field, unsigned value, unsigned noise, unsigned gate)
{
    unsigned low = Setting_Min(field), high = Setting_Max(field);
    unsigned degrees = (LV_CLAMP(low, value, high) - low) * 70 / (high - low);
    if (scale_degrees != degrees)
        RefreshArea(screen, 121, 57, 239, 81);
    if (scale_field != (unsigned)field) {
        int half_width = (SET_COUNT - 1) * 7 + 7;
        RefreshArea(screen, 180 - half_width, 300, 180 + half_width, 306);
    }
    /* Середина соответствует порогу, край шкалы удвоенной амплитуде. */
    bool visible = field == SET_SENSE && value && gate;
    unsigned width = visible ? LV_MIN(NOISE_BAR_WIDTH, noise * (NOISE_BAR_WIDTH / 2) / gate) : 0;
    bool above = visible && noise > gate;
    if (noise_visible != visible || noise_width != width || noise_above_gate != above)
        RefreshArea(screen, 127, 193, 232, 197);
    noise_width = width;
    noise_visible = visible;
    noise_above_gate = above;
    scale_degrees = degrees;
    scale_field = field;
}

/* Цифры меняют цвет на границе заливки батареи. */
static void DrawBatteryVoltage(Surface_t s, lv_obj_t *screen, const lv_area_t *inner, int fill, UiTone_t tone)
{
    char text[16] = "---";
    if (battery_voltage_mv >= 0)
        snprintf(text, sizeof(text), "%.2f В", battery_voltage_mv / 1000.0);
    lv_draw_label_dsc_t label;
    lv_draw_label_dsc_init(&label);
    label.font = lv_obj_get_style_text_font(screen, 0);
    label.align = LV_TEXT_ALIGN_CENTER;
    int center_y = (inner->y1 + inner->y2 + 1) / 2;
    lv_area_t bounds = {s.origin.x + inner->x1, s.origin.y + center_y - label.font->line_height / 2,
                        s.origin.x + inner->x2, s.origin.y + inner->y2};
    const lv_area_t *previous = s.ctx->clip_area;
    lv_area_t part = *previous;
    int right = s.origin.x + inner->x1 + fill - 1;
    if (fill && part.x1 <= right) {
        part.x2 = LV_MIN(part.x2, right);
        s.ctx->clip_area = &part;
        label.color = Ui_PaletteAccent(Ui_ThemeTone(tone));
        lv_draw_label(s.ctx, &label, &bounds, text, NULL);
    }
    part = *previous;
    if (part.x2 > right) {
        part.x1 = LV_MAX(part.x1, right + 1);
        s.ctx->clip_area = &part;
        label.color = Ui_ThemeTone(UI_TONE_TEXT);
        lv_draw_label(s.ctx, &label, &bounds, text, NULL);
    }
    s.ctx->clip_area = previous;
}

/* Полосы отражают свободную долю каждого пула, рядом экран показывает свободные КБ */
static void DrawDevice(lv_event_t *event)
{
    Surface_t s = Surface(event);
    lv_obj_t *screen = lv_event_get_target(event);
    bool detailed = lv_obj_has_state(screen, LV_STATE_USER_1);
    int x = detailed ? 102 : 70, y = detailed ? 82 : 108;
    int width = detailed ? 100 : 156, height = detailed ? 44 : 74;
    int terminal = detailed ? 14 : 22;
    lv_area_t inner = {x + 6, y + 6, x + width - 7, y + height - 7};
    Panel(s, x, y, width, height, detailed ? 9 : 13, UI_TONE_LINE);
    Panel(s, x + width, y + (height - terminal) / 2, detailed ? 6 : 8, terminal, 3, UI_TONE_LINE);
    Panel(s, x + 3, y + 3, width - 6, height - 6, detailed ? 6 : 10, UI_TONE_SCREEN);
    int fill = battery_charge > 0 ? ((width - 12) * battery_charge + 99) / 100 : 0;
    UiTone_t fill_tone = battery_charge <= 15 ? UI_TONE_STATUS : UI_TONE_ACCENT;
    if (fill)
        Panel(s, inner.x1, inner.y1, fill, height - 12, detailed ? 4 : 7, fill_tone);
    DrawBatteryVoltage(s, screen, &inner, fill, fill_tone);
    if (!detailed)
        return;
    /* Тон по виду памяти. Подписи обозначают сами пулы. */
    static const UiTone_t tones[MEMORY_COUNT] = {UI_TONE_ACCENT, UI_TONE_TEXT, UI_TONE_MUTED};
    for (unsigned i = 0; i < MEMORY_COUNT; ++i) {
        int y = 170 + 25 * i;
        Panel(s, 129, y, 85, 7, 3, UI_TONE_CARD);
        unsigned fill = (memory_percent[i] * 85 + 50) / 100;
        if (fill)
            Panel(s, 129, y, fill, 7, 3, tones[i]);
    }
}

void DeviceArt_Update(lv_obj_t *screen, int charge, int voltage_mv, const unsigned free_percent[MEMORY_COUNT])
{
    if (charge != battery_charge || voltage_mv != battery_voltage_mv)
        RefreshArea(screen, 70, 82, 234, 182);
    if (memcmp(memory_percent, free_percent, sizeof(memory_percent)) != 0)
        RefreshArea(screen, 128, 169, 216, 229);
    battery_charge = charge;
    battery_voltage_mv = voltage_mv;
    memcpy(memory_percent, free_percent, sizeof(memory_percent));
}

void UtilityArt_Attach(lv_obj_t *screen, UtilityArt_t kind)
{
    static const lv_event_cb_t draw[] = { [ART_TIMER] = DrawTimer, [ART_RECORDER] = DrawRecorder,
        [ART_PLAYER] = DrawPlayer, [ART_SETTINGS] = DrawSettings, [ART_DEVICE] = DrawDevice };
    lv_obj_add_event_cb(screen, draw[kind], LV_EVENT_DRAW_MAIN_END, NULL);
}
