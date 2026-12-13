#define _POSIX_C_SOURCE 200809L

#include "message_history.h"

#include <stdio.h>
#include <string.h>
#include <time.h>
#include "widgets.h"
#include "media_layout.h"
#include "message_assets.inc"
#include "message_reaction_art.inc"

enum {
    CURSOR_COUNT = 12, // Число предыдущих позиций чтения в памяти
    ROW_WIDTH = 252,   // Ширина строки архива, пиксели
    ROW_HEIGHT = 54,  // Высота строки архива, пиксели
    ROW_STEP = 60,    // Шаг строки вместе с отступом, пиксели
    LIST_TOP = 88,    // Верх прокрутки, пиксели
    LIST_HEIGHT = 3 * ROW_STEP, // Три полные карточки в области просмотра, пиксели
    ROW_COUNT = 2 * MESSAGE_HISTORY_PAGE_COUNT // Две соседние порции под одним окном
};

typedef enum { PAGE_SAME, PAGE_OLDER, PAGE_NEWER } PageMove_t;
typedef enum { RETRY, CREATE, MANAGE, DELETE_CANCEL, DELETE_ACCEPT,
    PAIR_ACCEPT, PAIR_CANCEL, PAIR_KEEP, PAIR_REVOKE, COMPOSE_VOICE, COMPOSE_HEART,
    COMPOSE_HUG, COMPOSE_FLOWER } Action_t;

typedef struct {
    lv_obj_t *item;             // Область выбора сообщения
    lv_obj_t *envelope;         // Пиктограмма сообщения
    lv_obj_t *unheard;          // Метка непрослушанного
    Label_t title, description; // Основная и вспомогательная строки
    MessageArchiveEntry_t entry; // Снимок записи до обновления страницы
} Row_t;

static Row_t rows[ROW_COUNT]; // Строки от новой к старой
static lv_obj_t *history_scroll; // Прокрутка страницы между заголовком и кнопками
static lv_obj_t *retry_button, *new_button, *confirmation;
static lv_obj_t *pair_accept, *pair_cancel, *pair_confirmation, *manage_button;
static lv_obj_t *compose_popup;
static lv_obj_t *reaction_page, *reaction_icon; // Просмотр выбранной реакции
static lv_obj_t *reaction_caption, *reaction_mark; // Фраза и маленький эмодзи в одной строке
static bool reaction_open; // Реакция занимает экран истории
static lv_img_dsc_t themed_art, themed_mark; // Снимки изображений в текущей палитре
static uint8_t *reaction_pixels; // Буфер двух изображений в пуле LVGL
static lv_obj_t *voice_page, *voice_progress, *voice_reply;
static Label_t voice_title, voice_date, voice_elapsed, voice_duration;
static lv_obj_t *voice_play_icon, *history_title, *history_menu;
static MessageArchiveEntry_t voice_entry; // Снимок открытой записи до возврата в историю
static bool voice_open, voice_playing;
#ifdef PETBOX_AUDIO_DIAG
static unsigned play_clicks; // Число событий кнопки воспроизведения в задаче графики

unsigned MessageHistory_PlayClicks(void)
{
    return play_clicks;
}
#endif
static void (*stop_voice_action)(void);
static void (*reply_voice_action)(void);
static void Description(Label_t *label, const Message_t *message);
static Label_t heading, manage_label;
static uint32_t event_at; // Время показа результата по монотонным тикам LVGL
static bool event_result_visible;
static bool composing, managing;
static Label_t pair_label, empty_label;
static MessagePairState_t pair_state = -1; // Состояние до первого снимка
static bool pair_confirming;
static uint64_t cursors[CURSOR_COUNT]; // Предыдущие курсоры по порядку переходов
static size_t cursor_count;           // Число сохраненных курсоров
static size_t row_count;              // Число заполненных строк
static size_t first_count;            // Число строк в первой порции окна
static bool touch_scroll;            // Прокрутка начата пальцем
static uint64_t shown_before, requested_before; // Границы показанной и ожидаемой страниц
static PageMove_t pending_move;       // Направление еще не завершенного перехода
static bool older_available, active, pending, reading_error, confirming, refresh_deferred;
static bool card_checked, card_available; // Снимок проверки и доступности microSD
static int clock_offset_seconds; // Смещение времени колонки относительно UTC, секунды
static char delete_id[MESSAGE_ID_BYTES]; // ID выбранного удаления по индексу байта
static void (*new_action)(void);
static bool (*page_action)(uint64_t before);
static void (*open_action)(const MessageArchiveEntry_t *);
static bool (*remove_action)(const char *id);
static bool (*consent_action)(bool);
static bool (*event_action)(MessageEvent_t);
static const lv_img_dsc_t *const reaction_icons[] = {&heart_icon, &hug_icon, &flower_icon}; // Пиктограмма по типу реакции
static const uint32_t reaction_colors[] = {MEDIA_HEART, MEDIA_HUG, MEDIA_FLOWER}; // Цвет по типу реакции
static const lv_img_dsc_t *const reaction_artwork[] = {
    &reaction_art_1fa77, &reaction_art_1fac2, &reaction_art_1f337
}; // Иллюстрация по типу реакции
static const lv_img_dsc_t *const reaction_marks[] = {
    &reaction_mark_1f497, &reaction_mark_1f90d, &reaction_mark_2728
}; // Маленький эмодзи по типу реакции
static const char *const reaction_phrases[] = {
    "Думаю о тебе", "Обнимаю крепко", "Это тебе"
}; // Фраза по типу реакции

static void Visible(lv_obj_t *object, bool visible)
{
    if (!object)
        return;
    if (visible)
        lv_obj_clear_flag(object, LV_OBJ_FLAG_HIDDEN);
    else
        lv_obj_add_flag(object, LV_OBJ_FLAG_HIDDEN);
}

static bool CanCompose(void)
{
    return card_available && new_action &&
        (pair_state == MESSAGE_PAIR_ACTIVE || pair_state == MESSAGE_PAIR_OFFLINE_ACTIVE);
}

static bool CanRevoke(void)
{
    return consent_action && (pair_state == MESSAGE_PAIR_WAITING || pair_state == MESSAGE_PAIR_ACTIVE ||
        pair_state == MESSAGE_PAIR_OFFLINE_CONSENT || pair_state == MESSAGE_PAIR_OFFLINE_ACTIVE);
}

static bool CanDelete(void)
{
    return remove_action && card_available && row_count;
}

static void Controls(void)
{
    bool modal = confirming || pair_confirming || composing || voice_open || reaction_open;
    bool show_manage = managing;
    Visible(history_title, !modal && !managing);
    Visible(heading.object, !modal && managing);
    Visible(pair_label.object, !modal && (pair_state != MESSAGE_PAIR_ACTIVE || event_result_visible));
    Visible(manage_button, !modal && show_manage);
    Visible(history_menu, !modal && !managing && (CanRevoke() || CanDelete()));
    Ui_Text(&heading, "%s", managing && CanDelete() ? "Удалить запись" :
        managing ? "Управление" : "Сообщения");
    Ui_Text(&manage_label, "%s", managing ? "Готово" : "Правка");
    lv_obj_set_width(pair_label.object, show_manage ? 138 : 216);
    lv_obj_align(pair_label.object, LV_ALIGN_TOP_MID, show_manage ? -54 : 0, 62);
    Visible(retry_button, card_available && reading_error && !modal);
    Visible(new_button, !modal && !managing && !reading_error && CanCompose());
    Visible(pair_accept, !modal && !managing && !reading_error && pair_state == MESSAGE_PAIR_AVAILABLE);
    Visible(pair_cancel, !modal && managing && !reading_error && CanRevoke());
    Ui_Text(&empty_label, "%s", !card_checked ? "Проверка microSD" :
        !card_available ? "Вставьте microSD\nи перезапустите" :
        pending ? "Чтение архива" : reading_error ?
        "Архив недоступен" : "Нет сообщений");
    Visible(empty_label.object, row_count == 0 && !modal);
    Visible(history_scroll, !modal && row_count > 0);
    for (unsigned index = 0; index < ROW_COUNT; ++index)
        Visible(rows[index].item, index < row_count);
}

static void CancelDelete(void)
{
    confirming = false;
    delete_id[0] = '\0';
    Visible(confirmation, false);
}

static void SetComposePopup(bool visible)
{
    composing = visible;
    Visible(compose_popup, visible);
    Controls();
}

/* Старый снимок остается доступен до принятия новой страницы. */
static void Request(uint64_t before, PageMove_t move)
{
    if (pending || !card_available)
        return;
    requested_before = before;
    pending_move = move;
    pending = page_action && page_action(before);
    reading_error = !pending;
    Controls();
}

/* Новая порция запрашивается у края после жеста, а не после перестройки строк. */
static void ScrollHistory(lv_event_t *event)
{
    if (lv_event_get_code(event) == LV_EVENT_SCROLL_BEGIN) {
        touch_scroll = lv_indev_get_act() != NULL;
        return;
    }
    if (!touch_scroll)
        return;
    touch_scroll = false;
    if (!active || pending || reading_error || lv_obj_has_flag(history_scroll, LV_OBJ_FLAG_HIDDEN))
        return;
    if (older_available && row_count && lv_obj_get_scroll_bottom(history_scroll) <= 0)
        Request(rows[row_count - 1].entry.sequence, PAGE_OLDER);
    else if (cursor_count && lv_obj_get_scroll_y(history_scroll) <= 0)
        Request(cursors[cursor_count - 1], PAGE_NEWER);
}

static void Click(lv_event_t *event)
{
    if (!active)
        return;
    Action_t action = (Action_t)(uintptr_t)lv_event_get_user_data(event);
    if (action >= COMPOSE_VOICE && action <= COMPOSE_FLOWER) {
        if (!composing)
            return;
        SetComposePopup(false);
        if (action == COMPOSE_VOICE && new_action)
            new_action();
        else if (action != COMPOSE_VOICE &&
                (!event_action || !event_action((MessageEvent_t)(action - COMPOSE_HEART))))
            MessageHistory_EventResult(false);
        return;
    }
    if (action == PAIR_KEEP || action == PAIR_REVOKE) {
        if (pair_confirming && action == PAIR_REVOKE && consent_action)
            consent_action(false);
        pair_confirming = false;
        Visible(pair_confirmation, false);
        Controls();
        return;
    }
    if (action == DELETE_CANCEL || action == DELETE_ACCEPT) {
        if (!confirming)
            return;
        if (action == DELETE_ACCEPT && remove_action && !remove_action(delete_id))
            MessageHistory_Error(shown_before);
        CancelDelete();
        Controls();
        return;
    }

    if (confirming || pair_confirming || composing || voice_open || reaction_open)
        return;
    if (action == MANAGE && (managing || CanRevoke() || CanDelete())) {
        managing = !managing;
        Controls();
        return;
    }
    if (action == PAIR_ACCEPT && consent_action) {
        consent_action(true);
        return;
    }
    if (action == PAIR_CANCEL && managing && CanRevoke()) {
        pair_confirming = true;
        Visible(pair_confirmation, true);
        Controls();
        return;
    }
    if (action == CREATE && !managing && CanCompose()) {
        SetComposePopup(true);
        return;
    }
    if (pending)
        return;
    if (action == RETRY && reading_error)
        Request(requested_before, pending_move);
}

static void CloseVoice(void)
{
    if (!voice_open)
        return;
    if (voice_playing && stop_voice_action)
        stop_voice_action();
    voice_open = voice_playing = false;
    Visible(voice_page, false);
}

static void PlayVoice(lv_event_t *event)
{
    (void)event;
#ifdef PETBOX_AUDIO_DIAG
    ++play_clicks;
#endif
    if (!voice_open)
        return;
    if (voice_playing) {
        if (stop_voice_action)
            stop_voice_action();
    } else if (open_action) {
        open_action(&voice_entry);
    }
}

static void ReplyVoice(lv_event_t *event)
{
    (void)event;
    if (voice_open && !voice_playing && reply_voice_action)
        reply_voice_action();
}

/* Предпросмотр хранит свою запись при обновлении страницы архива. */
static void OpenVoice(const MessageArchiveEntry_t *entry)
{
    voice_entry = *entry;
    voice_open = true;
    voice_playing = false;
    Ui_Text(&voice_title, "%s", entry->message.text[0] ? entry->message.text : "Голосовое сообщение");
    Message_t date = entry->message;
    date.duration_ms = 0;
    Description(&voice_date, &date);
    unsigned total_seconds = (entry->message.duration_ms + 999u) / 1000u;
    Ui_Text(&voice_duration, "%u:%02u", total_seconds / 60u, total_seconds % 60u);
    MessageHistory_Playback(false, 0, false);
    Visible(voice_page, true);
    Controls();
}

/* Индексы и прозрачность сохраняются, яркость палитры задает светотень. */
static void SetReactionImage(lv_obj_t *object, lv_img_dsc_t *image, const lv_img_dsc_t *source, uint8_t *pixels)
{
    lv_img_cache_invalidate_src(image);
    memcpy(pixels, source->data, source->data_size);
    *image = *source;
    image->data = pixels;
    lv_color_t accent = MediaTone(MEDIA_ACCENT);
    lv_color_t low = lv_color_mix(accent, MediaTone(MEDIA_BACKGROUND), 102);
    lv_color_t high = lv_color_mix(MediaTone(MEDIA_TEXT), accent, 140);
    lv_color32_t *palette = (lv_color32_t *)pixels;
    for (unsigned index = 0; index < 16; ++index) {
        lv_color_t tone = lv_color_mix(high, low, palette[index].ch.red);
        lv_color32_t rgb = { .full = lv_color_to32(tone) };
        rgb.ch.alpha = palette[index].ch.alpha;
        palette[index] = rgb;
    }
    lv_img_set_src(object, image);
}

/* Выбранная реакция получает цвета действующей палитры при открытии. */
static void OpenReaction(MessageEvent_t reaction)
{
    if (!reaction_pixels)
        reaction_pixels = lv_mem_alloc(REACTION_ART_BYTES + REACTION_MARK_BYTES);
    if (reaction_pixels) {
        SetReactionImage(reaction_icon, &themed_art, reaction_artwork[reaction], reaction_pixels);
        SetReactionImage(reaction_mark, &themed_mark, reaction_marks[reaction], reaction_pixels + REACTION_ART_BYTES);
        lv_obj_set_style_img_recolor_opa(reaction_icon, LV_OPA_TRANSP, 0);
    } else {
        lv_img_set_src(reaction_icon, reaction_icons[reaction]);
        MediaStyle(reaction_icon, MEDIA_ACCENT, LV_STYLE_IMG_RECOLOR, LV_PART_MAIN);
        lv_obj_set_style_img_recolor_opa(reaction_icon, LV_OPA_COVER, 0);
    }
    lv_obj_align(reaction_icon, LV_ALIGN_CENTER, 0, -30);
    lv_label_set_text_static(reaction_caption, reaction_phrases[reaction]);
    Visible(reaction_mark, reaction_pixels != NULL);
    reaction_open = true;
    Visible(reaction_page, true);
    Controls();
}

/* В режиме правки первое касание сохраняет ID записи для подтверждения. */
static void SelectRow(lv_event_t *event)
{
    size_t index = (size_t)(uintptr_t)lv_event_get_user_data(event);
    if (!active || pending || confirming || pair_confirming || composing || voice_open || reaction_open || index >= row_count)
        return;
    if (managing && CanDelete()) {
        strcpy(delete_id, rows[index].entry.message.id);
        confirming = true;
        Visible(confirmation, true);
        Controls();
    } else if (rows[index].entry.message.audio_id[0]) {
        OpenVoice(&rows[index].entry);
    } else if (open_action) {
        const MessageArchiveEntry_t *entry = &rows[index].entry;
        MessageEvent_t reaction = Messages_Event(&entry->message);
        open_action(entry);
        if (reaction != MESSAGE_EVENT_NONE)
            OpenReaction(reaction);
    }
}

static lv_obj_t *Button(lv_obj_t *parent, int x, int y, int width, const char *text, Action_t action)
{
    lv_obj_t *button = MediaShape(parent, x - width / 2, y - 21, width, 42, 18, MEDIA_SELECTED);
    lv_obj_add_flag(button, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_t *label = lv_label_create(button);
    MediaLabel(label, &petbox_ui_font, MEDIA_TEXT);
    lv_label_set_text_static(label, text);
    lv_obj_center(label);
    lv_obj_add_event_cb(button, Click, LV_EVENT_CLICKED, (void *)(uintptr_t)action);
    return button;
}

static void BuildComposeChoice(lv_obj_t *root, int x, int y, const lv_img_dsc_t *caption, Action_t action)
{
    bool voice = action == COMPOSE_VOICE;
    unsigned index = voice ? 0 : action - COMPOSE_HEART;
    lv_obj_t *target = MediaShape(root, x - 54, y, 108, 108, 0, MEDIA_BACKGROUND);
    lv_obj_set_style_bg_opa(target, LV_OPA_TRANSP, 0);
    lv_obj_add_flag(target, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(target, Click, LV_EVENT_CLICKED, (void *)(uintptr_t)action);
    lv_obj_t *circle = MediaShape(target, 16, 0, 76, 76, 38, MEDIA_SELECTED);
    MediaMask(circle, 38, 38, voice ? &mic_icon : reaction_icons[index], voice ? MEDIA_ACCENT : reaction_colors[index]);
    MediaMask(target, 54, 91, caption, MEDIA_TEXT);
}

static void BuildRow(lv_obj_t *root, unsigned index)
{
    Row_t *row = &rows[index];
    *row = (Row_t){0};
    row->item = MediaShape(root, 54, (int)index * ROW_STEP, ROW_WIDTH, ROW_HEIGHT, 17, MEDIA_SURFACE);
    lv_obj_add_flag(row->item, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(row->item, SelectRow, LV_EVENT_CLICKED, (void *)(uintptr_t)index);
    row->envelope = MediaMask(row->item, 26, 25, &envelope_icon, MEDIA_MUTED);
    MediaStyle(row->item, MEDIA_SELECTED, LV_STYLE_BG_COLOR, LV_STATE_CHECKED);
    MediaStyle(row->envelope, MEDIA_TEXT, LV_STYLE_IMG_RECOLOR, LV_STATE_CHECKED);
    row->unheard = MediaShape(row->item, 225, 21, 8, 8, 4, MEDIA_ACCENT);

    row->title.object = lv_label_create(row->item);
    lv_obj_set_width(row->title.object, ROW_WIDTH - 72);
    lv_obj_set_height(row->title.object, 25);
    lv_obj_set_pos(row->title.object, 46, 6);
    MediaLabel(row->title.object, &petbox_ui_font, MEDIA_TEXT);
    lv_label_set_long_mode(row->title.object, LV_LABEL_LONG_DOT);

    row->description.object = lv_label_create(row->item);
    lv_obj_set_width(row->description.object, ROW_WIDTH - 72);
    lv_label_set_long_mode(row->description.object, LV_LABEL_LONG_CLIP);
    lv_obj_set_pos(row->description.object, 46, 31);
    MediaLabel(row->description.object, &petbox_ui_caption_font, MEDIA_MUTED);
}

static void BuildVoicePage(lv_obj_t *root)
{
    voice_page = MediaShape(root, 0, 0, 360, 360, 0, MEDIA_BACKGROUND);
    MediaMask(voice_page, 180, 53, &opened_message_title, MEDIA_TEXT);
    voice_title.object = Ui_Label(voice_page, 103, 248, "");
    MediaLabel(voice_title.object, &petbox_ui_title_font, MEDIA_TEXT);
    lv_label_set_long_mode(voice_title.object, LV_LABEL_LONG_DOT);
    lv_obj_set_height(voice_title.object, 32);
    voice_date.object = Ui_Label(voice_page, 132, 216, "");
    MediaLabel(voice_date.object, &petbox_ui_font, MEDIA_MUTED);

    voice_progress = lv_slider_create(voice_page);
    lv_obj_remove_style_all(voice_progress);
    lv_obj_clear_flag(voice_progress, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_pos(voice_progress, 78, 175);
    lv_obj_set_size(voice_progress, 204, 8);
    lv_obj_set_style_radius(voice_progress, LV_RADIUS_CIRCLE, LV_PART_MAIN);
    lv_obj_set_style_radius(voice_progress, LV_RADIUS_CIRCLE, LV_PART_INDICATOR);
    lv_obj_set_style_radius(voice_progress, LV_RADIUS_CIRCLE, LV_PART_KNOB);
    lv_obj_set_style_pad_all(voice_progress, 8, LV_PART_KNOB);
    MediaStyle(voice_progress, MEDIA_TRACK, LV_STYLE_BG_COLOR, LV_PART_MAIN);
    MediaStyle(voice_progress, MEDIA_ACCENT, LV_STYLE_BG_COLOR, LV_PART_INDICATOR);
    MediaStyle(voice_progress, MEDIA_ACCENT, LV_STYLE_BG_COLOR, LV_PART_KNOB);
    lv_obj_set_style_bg_opa(voice_progress, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_bg_opa(voice_progress, LV_OPA_COVER, LV_PART_INDICATOR);
    lv_obj_set_style_bg_opa(voice_progress, LV_OPA_COVER, LV_PART_KNOB);
    voice_elapsed.object = Ui_Label(voice_page, 207, 70, "");
    lv_obj_set_x(voice_elapsed.object, -88);
    MediaLabel(voice_elapsed.object, &petbox_ui_font, MEDIA_MUTED);
    voice_duration.object = Ui_Label(voice_page, 207, 70, "");
    lv_obj_set_x(voice_duration.object, 88);
    MediaLabel(voice_duration.object, &petbox_ui_font, MEDIA_MUTED);

    MediaControl(voice_page, 180, 253, 60, &play_icon, true, &voice_play_icon, PlayVoice);
    voice_reply = MediaShape(voice_page, 118, 294, 124, 36, 18, MEDIA_SELECTED);
    lv_obj_add_flag(voice_reply, LV_OBJ_FLAG_CLICKABLE);
    MediaMask(voice_reply, 62, 18, &reply_text, MEDIA_TEXT);
    lv_obj_add_event_cb(voice_reply, ReplyVoice, LV_EVENT_CLICKED, NULL);
    Visible(voice_page, false);
}

void MessageHistory_Build(lv_obj_t *root, void (*new_message)(void),
    bool (*request_page)(uint64_t before), void (*open)(const MessageArchiveEntry_t *),
    bool (*remove)(const char *id), bool (*consent)(bool), bool (*send_event)(MessageEvent_t))
{
    new_action = new_message;
    page_action = request_page;
    open_action = open;
    remove_action = remove;
    consent_action = consent;
    event_action = send_event;
    confirmation = NULL;
    MediaColor(root, MEDIA_BACKGROUND);
    history_title = MediaMask(root, 180, 53, &messages_title, MEDIA_TEXT);
    heading.object = Ui_Label(root, 53, 214, "");
    MediaLabel(heading.object, &petbox_ui_title_font, MEDIA_TEXT);
    pair_label.object = Ui_Label(root, 65, 216, "");
    MediaStyle(pair_label.object, MEDIA_MUTED, LV_STYLE_TEXT_COLOR, LV_PART_MAIN);
    empty_label.object = Ui_Label(root, 170, 240, "");
    lv_label_set_long_mode(empty_label.object, LV_LABEL_LONG_WRAP);

    history_scroll = MediaShape(root, 0, LIST_TOP, 360, LIST_HEIGHT, 0, MEDIA_BACKGROUND);
    lv_obj_add_flag(history_scroll, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(history_scroll, LV_OBJ_FLAG_SCROLL_ELASTIC | LV_OBJ_FLAG_SCROLL_CHAIN_VER);
    lv_obj_set_scroll_dir(history_scroll, LV_DIR_VER);
    lv_obj_set_scroll_snap_y(history_scroll, LV_SCROLL_SNAP_START);
    lv_obj_set_scrollbar_mode(history_scroll, LV_SCROLLBAR_MODE_AUTO);
    lv_obj_set_style_pad_bottom(history_scroll, ROW_STEP - ROW_HEIGHT, LV_PART_MAIN);
    lv_obj_set_style_width(history_scroll, 3, LV_PART_SCROLLBAR);
    lv_obj_set_style_pad_right(history_scroll, 27, LV_PART_SCROLLBAR);
    lv_obj_set_style_radius(history_scroll, 2, LV_PART_SCROLLBAR);
    lv_obj_set_style_bg_opa(history_scroll, LV_OPA_COVER, LV_PART_SCROLLBAR);
    MediaStyle(history_scroll, MEDIA_TRACK, LV_STYLE_BG_COLOR, LV_PART_SCROLLBAR);
    lv_obj_add_event_cb(history_scroll, ScrollHistory, LV_EVENT_SCROLL_BEGIN, NULL);
    lv_obj_add_event_cb(history_scroll, ScrollHistory, LV_EVENT_SCROLL_END, NULL);
    for (unsigned index = 0; index < ROW_COUNT; ++index)
        BuildRow(history_scroll, index);
    new_button = MediaShape(root, 117, 280, 126, 46, 23, MEDIA_ACCENT);
    lv_obj_add_flag(new_button, LV_OBJ_FLAG_CLICKABLE);
    MediaMask(new_button, 25, 23, &compose_icon, MEDIA_ON_ACCENT);
    MediaMask(new_button, 75, 23, &message_new, MEDIA_ON_ACCENT);
    lv_obj_add_event_cb(new_button, Click, LV_EVENT_CLICKED, (void *)(uintptr_t)CREATE);
    retry_button = Button(root, 180, 302, 124, "Повторить", RETRY);
    pair_accept = Button(root, 180, 302, 108, "Связать", PAIR_ACCEPT);
    pair_cancel = Button(root, 180, 302, 118, "Отвязать", PAIR_CANCEL);
    history_menu = MediaShape(root, 58, 46, 236, 28, 0, MEDIA_BACKGROUND);
    lv_obj_set_style_bg_opa(history_menu, LV_OPA_TRANSP, 0);
    lv_obj_add_flag(history_menu, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(history_menu, Click, LV_EVENT_LONG_PRESSED, (void *)(uintptr_t)MANAGE);
    manage_button = Button(root, 250, 63, 104, "", MANAGE);
    manage_label.object = lv_obj_get_child(manage_button, 0);
    lv_obj_set_height(manage_button, 32);
    lv_obj_set_y(manage_button, 59);

    pair_confirmation = lv_obj_create(root);
    lv_obj_remove_style_all(pair_confirmation);
    lv_obj_set_size(pair_confirmation, 248, 126);
    lv_obj_center(pair_confirmation);
    lv_obj_clear_flag(pair_confirmation, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_radius(pair_confirmation, 17, LV_PART_MAIN);
    lv_obj_set_style_bg_opa(pair_confirmation, LV_OPA_COVER, LV_PART_MAIN);
    Ui_ThemeStyle(pair_confirmation, UI_TONE_CARD, LV_PART_MAIN);
    Ui_Label(pair_confirmation, 35, 223, "Разорвать пару?");
    Ui_ThemeStyle(Button(pair_confirmation, 67, 85, 100, "Отмена", PAIR_KEEP), UI_TONE_SCREEN, LV_PART_MAIN);
    Ui_ThemeStyle(Button(pair_confirmation, 180, 85, 104, "Отвязать", PAIR_REVOKE), UI_TONE_STATUS, LV_PART_MAIN);

    compose_popup = lv_obj_create(root);
    lv_obj_remove_style_all(compose_popup);
    lv_obj_set_size(compose_popup, 360, 360);
    lv_obj_set_pos(compose_popup, 0, 0);
    lv_obj_clear_flag(compose_popup, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_opa(compose_popup, LV_OPA_COVER, LV_PART_MAIN);
    MediaColor(compose_popup, MEDIA_BACKGROUND);
    MediaMask(compose_popup, 180, 53, &compose_title, MEDIA_TEXT);
    BuildComposeChoice(compose_popup, 111, 83, &compose_voice, COMPOSE_VOICE);
    BuildComposeChoice(compose_popup, 249, 83, &compose_heart, COMPOSE_HEART);
    BuildComposeChoice(compose_popup, 111, 197, &compose_hug, COMPOSE_HUG);
    BuildComposeChoice(compose_popup, 249, 197, &compose_flower, COMPOSE_FLOWER);

    if (remove_action) {
        confirmation = lv_obj_create(root);
        lv_obj_remove_style_all(confirmation);
        lv_obj_set_size(confirmation, 248, 126);
        lv_obj_center(confirmation);
        lv_obj_clear_flag(confirmation, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_set_style_radius(confirmation, 17, LV_PART_MAIN);
        lv_obj_set_style_bg_opa(confirmation, LV_OPA_COVER, LV_PART_MAIN);
        Ui_ThemeStyle(confirmation, UI_TONE_CARD, LV_PART_MAIN);
        Ui_Label(confirmation, 35, 223, "Удалить сообщение?");
        Ui_ThemeStyle(Button(confirmation, 67, 85, 100, "Отмена", DELETE_CANCEL), UI_TONE_SCREEN, LV_PART_MAIN);
        Ui_ThemeStyle(Button(confirmation, 180, 85, 104, "Удалить", DELETE_ACCEPT), UI_TONE_STATUS, LV_PART_MAIN);
    }
    BuildVoicePage(root);
    reaction_page = MediaShape(root, 0, 0, 360, 360, 0, MEDIA_BACKGROUND);
    reaction_icon = lv_img_create(reaction_page);
    lv_obj_t *phrase = MediaShape(reaction_page, 36, 224, 288, 42, 0, MEDIA_BACKGROUND);
    lv_obj_set_style_bg_opa(phrase, LV_OPA_TRANSP, 0);
    lv_obj_set_style_pad_column(phrase, 8, 0);
    lv_obj_set_flex_flow(phrase, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(phrase, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    reaction_caption = lv_label_create(phrase);
    MediaLabel(reaction_caption, &petbox_ui_title_font, MEDIA_TEXT);
    reaction_mark = lv_img_create(phrase);
    MessageHistory_Leave();
    pair_state = -1;
    MessageHistory_Pair(MESSAGE_PAIR_UNCONFIGURED);
}

void MessageHistory_Enter(int offset_seconds)
{
    clock_offset_seconds = offset_seconds;
    card_checked = card_available = false;
    active = true;
    cursor_count = row_count = first_count = 0;
    touch_scroll = false;
    lv_obj_scroll_to_y(history_scroll, 0, LV_ANIM_OFF);
    shown_before = 0;
    older_available = pending = reading_error = refresh_deferred = false;
    managing = false;
    CancelDelete();
    Controls();
}

void MessageHistory_Storage(bool checked, bool available)
{
    if (!active || (card_checked == checked && card_available == available))
        return;
    card_checked = checked;
    card_available = available;
    if (!card_available)
        CloseVoice();
    if (card_available)
        Request(0, PAGE_SAME);
    else
        Controls();
}

void MessageHistory_Leave(void)
{
    CloseVoice();
    reaction_open = false;
    Visible(reaction_page, false);
    active = pending = refresh_deferred = false;
    touch_scroll = false;
    managing = false;
    pair_confirming = false;
    Visible(pair_confirmation, false);
    CancelDelete();
    SetComposePopup(false);
}

bool MessageHistory_Back(void)
{
    if (reaction_open) {
        reaction_open = false;
        Visible(reaction_page, false);
        Controls();
        return true;
    }
    if (voice_open) {
        CloseVoice();
        Controls();
        return true;
    }
    if (composing) {
        SetComposePopup(false);
        return true;
    }
    if (confirming) {
        CancelDelete();
    } else if (pair_confirming) {
        pair_confirming = false;
        Visible(pair_confirmation, false);
    } else if (managing) {
        managing = false;
    } else {
        return false;
    }
    Controls();
    return true;
}

void MessageHistory_VoiceActions(void (*stop)(void), void (*reply)(void))
{
    stop_voice_action = stop;
    reply_voice_action = reply;
}

const char *MessageHistory_VoiceId(void)
{
    return voice_open ? voice_entry.message.id : NULL;
}

void MessageHistory_Playback(bool playing, unsigned elapsed_ms, bool reply_available)
{
    if (!voice_open)
        return;
    voice_playing = playing;
    lv_img_set_src(voice_play_icon, playing ? &pause_icon : &play_icon);
    Visible(voice_reply, !playing && reply_available && reply_voice_action);
    uint32_t length = voice_entry.message.duration_ms;
    unsigned elapsed = LV_MIN(elapsed_ms, length);
    lv_bar_set_value(voice_progress, length ? (uint64_t)elapsed * 100u / length : 0, LV_ANIM_OFF);
    unsigned seconds = elapsed / 1000u;
    Ui_Text(&voice_elapsed, "%u:%02u", seconds / 60u, seconds % 60u);
}

void MessageHistory_Refresh(void)
{
    if (!active)
        return;
    if (pending)
        refresh_deferred = true;
    else
        Request(shown_before, PAGE_SAME);
}

bool MessageHistory_DragAt(int x, int y)
{
    if (!active || lv_obj_has_flag(history_scroll, LV_OBJ_FLAG_HIDDEN))
        return false;
    lv_point_t point = { .x = x, .y = y };
    return lv_obj_hit_test(history_scroll, &point);
}

static void FinishRefresh(void)
{
    if (refresh_deferred) {
        refresh_deferred = false;
        Request(shown_before, PAGE_SAME);
    } else {
        Controls();
    }
}

/* Архив хранит UTC, экран использует часовой пояс колонки. */
static void Description(Label_t *label, const Message_t *message)
{
    bool dated = message->created_at > 0 && message->created_at <= INT64_C(253402300799);
    int64_t local = dated ? message->created_at + clock_offset_seconds : 0;
    time_t stamp = (time_t)local;
    struct tm date;
    bool valid = dated && (int64_t)stamp == local && gmtime_r(&stamp, &date);
    unsigned seconds = (unsigned)(((uint64_t)message->duration_ms + 999) / 1000);
    if (valid)
        Ui_Text(label, "%02d.%02d      %02d:%02d", date.tm_mday, date.tm_mon + 1, date.tm_hour, date.tm_min);
    else if (seconds)
        Ui_Text(label, "%u:%02u", seconds / 60, seconds % 60);
    else
        Ui_Text(label, "");
}

static void SetHeard(Row_t *row, bool heard)
{
    row->entry.message.heard = heard;
    Visible(row->unheard, !heard);
    if (heard) {
        lv_obj_clear_state(row->item, LV_STATE_CHECKED);
        lv_obj_clear_state(row->envelope, LV_STATE_CHECKED);
    } else {
        lv_obj_add_state(row->item, LV_STATE_CHECKED);
        lv_obj_add_state(row->envelope, LV_STATE_CHECKED);
    }
}

void MessageHistory_MarkRead(const char *id)
{
    for (unsigned index = 0; index < row_count; ++index) {
        Row_t *row = &rows[index];
        if (!row->entry.message.heard && !strcmp(row->entry.message.id, id)) {
            SetHeard(row, true);
            return;
        }
    }
}

static void RefreshRow(Row_t *row, const MessageArchiveEntry_t *entry)
{
    row->entry = *entry;
    const Message_t *message = &row->entry.message;
    bool wish = message->type == SPEECH_MESSAGE_WISH;
    char preview[sizeof(row->title.text)]; // Строка LVGL в байтах UTF-8
    if (message->text[0])
        snprintf(preview, sizeof(preview), "%s", message->text);
    else
        snprintf(preview, sizeof(preview), "%s", wish ? "Пожелание" : "Сообщение");
    if (strcmp(preview, row->title.text)) {
        strcpy(row->title.text, preview);
        lv_label_set_text(row->title.object, preview);
    }
    Description(&row->description, message);
    lv_obj_set_y(row->title.object, row->description.text[0] ? 6 : 16);
    SetHeard(row, message->heard);
}

void MessageHistory_Pair(MessagePairState_t pair)
{
    bool result_expired = event_result_visible && lv_tick_elaps(event_at) >= 1800;
    if (pair_state == pair && !result_expired)
        return;
    event_result_visible = false;
    pair_state = pair;
    const char *label = "Без пары";
    switch (pair) {
    case MESSAGE_PAIR_UNAVAILABLE: label = "Проверка"; break;
    case MESSAGE_PAIR_OFFLINE_CONSENT:
    case MESSAGE_PAIR_OFFLINE_ACTIVE: label = "Нет связи"; break;
    case MESSAGE_PAIR_AVAILABLE: label = "Есть пара"; break;
    case MESSAGE_PAIR_WAITING: label = "Ждём пару"; break;
    case MESSAGE_PAIR_ACTIVE: label = "Подключено"; break;
    case MESSAGE_PAIR_CHANGING: label = "Ожидание"; break;
    default: break;
    }
    Ui_Text(&pair_label, "%s", label);
    Controls();
}

void MessageHistory_EventResult(bool saved)
{
    event_at = lv_tick_get();
    event_result_visible = true;
    Ui_Text(&pair_label, "%s", saved ? "В очереди" : "Не ушло");
    Controls();
}

void MessageHistory_Show(uint64_t before, const MessageArchiveEntry_t *entries, size_t count,
    bool has_older)
{
    if (!active)
        return;
    if (before != (pending ? requested_before : shown_before))
        return;
    count = entries ? LV_MIN(count, MESSAGE_HISTORY_PAGE_COUNT) : 0;
    PageMove_t move = pending ? pending_move : PAGE_SAME;
    pending = false;
    reading_error = false;
    int scroll = lv_obj_get_scroll_y(history_scroll);
    size_t start = 0;
    if (move == PAGE_OLDER) {
        if (!count) {
            older_available = false;
            FinishRefresh();
            return;
        }
        /* Перед сдвигом запоминается курсор вытесняемой порции. */
        if (row_count > first_count) {
            if (cursor_count == CURSOR_COUNT) {
                memmove(cursors, cursors + 1, sizeof(cursors) - sizeof(cursors[0]));
                --cursor_count;
            }
            cursors[cursor_count++] = shown_before;
            shown_before = rows[first_count - 1].entry.sequence;
            for (size_t index = first_count; index < row_count; ++index)
                RefreshRow(&rows[index - first_count], &rows[index].entry);
            row_count -= first_count;
            scroll -= (int)first_count * ROW_STEP;
            first_count = row_count;
        }
        start = row_count;
        row_count += count;
        older_available = has_older;
    } else if (move == PAGE_NEWER && count) {
        /* Верхняя порция добавляется перед текущими карточками, не меняя вид под пальцем. */
        older_available |= row_count > first_count;
        for (size_t index = first_count; index > 0; --index)
            RefreshRow(&rows[count + index - 1], &rows[index - 1].entry);
        row_count = count + first_count;
        first_count = count;
        shown_before = before;
        scroll += (int)count * ROW_STEP;
        if (cursor_count)
            --cursor_count;
    } else if (move == PAGE_NEWER) {
        if (cursor_count)
            --cursor_count;
        FinishRefresh();
        return;
    } else {
        shown_before = before;
        first_count = row_count = count;
        older_available = has_older && count;
    }
    for (size_t index = 0; index < count; ++index)
        RefreshRow(&rows[start + index], &entries[index]);
    FinishRefresh();
    lv_obj_update_layout(history_scroll);
    lv_obj_scroll_to_y(history_scroll, LV_MAX(0, scroll), LV_ANIM_OFF);
}

void MessageHistory_Error(uint64_t before)
{
    if (!active || before != (pending ? requested_before : shown_before))
        return;
    if (!pending) {
        requested_before = shown_before;
        pending_move = PAGE_SAME;
    }
    pending = false;
    reading_error = true;
    FinishRefresh();
}
