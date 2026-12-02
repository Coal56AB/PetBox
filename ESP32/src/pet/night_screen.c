#include "night_screen.h"

#include "ui/widgets.h"

typedef enum { START_HOUR, START_MINUTE, END_HOUR, END_MINUTE, FIELD_COUNT, LESS, MORE, SAVE } NightAction_t;

static Label_t numbers[FIELD_COUNT]; // Подпись по редактируемому полю
static unsigned values[FIELD_COUNT]; // Часы или минуты по редактируемому полю
static Label_t disabled;
static NightAction_t field;
static bool (*allowed)(void);
static void (*save_draft)(unsigned start, unsigned end);

/* Выбранное число выделяется цветом, одинаковые границы отключают интервал. */
static void Refresh(void)
{
    for (unsigned index = 0; index < FIELD_COUNT; ++index) {
        Ui_Text(&numbers[index], "%02u", values[index]);
        lv_obj_t *button = lv_obj_get_parent(numbers[index].object);
        if (index == (unsigned)field)
            lv_obj_add_state(button, LV_STATE_CHECKED);
        else
            lv_obj_clear_state(button, LV_STATE_CHECKED);
    }
    Ui_Text(&disabled, "%s", values[START_HOUR] == values[END_HOUR] &&
        values[START_MINUTE] == values[END_MINUTE] ? "Выкл." : "");
}

/* Касание числа выбирает поле, удержание стрелки повторяет изменение. */
static void Edit(lv_event_t *event)
{
    if (!allowed())
        return;
    NightAction_t action = (NightAction_t)(uintptr_t)lv_event_get_user_data(event);
    if (action == SAVE) {
        save_draft(values[START_HOUR] * 60 + values[START_MINUTE], values[END_HOUR] * 60 + values[END_MINUTE]);
        return;
    }
    if (action < FIELD_COUNT)
        field = action;
    else {
        unsigned limit = field == START_HOUR || field == END_HOUR ? 24 : 60;
        values[field] = (values[field] + (action == MORE ? 1 : limit - 1)) % limit;
    }
    Refresh();
}

/* Все кнопки используют общую геометрию касания и подсветку выбора. */
static lv_obj_t *Button(lv_obj_t *root, int x, int y, int width, const char *caption, NightAction_t action)
{
    lv_obj_t *label = Ui_Button(root, x, y, width, caption);
    lv_obj_t *button = lv_obj_get_parent(label);
    void *argument = (void *)(uintptr_t)action;
    if (action == LESS || action == MORE) {
        lv_obj_add_event_cb(button, Edit, LV_EVENT_SHORT_CLICKED, argument);
        lv_obj_add_event_cb(button, Edit, LV_EVENT_LONG_PRESSED, argument);
        lv_obj_add_event_cb(button, Edit, LV_EVENT_LONG_PRESSED_REPEAT, argument);
    }
    else
        lv_obj_add_event_cb(button, Edit, LV_EVENT_CLICKED, argument);
    if (action < FIELD_COUNT)
        lv_obj_set_style_bg_color(button, lv_color_hex(0x416765), LV_STATE_CHECKED);
    return label;
}

/* Две строки показывают обе границы одновременно. */
void NightScreen_Build(lv_obj_t *root, bool (*input_allowed)(void), void (*save)(unsigned start, unsigned end))
{
    allowed = input_allowed;
    save_draft = save;
    Ui_Label(root, 34, 196, "Ночной режим");
    disabled.object = Ui_Label(root, 62, 120, "");
    lv_obj_set_style_text_color(disabled.object, lv_color_hex(MINT), 0);
    for (unsigned row = 0; row < 2; ++row) {
        int y = 110 + 56 * (int)row;
        lv_obj_t *label = Ui_Label(root, y, 56, row ? "До" : "С");
        lv_obj_set_x(label, -80);
        label = Ui_Label(root, y, 18, ":");
        lv_obj_set_x(label, 22);
        numbers[2 * row].object = Button(root, 167, y, 55, "", (NightAction_t)(2 * row));
        numbers[2 * row + 1].object = Button(root, 237, y, 55, "", (NightAction_t)(2 * row + 1));
    }
    Button(root, 120, 236, 65, "-", LESS);
    Button(root, 240, 236, 65, "+", MORE);
    Button(root, 180, 292, 152, "Готово", SAVE);
}

void NightScreen_Open(unsigned start, unsigned end)
{
    values[START_HOUR] = start / 60;
    values[START_MINUTE] = start % 60;
    values[END_HOUR] = end / 60;
    values[END_MINUTE] = end % 60;
    field = START_HOUR;
    Refresh();
}
