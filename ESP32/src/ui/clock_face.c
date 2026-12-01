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
    if (shown_minute < 0)
        return;

    Ui_DigitalTime(ctx, center.x, center.y - 43, shown_minute / 60, shown_minute % 60, AMBER);
}

void ClockFace_Build(lv_obj_t *screen)
{
    lv_obj_add_event_cb(screen, DrawDial, LV_EVENT_DRAW_MAIN_END, NULL);
}

void ClockFace_Update(lv_obj_t *screen, const struct tm *date, bool valid)
{
    int minute = valid ? date->tm_hour * 60 + date->tm_min : -1;
    int second = valid && lv_obj_has_state(screen, LV_STATE_USER_1) ? date->tm_sec : -1;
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
