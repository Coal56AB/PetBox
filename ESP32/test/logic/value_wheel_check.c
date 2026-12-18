#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include "ui/value_wheel.h"
#include "ui/widgets.h"

enum { SIZE = 360 };

static lv_color_t pixels[SIZE * 20];
static lv_point_t pointer;
static bool pressed;

static void Flush(lv_disp_drv_t *driver, const lv_area_t *area, lv_color_t *colors)
{
    (void)area;
    (void)colors;
    lv_disp_flush_ready(driver);
}

static void Read(lv_indev_drv_t *driver, lv_indev_data_t *data)
{
    (void)driver;
    data->point = pointer;
    data->state = pressed ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
}

/* Одинаковая последовательность отчётов сенсора исключает случайный темп свайпа. */
static void Move(int y, bool down)
{
    pointer = (lv_point_t){180, y};
    pressed = down;
    lv_tick_inc(35);
    lv_timer_handler();
}

static void WaitAnimation(void)
{
    for (unsigned index = 0; index < 60; ++index) {
        lv_tick_inc(16);
        lv_timer_handler();
    }
}

static int RowStep(lv_obj_t *wheel)
{
    return lv_obj_get_style_text_font(wheel, LV_PART_MAIN)->line_height +
        lv_obj_get_style_text_line_space(wheel, LV_PART_MAIN);
}

/* После доката выбранная строка находится точно в центре. */
static void CheckCenter(lv_obj_t *wheel)
{
    lv_obj_t *label = lv_obj_get_child(wheel, 0);
    int middle = wheel->coords.y1 + lv_area_get_height(&wheel->coords) / 2;
    int row = label->coords.y1 + lv_obj_get_style_text_font(wheel, LV_PART_MAIN)->line_height / 2 +
        lv_roller_get_selected(wheel) * RowStep(wheel);
    assert(abs(middle - row) <= 1);
    assert(!lv_anim_get(label, NULL));
}

static int Drag(lv_obj_t *wheel, int start, int step, int count, unsigned *duration)
{
    lv_roller_set_selected(wheel, start, LV_ANIM_OFF);
    lv_obj_update_layout(wheel);
    int y = 180;
    Move(y, true);
    for (int index = 0; index < count; ++index) {
        y += step;
        Move(y, true);
    }
    Move(y, false);
    lv_anim_t *animation = lv_anim_get(lv_obj_get_child(wheel, 0), NULL);
    *duration = animation ? animation->time : 0;
    int selected = lv_roller_get_selected(wheel);
    WaitAnimation();
    CheckCenter(wheel);
    return selected - start;
}

/* Повторное касание тормозит колесо, удержание пальца исключает бросок. */
static void CheckStop(lv_obj_t *wheel, int middle)
{
    lv_roller_set_selected(wheel, middle, LV_ANIM_OFF);
    lv_obj_update_layout(wheel);
    Move(180, true);
    Move(162, true);
    Move(144, true);
    Move(126, true);
    Move(126, false);
    int target = lv_roller_get_selected(wheel);
    lv_tick_inc(50);
    lv_timer_handler();
    Move(180, true);
    assert(!lv_anim_get(lv_obj_get_child(wheel, 0), NULL));
    Move(180, false);
    WaitAnimation();
    CheckCenter(wheel);
    assert(lv_roller_get_selected(wheel) >= middle && lv_roller_get_selected(wheel) < target);

    lv_roller_set_selected(wheel, middle, LV_ANIM_OFF);
    lv_obj_update_layout(wheel);
    Move(180, true);
    Move(162, true);
    Move(144, true);
    Move(126, true);
    for (unsigned index = 0; index < 10; ++index)
        Move(126, true);
    Move(126, false);
    WaitAnimation();
    CheckCenter(wheel);
    assert(lv_roller_get_selected(wheel) == middle + 1);
}

int main(void)
{
    lv_init();
    static lv_disp_draw_buf_t buffer;
    static lv_disp_drv_t display;
    lv_disp_draw_buf_init(&buffer, pixels, NULL, SIZE * 20);
    lv_disp_drv_init(&display);
    display.hor_res = display.ver_res = SIZE;
    display.flush_cb = Flush;
    display.draw_buf = &buffer;
    assert(lv_disp_drv_register(&display));
    static lv_indev_drv_t input;
    lv_indev_drv_init(&input);
    input.type = LV_INDEV_TYPE_POINTER;
    input.read_cb = Read;
    assert(lv_indev_drv_register(&input));
    Ui_ThemeSet(0x161225);

    static const unsigned counts[] = {181, 60, 24, 31, 12, 100, 116}; // Длительность, время, день, месяц, год и интервалы
    static const unsigned minimums[] = {0, 0, 0, 1, 1, 2000, 5}; // Начало соответствующего диапазона
    for (unsigned index = 0; index < sizeof(counts) / sizeof(counts[0]); ++index) {
        lv_obj_t *screen = lv_obj_create(NULL);
        lv_obj_clear_flag(screen, LV_OBJ_FLAG_SCROLLABLE);
        lv_scr_load(screen);
        lv_obj_t *wheel = ValueWheel_Create(screen, minimums[index], counts[index], 180, 180, false);
        assert(wheel);
        lv_obj_update_layout(screen);
        WaitAnimation();

        unsigned fast_ms, slow_ms, reverse_ms, edge_ms;
        int middle = counts[index] / 2;
        int fast = Drag(wheel, middle, -18, 3, &fast_ms);
        int slow = Drag(wheel, middle, -2, 25, &slow_ms);
        int reverse = Drag(wheel, middle, 18, 3, &reverse_ms);
        int edge = Drag(wheel, counts[index] - 2, -18, 3, &edge_ms);
        assert(fast >= LV_MIN(8, (int)counts[index] - middle - 1) && reverse <= -LV_MIN(8, middle));
        assert(fast_ms > slow_ms && reverse_ms > slow_ms);
        assert(slow == 1 && edge == 1 && fast_ms <= 700 && reverse_ms <= 700);

        lv_roller_set_selected(wheel, middle, LV_ANIM_OFF);
        lv_obj_update_layout(wheel);
        Move(180 + RowStep(wheel), true);
        Move(180 + RowStep(wheel), false);
        WaitAnimation();
        CheckCenter(wheel);
        assert(lv_roller_get_selected(wheel) == middle + 1);
        CheckStop(wheel, middle);
        printf("count=%u fast=%d ms=%u slow=%d ms=%u reverse=%d ms=%u\n",
            counts[index], fast, fast_ms, slow, slow_ms, reverse, reverse_ms);

        lv_scr_load(lv_obj_create(NULL));
        lv_obj_del(screen);
    }
    return 0;
}
