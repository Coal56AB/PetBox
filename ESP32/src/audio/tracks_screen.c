#include "tracks_screen.h"

#include <string.h>

#include "ui/widgets.h"

enum { TRACK_WIDTH = 254, TRACK_TEXT_WIDTH = 222, TRACK_SELECTED = 0x416765 };

static Label_t rows[AUDIO_TRACK_PAGE_SIZE]; // Подпись по номеру строки страницы
static lv_obj_t *track_buttons[AUDIO_TRACK_PAGE_SIZE]; // Кнопка по номеру строки страницы
static lv_obj_t *previous_button, *next_button;
static Label_t page_label, order_label;
static void (*change_page)(int step);
static void (*select_track)(unsigned number);
static void (*change_order)(void);
static unsigned first_track, visible_rows, page, pages;

/* Номер вычисляется по последнему показанному снимку */
static void Select(lv_event_t *event)
{
    unsigned row = (unsigned)(uintptr_t)lv_event_get_user_data(event);
    if (row < visible_rows && select_track)
        select_track(first_track + row);
}

static void Step(lv_event_t *event)
{
    int step = (int)(intptr_t)lv_event_get_user_data(event);
    if (change_page && ((step < 0 && page > 1) || (step > 0 && page < pages)))
        change_page(step);
}

/* Интерфейс ждет новый порядок от владельца воспроизведения */
static void CycleOrder(lv_event_t *event)
{
    (void)event;
    if (change_order)
        change_order();
}

static lv_obj_t *PageButton(lv_obj_t *root, int x, const char *caption, int step)
{
    lv_obj_t *label = Ui_Button(root, x, 303, 52, caption);
    lv_obj_t *button = lv_obj_get_parent(label);
    lv_obj_set_style_bg_color(button, lv_color_hex(BACKGROUND), LV_STATE_DISABLED);
    lv_obj_set_style_text_color(label, lv_color_hex(0x7d969c), LV_STATE_DISABLED);
    lv_obj_add_event_cb(button, Step, LV_EVENT_CLICKED, (void *)(intptr_t)step);
    return button;
}

void TracksScreen_Build(lv_obj_t *root, void (*page_step)(int step), void (*choose)(unsigned one_based_number),
    void (*cycle_order)(void))
{
    change_page = page_step;
    select_track = choose;
    change_order = cycle_order;
    lv_obj_t *title = Ui_Label(root, 50, 104, "Музыка");
    lv_obj_set_x(title, -64);
    order_label.object = Ui_Button(root, 226, 50, 128, "");
    lv_obj_t *order_button = lv_obj_get_parent(order_label.object);
    lv_obj_set_height(order_button, 34);
    lv_obj_set_y(order_button, 33);
    lv_obj_set_style_bg_color(order_button, lv_color_hex(TRACK_SELECTED), LV_STATE_CHECKED);
    lv_obj_add_event_cb(order_button, CycleOrder, LV_EVENT_CLICKED, NULL);
    for (unsigned row = 0; row < AUDIO_TRACK_PAGE_SIZE; ++row) {
        lv_obj_t *label = Ui_Button(root, 180, 95 + (int)row * 51, TRACK_WIDTH, "");
        lv_obj_t *button = lv_obj_get_parent(label);
        lv_obj_set_width(label, TRACK_TEXT_WIDTH);
        lv_obj_set_style_text_align(label, LV_TEXT_ALIGN_LEFT, 0);
        lv_label_set_long_mode(label, LV_LABEL_LONG_CLIP);
        lv_obj_set_style_bg_color(button, lv_color_hex(TRACK_SELECTED), LV_STATE_CHECKED);
        lv_obj_add_event_cb(button, Select, LV_EVENT_CLICKED, (void *)(uintptr_t)row);
        rows[row].object = label;
        track_buttons[row] = button;
        lv_obj_add_flag(button, LV_OBJ_FLAG_HIDDEN);
    }
    previous_button = PageButton(root, 101, "<", -1);
    next_button = PageButton(root, 259, ">", 1);
    page_label.object = Ui_Label(root, 303, 100, "");
    lv_obj_add_flag(previous_button, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(next_button, LV_OBJ_FLAG_HIDDEN);
}

void TracksScreen_Order(PlayOrder_t order)
{
    static const char *const names[PLAY_ORDER_COUNT] = { "Один", "Повтор", "Случайно" }; // Подпись по режиму
    if ((unsigned)order >= PLAY_ORDER_COUNT)
        return;
    lv_obj_t *button = lv_obj_get_parent(order_label.object);
    if (order == PLAY_ORDER_SINGLE)
        lv_obj_clear_state(button, LV_STATE_CHECKED);
    else
        lv_obj_add_state(button, LV_STATE_CHECKED);
    Ui_Text(&order_label, "%s", names[order]);
}

void TracksScreen_Selected(unsigned selected)
{
    for (unsigned row = 0; row < visible_rows; ++row) {
        lv_obj_t *button = track_buttons[row];
        if (first_track + row == selected)
            lv_obj_add_state(button, LV_STATE_CHECKED);
        else
            lv_obj_clear_state(button, LV_STATE_CHECKED);
    }
}

/* При обрезке многобайтный символ целиком уступает место троеточию */
static void ShowTitle(Label_t *label, const char title[AUDIO_TRACK_TITLE_BYTES])
{
    char text[AUDIO_TRACK_TITLE_BYTES + 4] = {0}; // Байты названия и место для троеточия
    size_t length = 0;
    for (; length < AUDIO_TRACK_TITLE_BYTES && title[length]; ++length)
        text[length] = (unsigned char)title[length] < ' ' ? ' ' : title[length];
    if (!length) {
        Ui_Text(label, "Без названия");
        return;
    }

    const lv_font_t *font = lv_obj_get_style_text_font(label->object, LV_PART_MAIN);
    int spacing = lv_obj_get_style_text_letter_space(label->object, LV_PART_MAIN);
    if (lv_txt_get_width(text, (uint32_t)length, font, spacing, LV_TEXT_FLAG_NONE) > TRACK_TEXT_WIDTH) {
        int width = 0;
        int dots = lv_txt_get_width("...", 3, font, spacing, LV_TEXT_FLAG_NONE);
        uint32_t cut = 0, position = 0;
        while (position < length) {
            uint32_t letter = _lv_txt_encoded_next(text, &position);
            if (position > length || width + lv_font_get_glyph_width(font, letter, '.') + spacing + dots > TRACK_TEXT_WIDTH)
                break;
            cut = position;
            uint32_t peek = position;
            uint32_t next = _lv_txt_encoded_next(text, &peek);
            width += lv_font_get_glyph_width(font, letter, next) + spacing;
        }
        memcpy(text + cut, "...", 4);
    }
    Ui_Text(label, "%s", text);
}

static void PageArrow(lv_obj_t *button, bool enabled)
{
    if (pages <= 1 || !page)
        lv_obj_add_flag(button, LV_OBJ_FLAG_HIDDEN);
    else
        lv_obj_clear_flag(button, LV_OBJ_FLAG_HIDDEN);
    lv_obj_t *label = lv_obj_get_child(button, 0);
    if (enabled) {
        lv_obj_clear_state(button, LV_STATE_DISABLED);
        lv_obj_clear_state(label, LV_STATE_DISABLED);
    }
    else {
        lv_obj_add_state(button, LV_STATE_DISABLED);
        lv_obj_add_state(label, LV_STATE_DISABLED);
    }
}

void TracksScreen_Show(unsigned first, unsigned total, unsigned selected,
    const char titles[AUDIO_TRACK_PAGE_SIZE][AUDIO_TRACK_TITLE_BYTES])
{
    first_track = first;
    visible_rows = first && first <= total ? LV_MIN(total - first + 1, (unsigned)AUDIO_TRACK_PAGE_SIZE) : 0;
    pages = total ? (total - 1) / AUDIO_TRACK_PAGE_SIZE + 1 : 0;
    page = visible_rows ? (first - 1) / AUDIO_TRACK_PAGE_SIZE + 1 : 0;

    for (unsigned row = 0; row < AUDIO_TRACK_PAGE_SIZE; ++row) {
        lv_obj_t *button = track_buttons[row];
        if (row >= visible_rows) {
            lv_obj_add_flag(button, LV_OBJ_FLAG_HIDDEN);
            continue;
        }
        lv_obj_clear_flag(button, LV_OBJ_FLAG_HIDDEN);
        ShowTitle(&rows[row], titles[row]);
    }
    TracksScreen_Selected(selected);

    PageArrow(previous_button, page > 1);
    PageArrow(next_button, page && page < pages);
    if (pages > 1 && page)
        Ui_Text(&page_label, "%u / %u", page, pages);
    else
        Ui_Text(&page_label, "");
}
