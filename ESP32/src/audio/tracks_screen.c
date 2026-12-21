#include "tracks_screen.h"

#include <string.h>
#include "esp_heap_caps.h"

#include "ui/widgets.h"
#include "ui/media_layout.h"
#include "ui/motion.h"
#include "tracks_assets.inc"

enum { TRACK_MAX_WIDTH = 300, TRACK_MIN_WIDTH = 88, TRACK_LABEL_X = 44, TRACK_LABEL_PAD = 12,
    TRACK_RADIUS = 17, SCREEN_CENTER = 180, SCREEN_INNER_RADIUS = 174 };
enum { TRACK_FADE_START = 60, TRACK_FADE_STEP = 6, TRACK_FADE_STEPS = 16 }; // Расстояние от центра и шаг, пиксели
enum { TITLE_Y = 35, TAB_TOP = 59, TAB_STRIP_WIDTH = 242, TAB_HEIGHT = 40,
    LIST_WIDTH = 360, LIST_TOP = TAB_TOP + TAB_HEIGHT + 9, LIST_BOTTOM = 360,
    LIST_HEIGHT = LIST_BOTTOM - LIST_TOP, LIST_READABLE_HEIGHT = 310 - LIST_TOP };
enum { ROW_STEP = 45, ROW_HEIGHT = 39, SPACIOUS_STEP = 57, SPACIOUS_HEIGHT = 50,
    TRACK_ROW_COUNT = (LIST_HEIGHT + ROW_STEP - 1) / ROW_STEP + 1 };
enum { SCROLL_X = 336, SCROLL_Y = 2 };
enum { FLING_MIN_PX_S = 480, FLING_MAX_PX_S = 5800, FLING_MIN_MS = 320, FLING_MAX_MS = 1400 };

typedef struct {
    lv_obj_t *button, *icon; // Переиспользуемые карточка и значок
    Label_t title;          // Название текущей строки
    unsigned number;       // Номер композиции от единицы либо ноль
    unsigned pressed;      // Номер композиции в момент нажатия
    int width;             // Текущая ширина карточки, пиксели
    int fade;              // Ступень затухания от нуля до TRACK_FADE_STEPS
} TrackRow_t;

static TrackRow_t rows[TRACK_ROW_COUNT]; // Карточки по позиции в видимой области
static lv_obj_t *retry_button, *scroll_thumb, *track_scroll, *list_spacer;
static lv_obj_t *tab_strip, *saved_tab_button, *playlists_tab_button, *saved_mask, *playlists_mask;
static lv_obj_t *list_window, *track_list; // Неподвижная рамка и подвижный список
static lv_obj_t *outgoing_list; // Снимок уходящего содержимого списка
static lv_img_dsc_t outgoing_snapshot;
static uint8_t *outgoing_pixels; // Пиксели снимка в PSRAM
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
static int32_t list_start; // Смещение входящего списка в начале перехода, пиксели
static bool brake_touch; // Первое касание гасит инерцию без выбора строки

static void RefreshRows(bool force);

/* Цвет сближается с подложкой без изменения непрозрачности. */
static lv_color_t FadeColor(lv_color_t source, lv_color_t background, unsigned fade)
{
    unsigned keep = 255 - fade; // Доля заливки от нуля до 255
    unsigned red = (LV_COLOR_GET_R(source) * keep + LV_COLOR_GET_R(background) * fade + 127) / 255;
    unsigned green = (LV_COLOR_GET_G(source) * keep + LV_COLOR_GET_G(background) * fade + 127) / 255;
    unsigned blue = (LV_COLOR_GET_B(source) * keep + LV_COLOR_GET_B(background) * fade + 127) / 255;
    /* В RGB565 со сменой порядка байтов макрос записывает зелёный канал двумя частями. */
    lv_color_t fill = source;
    LV_COLOR_SET_R(fill, red);
    LV_COLOR_SET_G(fill, green);
    LV_COLOR_SET_B(fill, blue);
    return fill;
}

/* Заливка меняет яркость общими ступенями, без отдельного перехода зелёного канала. */
static lv_color_t CardFill(lv_color_t source, unsigned fade)
{
    lv_color_t background = MediaTone(MEDIA_BACKGROUND);
    int red_span = LV_ABS((int)LV_COLOR_GET_R(source) - (int)LV_COLOR_GET_R(background));
    int blue_span = LV_ABS((int)LV_COLOR_GET_B(source) - (int)LV_COLOR_GET_B(background));
    unsigned span = LV_MAX(red_span, blue_span);
    unsigned step = (fade * span + 127) / 255;
    if (!step)
        return source;
    return FadeColor(source, background, (step * 255 + span / 2) / span);
}

/* Заливка получает цвет по положению карточки без изменения стиля. */
static void DrawTrackFill(lv_event_t *event)
{
    const TrackRow_t *row = lv_event_get_user_data(event);
    lv_obj_draw_part_dsc_t *part = lv_event_get_draw_part_dsc(event);
    if (!row->fade || !part->rect_dsc || part->part != LV_PART_MAIN)
        return;
    part->rect_dsc->bg_color = CardFill(part->rect_dsc->bg_color, row->fade * 10);
}

static void PlaceList(void *object, int32_t x)
{
    list_x = x;
    lv_obj_set_x(object, (lv_coord_t)x);
    if (outgoing_pixels)
        lv_obj_set_x(outgoing_list, x - list_start);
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

/* Скрытое изображение больше не ссылается на освобождённый буфер. */
static void ReleaseSnapshot(void)
{
    Visible(outgoing_list, false);
    if (!outgoing_pixels)
        return;
    lv_img_set_src(outgoing_list, NULL);
    lv_img_cache_invalidate_src(&outgoing_snapshot);
    heap_caps_free(outgoing_pixels);
    outgoing_pixels = NULL;
}

static void FinishSlide(lv_anim_t *animation)
{
    (void)animation;
    ReleaseSnapshot();
    PlaceList(track_list, 0);
    lv_obj_add_flag(track_scroll, LV_OBJ_FLAG_SCROLLABLE);
}

static void StopSlide(void)
{
    lv_anim_del(track_list, PlaceList);
    FinishSlide(NULL);
}

/* При повторном действии снимок содержит текущую видимую композицию обеих областей. */
static bool CaptureList(void)
{
    lv_img_dsc_t snapshot = {0};
    uint32_t size = lv_snapshot_buf_size_needed(list_window, LV_IMG_CF_TRUE_COLOR);
    uint8_t *pixels = size ? heap_caps_malloc(size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) : NULL;
    if (!pixels)
        return false;
    if (lv_snapshot_take_to_buf(list_window, LV_IMG_CF_TRUE_COLOR, &snapshot, pixels, size) != LV_RES_OK ||
        snapshot.header.w != LIST_WIDTH || snapshot.header.h != LIST_HEIGHT) {
        heap_caps_free(pixels);
        return false;
    }
    StopSlide();
    outgoing_snapshot = snapshot;
    outgoing_snapshot.data_size = size;
    outgoing_pixels = pixels;
    lv_img_set_src(outgoing_list, &outgoing_snapshot);
    lv_obj_set_size(outgoing_list, LIST_WIDTH, LIST_HEIGHT);
    Visible(outgoing_list, true);
    return true;
}

/* Исходная и следующая области движутся рядом внутри неподвижной рамки. */
static void SlideList(int32_t from)
{
    list_start = from;
    lv_obj_clear_flag(track_scroll, LV_OBJ_FLAG_SCROLLABLE);
    lv_anim_t movement;
    lv_anim_init(&movement);
    lv_anim_set_var(&movement, track_list);
    lv_anim_set_exec_cb(&movement, PlaceList);
    lv_anim_set_values(&movement, from, 0);
    lv_anim_set_time(&movement, UI_MOTION_PAGE_MS);
    lv_anim_set_path_cb(&movement, lv_anim_path_ease_in_out);
    lv_anim_set_ready_cb(&movement, FinishSlide);
    lv_anim_start(&movement);
}

static void Retry(lv_event_t *event)
{
    (void)event;
    if (!list_x && retry_page)
        retry_page();
}

static void Scrolled(lv_event_t *event);

static void ScrollHit(lv_event_t *event)
{
    lv_hit_test_info_t *hit = lv_event_get_hit_test_info(event);
    hit->res = TracksScreen_DragAt(hit->point->x, hit->point->y, false);
}

void TracksScreen_Build(lv_obj_t *root, void (*visible)(unsigned first, unsigned last), void (*choose)(unsigned one_based_number),
    void (*switch_tab)(TracksView_t view), void (*retry)(void))
{
    report_visible = visible;
    select_track = choose;
    change_tab = switch_tab;
    retry_page = retry;
    MediaColor(root, MEDIA_BACKGROUND);
    MediaMask(root, 180, TITLE_Y, &library_title, MEDIA_TEXT);
    title_label.object = Ui_Label(root, TAB_TOP + TAB_HEIGHT / 2, 260, "");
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
    list_window = MediaShape(root, 0, LIST_TOP, LIST_WIDTH, LIST_HEIGHT, 0, MEDIA_BACKGROUND);
    outgoing_list = lv_img_create(list_window);
    lv_obj_clear_flag(outgoing_list, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    Visible(outgoing_list, false);
    track_list = lv_obj_create(list_window);
    lv_obj_remove_style_all(track_list);
    lv_obj_set_size(track_list, LIST_WIDTH, LIST_HEIGHT);
    lv_obj_clear_flag(track_list, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    track_scroll = lv_obj_create(track_list);
    lv_obj_remove_style_all(track_scroll);
    lv_obj_set_size(track_scroll, 2 * SCREEN_CENTER, LIST_HEIGHT);
    lv_obj_add_flag(track_scroll, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_ADV_HITTEST);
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
    lv_obj_add_event_cb(track_scroll, ScrollHit, LV_EVENT_HIT_TEST, NULL);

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
        lv_obj_t *button = MediaShape(track_scroll, 0, 0, TRACK_MAX_WIDTH, ROW_HEIGHT, TRACK_RADIUS, MEDIA_SURFACE);
        row->button = button;
        lv_obj_add_flag(button, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_HIDDEN);
        row->icon = MediaMask(button, 23, 19, &music_note_icon, MEDIA_MUTED);
        MediaStyle(button, MEDIA_SELECTED, LV_STYLE_BG_COLOR, LV_STATE_CHECKED);
        lv_obj_t *label = lv_label_create(button);
        lv_obj_set_style_text_align(label, LV_TEXT_ALIGN_LEFT, 0);
        MediaLabel(label, &petbox_ui_font, MEDIA_TEXT);
        lv_label_set_long_mode(label, LV_LABEL_LONG_CLIP);
        lv_obj_align(label, LV_ALIGN_LEFT_MID, TRACK_LABEL_X, 0);
        lv_obj_add_event_cb(button, Select, LV_EVENT_PRESSED, row);
        lv_obj_add_event_cb(button, Select, LV_EVENT_CLICKED, row);
        lv_obj_add_event_cb(button, DrawTrackFill, LV_EVENT_DRAW_PART_BEGIN, row);
        row->title.object = label;
    }
    scroll_thumb = MediaScrollIndicator(track_list, SCROLL_X, SCROLL_Y);
    current_view = TRACKS_LOCAL;
    TracksScreen_View(current_view, "", false);
}

/* Вкладки уступают строку названию открытого плейлиста. */
void TracksScreen_View(TracksView_t view, const char *name, bool animate)
{
    TracksScreen_StopFling();
    bool tabs = view == TRACKS_SAVED || view == TRACKS_PLAYLISTS;
    bool previous_tabs = current_view == TRACKS_SAVED || current_view == TRACKS_PLAYLISTS;
    bool sliding = animate && view != current_view && (tabs || view == TRACKS_PLAYLIST) &&
        (previous_tabs || current_view == TRACKS_PLAYLIST) && CaptureList();
    if (!sliding)
        StopSlide();
    int32_t incoming = view > current_view ? LIST_WIDTH : -LIST_WIDTH;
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
    current_view = view;
    TracksScreen_Show(0, 0, NULL);
    Ui_Text(&title_label, "%s", view == TRACKS_LOCAL ? "" : *name ? name : "Плейлист");
    if (sliding)
        SlideList(incoming);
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
static void ShowTitle(Label_t *label, const char title[AUDIO_TRACK_TITLE_BYTES], int available)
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
    if (lv_txt_get_width(text, (uint32_t)length, font, spacing, LV_TEXT_FLAG_NONE) > available) {
        int width = 0;
        int dots = lv_txt_get_width("...", 3, font, spacing, LV_TEXT_FLAG_NONE);
        uint32_t cut = 0, position = 0;
        while (position < length) {
            uint32_t letter = _lv_txt_encoded_next(text, &position);
            if (position > length || width + lv_font_get_glyph_width(font, letter, '.') + spacing + dots > available)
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

/* Центр дальнего скругления лежит на хорде внутреннего круга, с учётом радиуса скругления. */
static int RowWidth(int y, int height)
{
    int radius = SCREEN_INNER_RADIUS - TRACK_RADIUS;
    int distance = LV_ABS(y + height / 2 - SCREEN_CENTER) + height / 2 - TRACK_RADIUS;
    lv_sqrt_res_t chord;
    lv_sqrt(LV_MAX(0, radius * radius - distance * distance), &chord, 0x800);
    return LV_CLAMP(TRACK_MIN_WIDTH, 2 * (chord.i + TRACK_RADIUS), TRACK_MAX_WIDTH);
}

static void BindRow(TrackRow_t *row, unsigned number, int step, int height, int scroll, bool force)
{
    int y = number ? LIST_TOP + (number - 1) * step - scroll : SCREEN_CENTER;
    int width = number ? RowWidth(y, height) : 0;
    int distance = LV_ABS(y + height / 2 - SCREEN_CENTER);
    int fade = LV_CLAMP(0, (distance - TRACK_FADE_START) / TRACK_FADE_STEP, TRACK_FADE_STEPS);
    bool fade_changed = row->fade != fade;
    if (!force && row->number == number && row->width == width && !fade_changed)
        return;
    if (row->number != number)
        row->pressed = 0;
    row->number = number;
    row->width = width;
    row->fade = fade;
    Visible(row->button, number != 0);
    if (!number)
        return;

    lv_obj_set_y(row->button, (number - 1) * step);
    lv_obj_set_x(row->button, SCREEN_CENTER - width / 2);
    lv_obj_set_size(row->button, width, height);
    if (fade_changed)
        lv_obj_invalidate(row->button);
    int text_width = width - TRACK_LABEL_X - TRACK_LABEL_PAD;
    lv_obj_set_width(row->title.object, text_width);
    const char *title = track_title ? track_title(number) : NULL;
    Visible(row->icon, title != NULL);
    if (!title) {
        lv_obj_add_state(row->button, LV_STATE_DISABLED);
        lv_obj_clear_state(row->button, LV_STATE_CHECKED);
        Ui_Text(&row->title, "");
        return;
    }

    lv_obj_clear_state(row->button, LV_STATE_DISABLED);
    bool selected = number == selected_track;
    if (selected) {
        lv_obj_add_state(row->button, LV_STATE_CHECKED);
        lv_obj_add_state(row->icon, LV_STATE_CHECKED);
    } else {
        lv_obj_clear_state(row->button, LV_STATE_CHECKED);
        lv_obj_clear_state(row->icon, LV_STATE_CHECKED);
    }
    /* Текст и значок теряют контраст медленнее заливки. */
    lv_color_t fill = CardFill(MediaTone(selected ? MEDIA_SELECTED : MEDIA_SURFACE), fade * 10);
    lv_obj_set_style_text_color(row->title.object, FadeColor(MediaTone(MEDIA_TEXT), fill, fade * 5), LV_PART_MAIN);
    lv_obj_set_style_img_recolor(row->icon, FadeColor(MediaTone(selected ? MEDIA_ACCENT : MEDIA_MUTED), fill, fade * 5),
        LV_PART_MAIN);
    const lv_img_dsc_t *icon = selected ? &levels_icon :
        current_view == TRACKS_PLAYLISTS ? &playlist_icon : &music_note_icon;
    if (lv_img_get_src(row->icon) != icon)
        lv_img_set_src(row->icon, icon);
    lv_obj_set_pos(row->icon, 23 - icon->header.w / 2, height / 2 - icon->header.h / 2);
    ShowTitle(&row->title, title, text_width);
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
    if (changed || moved || force) {
        for (unsigned index = 0; index < TRACK_ROW_COUNT; ++index) {
            unsigned number = first && first + index <= last ? first + index : 0;
            BindRow(&rows[index], number, step, height, scroll, force);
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
    if (horizontal || y < LIST_TOP || y >= LIST_BOTTOM)
        return false;
    /* Центральная зона по-прежнему ловит жест между строками. */
    if (x >= 55 && x < 305)
        return true;
    for (unsigned index = 0; index < TRACK_ROW_COUNT; ++index) {
        const TrackRow_t *row = &rows[index];
        if (!row->number || LV_ABS(2 * x + 1 - 2 * SCREEN_CENTER) >= row->width)
            continue;
        int top = LIST_TOP + (row->number - 1) * RowStep() - last_scroll;
        if (y >= top && y < top + RowHeight())
            return true;
    }
    return false;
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

void TracksScreen_Leave(void)
{
    TracksScreen_StopFling();
    StopSlide();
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
