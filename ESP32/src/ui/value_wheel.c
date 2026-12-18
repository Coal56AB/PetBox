#include "ui/value_wheel.h"
#include "ui/media_layout.h"
#include <stdio.h>
#include <stdlib.h>
#ifdef ESP_PLATFORM
#include <esp_heap_caps.h>
#endif

LV_FONT_DECLARE(lv_font_montserrat_20);
LV_FONT_DECLARE(lv_font_montserrat_38);

enum { DIGIT_COUNT = 10, OPTION_LIMIT = 10000, OPTION_BYTES = 5, LINE_SPACE = 13, SMALL_ZOOM = 135 };
enum {
    FLING_SLOW_PX = 2,    // Скорость без усиления, пикселей за опрос LVGL
    FLING_GAIN = 3,       // Множитель скорости выше порога
    FLING_MAX_PX = 90,   // Верхняя граница усиленной скорости, пикселей за опрос
    FLING_MS_PER_PX = 2, // Добавочное время доката, мс на пиксель
    FLING_MAX_MS = 700   // Предел длительности доката, мс
};

typedef struct {
    lv_img_dsc_t image; // Сглаженная маска цифры в исходном размере
    lv_font_glyph_dsc_t glyph; // Положение относительно базовой линии и ширина шага
} WheelDigit_t;

typedef struct {
    uint16_t minimum; // Значение первой строки
    int last_index; // Последний индекс в центре с учётом страниц LVGL
    bool tracking; // Жест или его докат в процессе
    bool released; // Палец отпущен, ролик движется к выбранной строке
} WheelState_t;

static WheelDigit_t digits[DIGIT_COUNT]; // Маски цифр 0–9, общие для всех колёс
static void (*tick_callback)(void); // Обратная связь при смене видимой строки

/* Маски с цветом и альфой поддерживают плавное масштабирование в LVGL. */
static bool PrepareDigits(void)
{
    for (unsigned index = 0; index < DIGIT_COUNT; ++index) {
        WheelDigit_t *digit = &digits[index];
        if (digit->image.data)
            continue;
        lv_font_get_glyph_dsc(&lv_font_montserrat_38, &digit->glyph, '0' + index, 0);
        const uint8_t *bitmap = lv_font_get_glyph_bitmap(&lv_font_montserrat_38, '0' + index);
        size_t pixels = digit->glyph.box_w * digit->glyph.box_h;
        size_t bytes = pixels * LV_IMG_PX_SIZE_ALPHA_BYTE;
#ifdef ESP_PLATFORM
        uint8_t *data = heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
#else
        uint8_t *data = malloc(bytes);
#endif
        if (!data)
            return false;
        for (size_t pixel = 0; pixel < pixels; ++pixel) {
            uint8_t nibble = pixel % 2 ? bitmap[pixel / 2] & 15 : bitmap[pixel / 2] >> 4;
            uint8_t *argb = data + pixel * LV_IMG_PX_SIZE_ALPHA_BYTE;
            for (unsigned byte = 0; byte + 1 < LV_IMG_PX_SIZE_ALPHA_BYTE; ++byte)
                argb[byte] = 255;
            argb[LV_IMG_PX_SIZE_ALPHA_BYTE - 1] = nibble * 17;
        }
        digit->image.header.cf = LV_IMG_CF_TRUE_COLOR_ALPHA;
        digit->image.header.w = digit->glyph.box_w;
        digit->image.header.h = digit->glyph.box_h;
        digit->image.data_size = bytes;
        digit->image.data = data;
    }
    return true;
}

static int FirstCenter(lv_obj_t *wheel)
{
    lv_obj_t *label = lv_obj_get_child(wheel, 0);
    return label->coords.y1 + lv_font_montserrat_20.line_height / 2;
}

static int RowStep(void)
{
    return lv_font_montserrat_20.line_height + LINE_SPACE;
}

/* После каждого опроса LVGL сохраняется усиленная скорость только для доката колеса. */
static void WheelFlingSample(lv_event_t *event)
{
    const lv_roller_t *roller = (const lv_roller_t *)lv_event_get_current_target(event);
    lv_indev_t *input = lv_indev_get_act();
    if (!input || lv_indev_get_type(input) != LV_INDEV_TYPE_POINTER || !roller->moved ||
        lv_indev_get_scroll_obj(input))
        return;
    lv_coord_t *velocity = &input->proc.types.pointer.scroll_throw_vect_ori.y;
    int speed = abs(*velocity);
    if (speed <= FLING_SLOW_PX || speed < abs(input->proc.types.pointer.scroll_throw_vect_ori.x))
        return;
    int boosted = FLING_SLOW_PX + (speed - FLING_SLOW_PX) * FLING_GAIN;
    boosted = LV_MIN(boosted, LV_MAX(speed, FLING_MAX_PX));
    *velocity = *velocity < 0 ? -boosted : boosted;
}

/* Длинный докат длится дольше, короткий выбор сохраняет штатное время. */
static void WheelFlingAfter(lv_event_t *event)
{
    lv_obj_t *wheel = lv_event_get_current_target(event);
    if (!((const lv_roller_t *)wheel)->moved)
        return;
    lv_anim_t *animation = lv_anim_get(lv_obj_get_child(wheel, 0), NULL);
    if (!animation || animation->act_time != 0)
        return;
    int distance = abs(animation->end_value - animation->start_value);
    if (distance > RowStep()) {
        unsigned duration = animation->time + (distance - RowStep()) * FLING_MS_PER_PX;
        lv_anim_set_time(animation, LV_MIN(duration, FLING_MAX_MS));
    }
}

static void DrawNumber(lv_draw_ctx_t *draw, int x, int y, unsigned value, int distance, int step, lv_opa_t opacity)
{
    unsigned indices[] = { value / 1000, value / 100 % 10, value / 10 % 10, value % 10 }; // Цифры от тысяч до единиц
    unsigned first = (value < 1000) + (value < 100);
    unsigned width = 0;
    for (unsigned place = first; place < 4; ++place)
        width += digits[indices[place]].glyph.adv_w;

    unsigned emphasis = distance < step ? 255 * (step - distance) / step : 0;
    unsigned zoom = SMALL_ZOOM + (LV_IMG_ZOOM_NONE - SMALL_ZOOM) * emphasis / 255;
    lv_draw_img_dsc_t draw_style;
    lv_draw_img_dsc_init(&draw_style);
    draw_style.zoom = zoom;
    draw_style.antialias = 1;
    draw_style.recolor = lv_color_mix(MediaTone(MEDIA_TEXT), MediaTone(MEDIA_MUTED), emphasis);
    draw_style.recolor_opa = LV_OPA_COVER;
    draw_style.opa = (LV_OPA_70 + (255 - LV_OPA_70) * emphasis / 255) * opacity / 255;
    int left = x - (int)(width * zoom + 256) / 512;
    int baseline = y + (lv_font_montserrat_38.line_height / 2 - lv_font_montserrat_38.base_line) * (int)zoom / 256;

    for (unsigned place = first; place < 4; ++place) {
        const WheelDigit_t *digit = &digits[indices[place]];
        const lv_font_glyph_dsc_t *glyph = &digit->glyph;
        int glyph_x = left + glyph->ofs_x * (int)zoom / 256;
        int glyph_y = baseline - (glyph->box_h + glyph->ofs_y) * (int)zoom / 256;
        lv_area_t area = { glyph_x, glyph_y, glyph_x + glyph->box_w - 1, glyph_y + glyph->box_h - 1 };
        lv_draw_img(draw, &draw_style, &area, &digit->image);
        left += (glyph->adv_w * zoom + 128) / 256;
    }
}

static void DrawWheel(lv_obj_t *wheel, const WheelState_t *state, lv_draw_ctx_t *draw)
{
    const lv_roller_t *roller = (const lv_roller_t *)wheel;
    unsigned count = lv_roller_get_option_cnt(wheel);
    int step = RowStep();
    int x = wheel->coords.x1 + lv_area_get_width(&wheel->coords) / 2;
    int y = wheel->coords.y1 + lv_area_get_height(&wheel->coords) / 2;
    int first_y = FirstCenter(wheel);
    int row = LV_MAX(0, (y - step - first_y) / step);
    lv_opa_t opacity = lv_obj_get_style_opa_recursive(wheel, LV_PART_MAIN);

    /* На покое видна одна соседняя строка с каждой стороны. Дальние края растворяются при движении. */
    lv_draw_mask_fade_param_t top, bottom;
    lv_draw_mask_fade_init(&top, &wheel->coords, LV_OPA_TRANSP, y - step - 12, LV_OPA_COVER, y - step + 11);
    lv_draw_mask_fade_init(&bottom, &wheel->coords, LV_OPA_COVER, y + step - 11, LV_OPA_TRANSP, y + step + 12);
    int16_t top_mask = lv_draw_mask_add(&top, NULL);
    int16_t bottom_mask = lv_draw_mask_add(&bottom, NULL);
    for (; row < roller->option_cnt; ++row) {
        int row_y = first_y + row * step;
        if (row_y > y + step + 14)
            break;
        DrawNumber(draw, x, row_y, state->minimum + row % count, abs(y - row_y), step, opacity);
    }
    lv_draw_mask_remove_id(bottom_mask);
    lv_draw_mask_remove_id(top_mask);
}

/* Встроенный ролик двигает подпись пальцем, затем сам рассчитывает докат и фиксирует выбор. */
static void WheelEvent(lv_event_t *event)
{
    lv_obj_t *wheel = lv_event_get_current_target(event);
    WheelState_t *state = lv_event_get_user_data(event);
    lv_event_code_t code = lv_event_get_code(event);
    if (code == LV_EVENT_DRAW_MAIN_END) {
        DrawWheel(wheel, state, lv_event_get_draw_ctx(event));
    } else if (code == LV_EVENT_CHILD_CHANGED && lv_event_get_param(event) == lv_obj_get_child(wheel, 0)) {
        lv_obj_invalidate(wheel);
        if (!state->tracking)
            return;
        const lv_roller_t *roller = (const lv_roller_t *)wheel;
        int center = wheel->coords.y1 + lv_area_get_height(&wheel->coords) / 2 - FirstCenter(wheel);
        int next = LV_CLAMP(0, (center + RowStep() / 2) / RowStep(), roller->option_cnt - 1);
        int remaining = next - state->last_index;
        int count = lv_roller_get_option_cnt(wheel);
        if (roller->mode == LV_ROLLER_MODE_INFINITE && abs(remaining) > count / 2)
            remaining %= count;
        state->last_index = next;
        if (state->released && center == roller->sel_opt_id * RowStep())
            state->tracking = false;
        for (int step = 0; tick_callback && step < abs(remaining); ++step)
            tick_callback();
    } else if (code == LV_EVENT_PRESSED) {
        int center = wheel->coords.y1 + lv_area_get_height(&wheel->coords) / 2 - FirstCenter(wheel);
        const lv_roller_t *roller = (const lv_roller_t *)wheel;
        state->last_index = LV_CLAMP(0, (center + RowStep() / 2) / RowStep(), roller->option_cnt - 1);
        state->tracking = true;
        state->released = false;
    } else if (code == LV_EVENT_RELEASED || code == LV_EVENT_PRESS_LOST) {
        const lv_roller_t *roller = (const lv_roller_t *)wheel;
        int center = wheel->coords.y1 + lv_area_get_height(&wheel->coords) / 2 - FirstCenter(wheel);
        state->released = true;
        if (center == roller->sel_opt_id * RowStep())
            state->tracking = false;
    } else if (code == LV_EVENT_DELETE) {
        lv_mem_free(state);
    }
}

void ValueWheel_SetTickCallback(void (*tick)(void))
{
    tick_callback = tick;
}

bool ValueWheel_SetRange(lv_obj_t *wheel, uint16_t minimum, uint16_t count, bool infinite)
{
    if (!count || (unsigned)minimum + count > OPTION_LIMIT)
        return false;
    char *options = lv_mem_alloc(count * OPTION_BYTES);
    if (!options)
        return false;
    char *line = options;
    for (unsigned index = 0; index < count; ++index)
        line += snprintf(line, OPTION_BYTES + 1, "%02u%s", minimum + index, index + 1 < count ? "\n" : "");

    WheelState_t *state = lv_obj_get_user_data(wheel);
    if (state)
        *state = (WheelState_t){ .minimum = minimum };
    lv_roller_set_options(wheel, options, infinite ? LV_ROLLER_MODE_INFINITE : LV_ROLLER_MODE_NORMAL);
    lv_mem_free(options);
    return true;
}

lv_obj_t *ValueWheel_Create(lv_obj_t *parent, uint16_t minimum, uint16_t count,
                           lv_coord_t x, lv_coord_t y, bool infinite)
{
    lv_obj_t *wheel = lv_roller_create(parent);
    if (!ValueWheel_SetRange(wheel, minimum, count, infinite)) {
        lv_obj_del(wheel);
        return NULL;
    }
    lv_obj_set_style_bg_opa(wheel, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_border_width(wheel, 0, LV_PART_MAIN);
    lv_obj_set_style_pad_all(wheel, 0, LV_PART_MAIN);
    lv_obj_set_style_text_font(wheel, &lv_font_montserrat_20, LV_PART_MAIN);
    lv_obj_set_style_text_font(wheel, &lv_font_montserrat_20, LV_PART_SELECTED);
    lv_obj_set_style_text_line_space(wheel, LINE_SPACE, LV_PART_MAIN);
    lv_obj_set_style_text_line_space(wheel, LINE_SPACE, LV_PART_SELECTED);
    lv_obj_set_style_bg_opa(wheel, LV_OPA_TRANSP, LV_PART_SELECTED);
    lv_obj_set_pos(wheel, x - VALUE_WHEEL_WIDTH / 2, y - VALUE_WHEEL_HEIGHT / 2);
    lv_obj_set_size(wheel, VALUE_WHEEL_WIDTH, VALUE_WHEEL_HEIGHT);
    lv_obj_add_event_cb(wheel, WheelFlingSample, LV_EVENT_PRESSING, NULL);
    lv_obj_add_event_cb(wheel, WheelFlingAfter, LV_EVENT_RELEASED, NULL);

    WheelState_t *state = PrepareDigits() ? lv_mem_alloc(sizeof(*state)) : NULL;
    if (state) {
        *state = (WheelState_t){ .minimum = minimum };
        lv_obj_set_user_data(wheel, state);
        lv_obj_set_style_text_opa(wheel, LV_OPA_TRANSP, LV_PART_MAIN);
        lv_obj_set_style_text_opa(wheel, LV_OPA_TRANSP, LV_PART_SELECTED);
        lv_obj_add_event_cb(wheel, WheelEvent, LV_EVENT_ALL, state);
    } else {
        MediaStyle(wheel, MEDIA_MUTED, LV_STYLE_TEXT_COLOR, LV_PART_MAIN);
        MediaStyle(wheel, MEDIA_TEXT, LV_STYLE_TEXT_COLOR, LV_PART_SELECTED);
    }
    return wheel;
}
