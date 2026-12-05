#include "tracks_screen.h"

#include <string.h>

#include "ui/widgets.h"

enum { TRACK_WIDTH = 254, TRACK_TEXT_WIDTH = 222 };
enum { TAB_STRIP_WIDTH = 246, TAB_WIDTH = 158, TAB_GAP = 12, TAB_HEIGHT = 38,
    TAB_CENTER_X = (TAB_STRIP_WIDTH - TAB_WIDTH) / 2, TAB_PITCH = TAB_WIDTH + TAB_GAP,
    TAB_SLIDE_MS = 190, TAB_TEXT_FADE_PX = 42, LIST_SLIDE_PX = 26, LIST_TOP = 112, LIST_HEIGHT = 168 };

static Label_t rows[AUDIO_TRACK_PAGE_SIZE]; // Подпись по номеру строки страницы
static lv_obj_t *track_buttons[AUDIO_TRACK_PAGE_SIZE]; // Кнопка по номеру строки страницы
static lv_obj_t *previous_button, *next_button;
static lv_obj_t *tab_strip, *saved_tab, *playlists_tab; // Видимое окно и вкладки библиотеки
static lv_obj_t *track_list; // Единственный список, сдвигаемый внутри окна
static Label_t page_label, title_label, status_label;
static void (*change_page)(int step);
static void (*select_track)(unsigned number);
static void (*change_tab)(TracksView_t view);
static void (*go_back)(void);
static unsigned first_track, visible_rows, page, pages;
static TracksView_t current_view; // Назначение, выбранное владельцем экрана
static int32_t tab_x, list_x; // Текущие горизонтальные положения в пикселях

static void PlaceList(void *object, int32_t x)
{
    list_x = x;
    lv_obj_set_x(object, (lv_coord_t)x);
}

/* Номер вычисляется по последнему показанному снимку */
static void Select(lv_event_t *event)
{
    unsigned row = (unsigned)(uintptr_t)lv_event_get_user_data(event);
    if (!list_x && row < visible_rows && select_track)
        select_track(first_track + row);
}

static void Step(lv_event_t *event)
{
    int step = (int)(intptr_t)lv_event_get_user_data(event);
    if (!list_x && change_page && ((step < 0 && page > 1) || (step > 0 && page < pages)))
        change_page(step);
}

static lv_obj_t *PageButton(lv_obj_t *root, int x, const char *caption, int step)
{
    lv_obj_t *label = Ui_Button(root, x, 305, 44, caption);
    lv_obj_t *button = lv_obj_get_parent(label);
    Ui_ThemeStyle(button, UI_TONE_SCREEN, LV_STATE_DISABLED);
    Ui_ThemeStyle(label, UI_TONE_MUTED, LV_STATE_DISABLED);
    lv_obj_add_event_cb(button, Step, LV_EVENT_CLICKED, (void *)(intptr_t)step);
    return button;
}

/* Вкладка передает намерение владельцу интерфейса. */
static void Tab(lv_event_t *event)
{
    change_tab((TracksView_t)(uintptr_t)lv_event_get_user_data(event));
}

static void Back(lv_event_t *event)
{
    (void)event;
    go_back();
}

static void Visible(lv_obj_t *object, bool visible)
{
    if (visible)
        lv_obj_clear_flag(object, LV_OBJ_FLAG_HIDDEN);
    else
        lv_obj_add_flag(object, LV_OBJ_FLAG_HIDDEN);
}

/* Названия плавно затухают у боковых границ окна. */
static void PositionTab(lv_obj_t *tab, int32_t x, bool active)
{
    lv_obj_set_x(tab, (lv_coord_t)x);
    int32_t center = x + TAB_WIDTH / 2;
    int32_t edge = LV_MIN(center, TAB_STRIP_WIDTH - center);
    lv_opa_t opacity = (lv_opa_t)(LV_CLAMP(0, edge, TAB_TEXT_FADE_PX) * LV_OPA_COVER / TAB_TEXT_FADE_PX);
    lv_obj_t *label = lv_obj_get_child(tab, 0);
    lv_obj_set_style_text_opa(label, opacity, LV_PART_MAIN);
    Visible(label, opacity != LV_OPA_TRANSP);
    if (active)
        lv_obj_add_state(tab, LV_STATE_CHECKED);
    else
        lv_obj_clear_state(tab, LV_STATE_CHECKED);
}

static void PlaceTabs(void *object, int32_t x)
{
    (void)object;
    tab_x = x;
    bool saved_active = x > TAB_CENTER_X - TAB_PITCH / 2;
    PositionTab(saved_tab, x, saved_active);
    PositionTab(playlists_tab, x + TAB_PITCH, !saved_active);
}

/* Обратный жест берет фактическую позицию незавершенного перехода. */
static void Slide(lv_obj_t *object, lv_anim_exec_xcb_t place, int32_t from, int32_t to)
{
    lv_anim_del(object, place);
    if (from == to) {
        place(object, to);
        return;
    }
    lv_anim_t movement;
    lv_anim_init(&movement);
    lv_anim_set_var(&movement, object);
    lv_anim_set_exec_cb(&movement, place);
    lv_anim_set_values(&movement, from, to);
    lv_anim_set_time(&movement, TAB_SLIDE_MS);
    lv_anim_set_path_cb(&movement, lv_anim_path_ease_in_out);
    lv_anim_start(&movement);
}

void TracksScreen_Build(lv_obj_t *root, void (*page_step)(int step), void (*choose)(unsigned one_based_number),
    void (*switch_tab)(TracksView_t view), void (*back)(void))
{
    change_page = page_step;
    select_track = choose;
    change_tab = switch_tab;
    go_back = back;
    title_label.object = Ui_Label(root, 82, 244, "");
    lv_label_set_long_mode(title_label.object, LV_LABEL_LONG_SCROLL);
    tab_strip = lv_obj_create(root);
    lv_obj_remove_style_all(tab_strip);
    lv_obj_set_size(tab_strip, TAB_STRIP_WIDTH, TAB_HEIGHT);
    lv_obj_align(tab_strip, LV_ALIGN_TOP_MID, 0, 60);
    lv_obj_clear_flag(tab_strip, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    saved_tab = lv_obj_get_parent(Ui_Button(tab_strip, TAB_STRIP_WIDTH / 2, 21, TAB_WIDTH, "Сохранённые"));
    playlists_tab = lv_obj_get_parent(Ui_Button(tab_strip, TAB_STRIP_WIDTH / 2, 21, TAB_WIDTH, "Плейлисты"));
    lv_obj_set_height(saved_tab, TAB_HEIGHT);
    lv_obj_set_height(playlists_tab, TAB_HEIGHT);
    lv_obj_add_event_cb(saved_tab, Tab, LV_EVENT_CLICKED, (void *)(uintptr_t)TRACKS_SAVED);
    lv_obj_add_event_cb(playlists_tab, Tab, LV_EVENT_CLICKED, (void *)(uintptr_t)TRACKS_PLAYLISTS);
    lv_obj_t *list_window = lv_obj_create(root);
    lv_obj_remove_style_all(list_window);
    lv_obj_set_size(list_window, 360, LIST_HEIGHT);
    lv_obj_set_pos(list_window, 0, LIST_TOP);
    lv_obj_clear_flag(list_window, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    track_list = lv_obj_create(list_window);
    lv_obj_remove_style_all(track_list);
    lv_obj_set_size(track_list, 360, LIST_HEIGHT);
    lv_obj_clear_flag(track_list, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    status_label.object = Ui_Label(track_list, 180 - LIST_TOP, 238, "");
    Ui_ThemeStyle(status_label.object, UI_TONE_MUTED, LV_PART_MAIN);
    for (unsigned row = 0; row < AUDIO_TRACK_PAGE_SIZE; ++row) {
        int center_y = 135 + (int)row * 41 - LIST_TOP;
        lv_obj_t *label = Ui_Button(track_list, 180, center_y, TRACK_WIDTH, "");
        lv_obj_t *button = lv_obj_get_parent(label);
        lv_obj_set_y(button, center_y - 19);
        lv_obj_set_height(button, 38);
        lv_obj_set_width(label, TRACK_TEXT_WIDTH);
        lv_obj_set_style_text_align(label, LV_TEXT_ALIGN_LEFT, 0);
        lv_label_set_long_mode(label, LV_LABEL_LONG_CLIP);
        lv_obj_add_event_cb(button, Select, LV_EVENT_CLICKED, (void *)(uintptr_t)row);
        rows[row].object = label;
        track_buttons[row] = button;
        lv_obj_add_flag(button, LV_OBJ_FLAG_HIDDEN);
    }
    previous_button = PageButton(root, 112, "<", -1);
    next_button = PageButton(root, 248, ">", 1);
    lv_obj_t *back_button = lv_obj_get_parent(Ui_Button(root, 180, 305, 86, "Назад"));
    lv_obj_add_event_cb(back_button, Back, LV_EVENT_CLICKED, NULL);
    page_label.object = Ui_Label(root, 339, 110, "");
    Ui_ThemeStyle(page_label.object, UI_TONE_MUTED, LV_PART_MAIN);
    lv_obj_add_flag(previous_button, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(next_button, LV_OBJ_FLAG_HIDDEN);
    current_view = TRACKS_LOCAL;
    TracksScreen_View(current_view, "", false);
}

/* Вкладки уступают строку названию открытого плейлиста. */
void TracksScreen_View(TracksView_t view, const char *name, bool animate)
{
    bool tabs = view == TRACKS_SAVED || view == TRACKS_PLAYLISTS;
    bool previous_tabs = current_view == TRACKS_SAVED || current_view == TRACKS_PLAYLISTS;
    Visible(tab_strip, tabs);
    Visible(title_label.object, !tabs);
    int32_t destination = view == TRACKS_PLAYLISTS ? TAB_CENTER_X - TAB_PITCH : TAB_CENTER_X;
    if (animate && tabs && previous_tabs && view != current_view) {
        int32_t incoming = view == TRACKS_PLAYLISTS ? LIST_SLIDE_PX : -LIST_SLIDE_PX;
        Slide(tab_strip, PlaceTabs, tab_x, destination);
        Slide(track_list, PlaceList, list_x ? list_x : incoming, 0);
    }
    else {
        lv_anim_del(tab_strip, PlaceTabs);
        lv_anim_del(track_list, PlaceList);
        PlaceTabs(tab_strip, destination);
        PlaceList(track_list, 0);
    }
    current_view = view;
    Ui_Text(&title_label, "%s", view == TRACKS_LOCAL ? "Треки" : *name ? name : "Плейлист");
}

/* Состояние пустого списка не перекрывает строки. */
void TracksScreen_Status(const char *text)
{
    Ui_Text(&status_label, "%s", text);
    Visible(status_label.object, *text != '\0');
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
