#include "tracks_screen.h"

#include <string.h>

#include "ui/widgets.h"
#include "ui/media_layout.h"
#include "tracks_assets.inc"

enum { TRACK_WIDTH = 250, TRACK_TEXT_WIDTH = 194, TRACK_X = 55 };
enum { TITLE_Y = 35, TAB_TOP = 59, TAB_STRIP_WIDTH = 242, TAB_HEIGHT = 40,
    TAB_SLIDE_MS = 190, LIST_SLIDE_PX = 26, LIST_TOP = TAB_TOP + TAB_HEIGHT + 9, LIST_BOTTOM = 360,
    LIST_HEIGHT = LIST_BOTTOM - LIST_TOP, LIST_READABLE_HEIGHT = 310 - LIST_TOP };
enum { ROW_STEP = 45, ROW_HEIGHT = 39, SPACIOUS_STEP = 57, SPACIOUS_HEIGHT = 50,
    TRACK_ROW_COUNT = (LIST_HEIGHT + ROW_STEP - 1) / ROW_STEP + 1 };
enum { SCROLL_X = 311, SCROLL_Y = LIST_TOP + 2 };
enum { FLING_MIN_PX_S = 480, FLING_MAX_PX_S = 5800, FLING_MIN_MS = 320, FLING_MAX_MS = 1400 };

typedef struct {
    lv_obj_t *button, *icon; // Переиспользуемые карточка и значок
    Label_t title;          // Название текущей строки
    unsigned number;       // Номер композиции от единицы либо ноль
    unsigned pressed;      // Номер композиции в момент нажатия
} TrackRow_t;

static TrackRow_t rows[TRACK_ROW_COUNT]; // Карточки по позиции в видимой области
static lv_obj_t *retry_button, *scroll_thumb, *track_scroll, *list_spacer;
static lv_obj_t *tab_strip, *saved_tab_button, *playlists_tab_button, *saved_mask, *playlists_mask;
static lv_obj_t *track_list; // Общая область со сдвигом при смене вкладки
static Label_t title_label, status_label;
static void (*report_visible)(unsigned first, unsigned last);
static void (*select_track)(unsigned number);
static void (*change_tab)(TracksView_t view);
static void (*retry_page)(void);
static const char *(*track_title)(unsigned number);
static unsigned track_total, selected_track;
static unsigned first_visible, last_visible; // Предыдущая видимая область в номерах строк
static int last_scroll; // Предыдущее вертикальное смещение, пиксели
static TracksView_t current_view;
static int32_t list_x; // Положение общего списка по горизонтали, пиксели
static bool brake_touch; // Первое касание гасит инерцию без выбора строки

static void PlaceList(void *object, int32_t x)
{
    list_x = x;
    lv_obj_set_x(object, (lv_coord_t)x);
}

/* Прокрутка переиспользует карточку, поэтому нажатие запоминает номер строки. */
static void Select(lv_event_t *event)
{
    TrackRow_t *row = lv_event_get_user_data(event);
    bool available = row->number && !lv_obj_has_state(row->button, LV_STATE_DISABLED);
    if (lv_event_get_code(event) == LV_EVENT_PRESSED) {
        row->pressed = available ? row->number : 0;
        return;
    }
    if (!brake_touch && !list_x && available && row->number == row->pressed && select_track)
        select_track(row->number);
}

/* Вкладка передает намерение владельцу интерфейса. */
static void Tab(lv_event_t *event)
{
    if (change_tab)
        change_tab((TracksView_t)(uintptr_t)lv_event_get_user_data(event));
}

static void Visible(lv_obj_t *object, bool visible)
{
    if (visible)
        lv_obj_clear_flag(object, LV_OBJ_FLAG_HIDDEN);
    else
        lv_obj_add_flag(object, LV_OBJ_FLAG_HIDDEN);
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

static void Retry(lv_event_t *event)
{
    (void)event;
    if (retry_page)
        retry_page();
}

static void Scrolled(lv_event_t *event);

void TracksScreen_Build(lv_obj_t *root, void (*visible)(unsigned first, unsigned last), void (*choose)(unsigned one_based_number),
    void (*switch_tab)(TracksView_t view), void (*retry)(void))
{
    report_visible = visible;
    select_track = choose;
    change_tab = switch_tab;
    retry_page = retry;
    MediaColor(root, MEDIA_BACKGROUND);
    MediaMask(root, 180, TITLE_Y, &library_title, MEDIA_TEXT);
    title_label.object = Ui_Label(root, TAB_TOP + TAB_HEIGHT / 2, 226, "");
    MediaLabel(title_label.object, &petbox_ui_font, MEDIA_MUTED);
    lv_label_set_long_mode(title_label.object, LV_LABEL_LONG_SCROLL);
    tab_strip = MediaShape(root, 59, TAB_TOP, TAB_STRIP_WIDTH, TAB_HEIGHT, 20, MEDIA_SURFACE);
    saved_tab_button = MediaShape(tab_strip, 2, 2, 130, 36, 18, MEDIA_SELECTED);
    playlists_tab_button = MediaShape(tab_strip, 132, 2, 108, 36, 18, MEDIA_SELECTED);
    lv_obj_add_flag(saved_tab_button, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(playlists_tab_button, LV_OBJ_FLAG_CLICKABLE);
    saved_mask = MediaMask(saved_tab_button, 65, 18, &saved_tab, MEDIA_MUTED);
    playlists_mask = MediaMask(playlists_tab_button, 54, 18, &playlists_tab, MEDIA_MUTED);
    MediaStyle(saved_mask, MEDIA_TEXT, LV_STYLE_IMG_RECOLOR, LV_STATE_CHECKED);
    MediaStyle(playlists_mask, MEDIA_TEXT, LV_STYLE_IMG_RECOLOR, LV_STATE_CHECKED);
    lv_obj_add_event_cb(saved_tab_button, Tab, LV_EVENT_CLICKED, (void *)(uintptr_t)TRACKS_SAVED);
    lv_obj_add_event_cb(playlists_tab_button, Tab, LV_EVENT_CLICKED, (void *)(uintptr_t)TRACKS_PLAYLISTS);
    lv_obj_t *list_window = lv_obj_create(root);
    lv_obj_remove_style_all(list_window);
    lv_obj_set_size(list_window, 360, LIST_HEIGHT);
    lv_obj_set_pos(list_window, 0, LIST_TOP);
    lv_obj_clear_flag(list_window, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    track_list = lv_obj_create(list_window);
    lv_obj_remove_style_all(track_list);
    lv_obj_set_size(track_list, 360, LIST_HEIGHT);
    lv_obj_clear_flag(track_list, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    track_scroll = lv_obj_create(track_list);
    lv_obj_remove_style_all(track_scroll);
    lv_obj_set_pos(track_scroll, TRACK_X, 0);
    lv_obj_set_size(track_scroll, TRACK_WIDTH, LIST_HEIGHT);
    lv_obj_add_flag(track_scroll, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    lv_obj_clear_flag(track_scroll, LV_OBJ_FLAG_SCROLL_ELASTIC | LV_OBJ_FLAG_SCROLL_CHAIN_VER |
        LV_OBJ_FLAG_SCROLL_MOMENTUM);
    lv_obj_set_scroll_dir(track_scroll, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(track_scroll, LV_SCROLLBAR_MODE_OFF);
    list_spacer = lv_obj_create(track_scroll);
    lv_obj_remove_style_all(list_spacer);
    lv_obj_clear_flag(list_spacer, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_pos(list_spacer, 0, 0);
    lv_obj_set_size(list_spacer, 1, 1);
    lv_obj_add_event_cb(track_scroll, Scrolled, LV_EVENT_SCROLL, NULL);

    status_label.object = Ui_Label(track_list, 180 - LIST_TOP, 238, "");
    MediaLabel(status_label.object, &petbox_ui_font, MEDIA_MUTED);
    retry_button = MediaShape(track_list, 112, 213 - LIST_TOP, 136, 42, 21, MEDIA_SELECTED);
    lv_obj_add_flag(retry_button, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(retry_button, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_event_cb(retry_button, Retry, LV_EVENT_CLICKED, NULL);
    lv_obj_t *retry_label = lv_label_create(retry_button);
    MediaLabel(retry_label, &petbox_ui_font, MEDIA_TEXT);
    lv_label_set_text_static(retry_label, "Повторить");
    lv_obj_center(retry_label);
    for (unsigned index = 0; index < TRACK_ROW_COUNT; ++index) {
        TrackRow_t *row = &rows[index];
        lv_obj_t *button = MediaShape(track_scroll, 0, 0, TRACK_WIDTH, ROW_HEIGHT, 17, MEDIA_SURFACE);
        row->button = button;
        lv_obj_add_flag(button, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_HIDDEN);
        row->icon = MediaMask(button, 23, 19, &music_note_icon, MEDIA_MUTED);
        MediaStyle(button, MEDIA_SELECTED, LV_STYLE_BG_COLOR, LV_STATE_CHECKED);
        MediaStyle(row->icon, MEDIA_ACCENT, LV_STYLE_IMG_RECOLOR, LV_STATE_CHECKED);
        lv_obj_t *label = lv_label_create(button);
        lv_obj_set_width(label, TRACK_TEXT_WIDTH);
        lv_obj_set_style_text_align(label, LV_TEXT_ALIGN_LEFT, 0);
        MediaLabel(label, &petbox_ui_font, MEDIA_TEXT);
        lv_label_set_long_mode(label, LV_LABEL_LONG_CLIP);
        lv_obj_align(label, LV_ALIGN_LEFT_MID, 44, 0);
        lv_obj_add_event_cb(button, Select, LV_EVENT_PRESSED, row);
        lv_obj_add_event_cb(button, Select, LV_EVENT_CLICKED, row);
        row->title.object = label;
    }
    scroll_thumb = MediaScrollIndicator(root, SCROLL_X, SCROLL_Y);
    current_view = TRACKS_LOCAL;
    TracksScreen_View(current_view, "", false);
}

/* Вкладки уступают строку названию открытого плейлиста. */
void TracksScreen_View(TracksView_t view, const char *name, bool animate)
{
    TracksScreen_StopFling();
    bool tabs = view == TRACKS_SAVED || view == TRACKS_PLAYLISTS;
    bool previous_tabs = current_view == TRACKS_SAVED || current_view == TRACKS_PLAYLISTS;
    Visible(tab_strip, tabs);
    Visible(title_label.object, !tabs);
    bool saved = view == TRACKS_SAVED;
    lv_obj_set_style_bg_opa(saved_tab_button, saved ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
    lv_obj_set_style_bg_opa(playlists_tab_button, saved ? LV_OPA_TRANSP : LV_OPA_COVER, 0);
    if (saved) {
        lv_obj_add_state(saved_mask, LV_STATE_CHECKED);
        lv_obj_clear_state(playlists_mask, LV_STATE_CHECKED);
    } else {
        lv_obj_clear_state(saved_mask, LV_STATE_CHECKED);
        lv_obj_add_state(playlists_mask, LV_STATE_CHECKED);
    }
    if (animate && tabs && previous_tabs && view != current_view) {
        int32_t incoming = view == TRACKS_PLAYLISTS ? LIST_SLIDE_PX : -LIST_SLIDE_PX;
        Slide(track_list, PlaceList, list_x ? list_x : incoming, 0);
    }
    else {
        lv_anim_del(track_list, PlaceList);
        PlaceList(track_list, 0);
    }
    current_view = view;
    TracksScreen_Show(0, 0, NULL);
    Ui_Text(&title_label, "%s", view == TRACKS_LOCAL ? "" : *name ? name : "Плейлист");
}

/* Состояние пустого списка не перекрывает строки. */
static void SetStatus(const char *text, bool retry)
{
    Ui_Text(&status_label, "%s", text);
    Visible(status_label.object, *text != '\0');
    Visible(retry_button, retry);
}

void TracksScreen_Status(const char *text)
{
    SetStatus(text, false);
}

void TracksScreen_Error(const char *text)
{
    SetStatus(text, true);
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

/* Три плейлиста сохраняют увеличенные карточки согласованного макета. */
static bool Spacious(void)
{
    return current_view == TRACKS_PLAYLISTS && track_total <= 3;
}

static int RowStep(void)
{
    return Spacious() ? SPACIOUS_STEP : ROW_STEP;
}

static int RowHeight(void)
{
    return Spacious() ? SPACIOUS_HEIGHT : ROW_HEIGHT;
}

static int ContentHeight(void)
{
    int rows_height = track_total ? (track_total - 1) * RowStep() + RowHeight() : 0;
    /* Нижний отступ поднимает последнюю карточку целиком внутрь круга. */
    return rows_height > LIST_READABLE_HEIGHT ? rows_height + LIST_HEIGHT - LIST_READABLE_HEIGHT : rows_height;
}

static void BindRow(TrackRow_t *row, unsigned number, int step, int height)
{
    if (row->number != number)
        row->pressed = 0;
    row->number = number;
    Visible(row->button, number != 0);
    if (!number)
        return;

    lv_obj_set_y(row->button, (number - 1) * step);
    lv_obj_set_height(row->button, height);
    const char *title = track_title ? track_title(number) : NULL;
    Visible(row->icon, title != NULL);
    if (!title) {
        lv_obj_add_state(row->button, LV_STATE_DISABLED);
        lv_obj_clear_state(row->button, LV_STATE_CHECKED);
        Ui_Text(&row->title, "");
        return;
    }

    lv_obj_clear_state(row->button, LV_STATE_DISABLED);
    if (number == selected_track) {
        lv_obj_add_state(row->button, LV_STATE_CHECKED);
        lv_obj_add_state(row->icon, LV_STATE_CHECKED);
    } else {
        lv_obj_clear_state(row->button, LV_STATE_CHECKED);
        lv_obj_clear_state(row->icon, LV_STATE_CHECKED);
    }
    const lv_img_dsc_t *icon = number == selected_track ? &levels_icon :
        current_view == TRACKS_PLAYLISTS ? &playlist_icon : &music_note_icon;
    if (lv_img_get_src(row->icon) != icon)
        lv_img_set_src(row->icon, icon);
    lv_obj_set_pos(row->icon, 23 - icon->header.w / 2, height / 2 - icon->header.h / 2);
    ShowTitle(&row->title, title);
}

/* Карточки сопоставляются с абсолютными строками без выделения памяти при прокрутке. */
static void RefreshRows(bool force)
{
    int content = ContentHeight();
    int scroll = LV_CLAMP(0, lv_obj_get_scroll_y(track_scroll), LV_MAX(0, content - LIST_HEIGHT));
    int step = RowStep(), height = RowHeight();
    unsigned first = track_total ? (unsigned)scroll / step + 1 : 0;
    unsigned last = track_total ? LV_MIN(track_total, (unsigned)(scroll + LIST_HEIGHT - 1) / step + 1) : 0;
    bool changed = first != first_visible || last != last_visible;
    bool moved = scroll != last_scroll;
    last_scroll = scroll;
    first_visible = first;
    last_visible = last;
    if (changed || force) {
        for (unsigned index = 0; index < TRACK_ROW_COUNT; ++index) {
            unsigned number = first && first + index <= last ? first + index : 0;
            BindRow(&rows[index], number, step, height);
        }
    }
    MediaScrollPosition(scroll_thumb, scroll, LIST_HEIGHT, content);
    if (moved && changed && first && report_visible)
        report_visible(first, last);
}

static void Scrolled(lv_event_t *event)
{
    (void)event;
    RefreshRows(false);
}

void TracksScreen_Show(unsigned total, unsigned selected, const char *(*title)(unsigned number))
{
    unsigned count = LV_MIN(total, (unsigned)LV_COORD_MAX / ROW_STEP);
    bool resized = count != track_total;
    track_total = count;
    selected_track = selected;
    track_title = title;
    if (resized) {
        int content = ContentHeight();
        int end = LV_MAX(0, content - LIST_HEIGHT);
        lv_obj_set_height(list_spacer, LV_MAX(1, content));
        lv_obj_update_layout(track_scroll);
        if (lv_obj_get_scroll_y(track_scroll) > end)
            lv_obj_scroll_to_y(track_scroll, end, LV_ANIM_OFF);
    }
    RefreshRows(true);
}

/* Возврат в плейлисты восстанавливает выбранную карточку внутри окна. */
void TracksScreen_ScrollTo(unsigned number)
{
    if (!number || number > track_total)
        return;
    int y = (number - 1) * RowStep();
    int current = lv_obj_get_scroll_y(track_scroll);
    int end = LV_MAX(0, ContentHeight() - LIST_HEIGHT);
    if (y < current || y + RowHeight() > current + LIST_READABLE_HEIGHT) {
        lv_obj_scroll_to_y(track_scroll, LV_MIN(y, end), LV_ANIM_OFF);
        RefreshRows(false);
    }
}

bool TracksScreen_DragAt(int x, int y, bool horizontal)
{
    return !horizontal && x >= TRACK_X && x < TRACK_X + TRACK_WIDTH && y >= LIST_TOP && y < LIST_BOTTOM;
}

static void PlaceFling(void *object, int32_t offset)
{
    lv_obj_scroll_to_y(object, offset, LV_ANIM_OFF);
}

void TracksScreen_StopFling(void)
{
    lv_anim_del(track_scroll, PlaceFling);
    brake_touch = false;
}

void TracksScreen_PointerDown(int x, int y)
{
    bool moving = lv_anim_del(track_scroll, PlaceFling);
    brake_touch = moving && TracksScreen_DragAt(x, y, false);
}

/* Дальность затухания зависит от скорости пальца перед отпусканием. */
void TracksScreen_Fling(int speed)
{
    int velocity = LV_CLAMP(-FLING_MAX_PX_S, speed, FLING_MAX_PX_S);
    int magnitude = LV_ABS(velocity);
    if (magnitude < FLING_MIN_PX_S || list_x)
        return;
    int start = lv_obj_get_scroll_y(track_scroll);
    int duration = LV_CLAMP(FLING_MIN_MS, magnitude * 3 / 5, FLING_MAX_MS);
    int distance = -velocity * duration / 3000;
    int end = LV_MAX(0, ContentHeight() - LIST_HEIGHT);
    int target = LV_CLAMP(0, start + distance, end);
    if (target == start)
        return;
    duration = LV_MAX(1, duration * LV_ABS(target - start) / LV_ABS(distance));
    lv_anim_t movement;
    lv_anim_init(&movement);
    lv_anim_set_var(&movement, track_scroll);
    lv_anim_set_exec_cb(&movement, PlaceFling);
    lv_anim_set_values(&movement, start, target);
    lv_anim_set_time(&movement, duration);
    lv_anim_set_path_cb(&movement, lv_anim_path_ease_out);
    lv_anim_start(&movement);
}
