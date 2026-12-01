#include "clock_face.h"
#include "widgets.h"

enum { CENTER = 180, RIM = 168, AMBER = 0xffba70, TICK_DIM = 0x42616a };
static int shown_minute = -1, shown_second = -1;

/* Отсчет по часовой стрелке от верхней метки */
static lv_point_t DialPoint(lv_point_t center, int second, int radius)
{
    int angle = second * 6;
    return (lv_point_t){ center.x + lv_trigo_sin(angle) * radius / 32768,
        center.y - lv_trigo_cos(angle) * radius / 32768 };
}

static void Digit(lv_draw_ctx_t *ctx, int x, int y, unsigned digit, lv_draw_line_dsc_t *pen)
{
    static const uint8_t masks[] = { 0x3f, 0x06, 0x5b, 0x4f, 0x66, 0x6d, 0x7d, 0x07, 0x7f, 0x6f };
    static const uint8_t segments[7][4] = { // Сегмент и координаты концов x1, y1, x2, y2 в пикселях
        {8,0,34,0}, {42,8,42,29}, {42,45,42,66}, {8,74,34,74},
        {0,45,0,66}, {0,8,0,29}, {8,37,34,37}
    };
    for (unsigned i = 0; i < 7; ++i) {
        if (!(masks[digit] & (1u << i)))
            continue;
        lv_point_t from = { x + segments[i][0], y + segments[i][1] };
        lv_point_t to = { x + segments[i][2], y + segments[i][3] };
        lv_draw_line(ctx, pen, &from, &to);
    }
}

/* Штрихи и цифры рисуются в координатах экрана с учетом анимации перехода */
static void DrawDial(lv_event_t *event)
{
    lv_area_t box;
    lv_obj_get_coords(lv_event_get_target(event), &box);
    lv_point_t center = { box.x1 + CENTER, box.y1 + CENTER };
    lv_draw_ctx_t *ctx = lv_event_get_draw_ctx(event);
    lv_draw_line_dsc_t pen;
    lv_draw_line_dsc_init(&pen);
    pen.round_start = pen.round_end = 1;
    for (int tick = 0; tick < 60; ++tick) {
        bool major = tick % 5 == 0;
        bool active = tick == shown_second;
        lv_point_t from = DialPoint(center, tick, RIM - (active ? 16 : major ? 11 : 4));
        lv_point_t to = DialPoint(center, tick, RIM);
        pen.width = active ? 5 : major ? 4 : 2;
        pen.color = lv_color_hex(active ? AMBER : tick < shown_second ? MINT : TICK_DIM);
        lv_draw_line(ctx, &pen, &from, &to);
    }
    if (shown_minute < 0)
        return;

    int hour = shown_minute / 60, minute = shown_minute % 60;
    pen.width = 8;
    pen.color = lv_color_hex(WHITE);
    Digit(ctx, center.x - 112, center.y - 43, hour / 10, &pen);
    Digit(ctx, center.x - 59, center.y - 43, hour % 10, &pen);
    Digit(ctx, center.x + 17, center.y - 43, minute / 10, &pen);
    Digit(ctx, center.x + 70, center.y - 43, minute % 10, &pen);
    pen.color = lv_color_hex(AMBER);
    for (int y = -21; y <= 9; y += 30) {
        lv_point_t from = { center.x, center.y + y }, to = { center.x, center.y + y + 2 };
        lv_draw_line(ctx, &pen, &from, &to);
    }
}

void ClockFace_Build(lv_obj_t *screen)
{
    lv_obj_add_event_cb(screen, DrawDial, LV_EVENT_DRAW_MAIN_END, NULL);
}

void ClockFace_Update(lv_obj_t *screen, const struct tm *date, bool valid)
{
    int minute = valid ? date->tm_hour * 60 + date->tm_min : -1;
    int second = valid ? date->tm_sec : -1;
    if (shown_minute == minute && shown_second == second)
        return;

    /* За обычную секунду обновляются лишь две соседние метки */
    if (minute == shown_minute && second == shown_second + 1) {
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
}
