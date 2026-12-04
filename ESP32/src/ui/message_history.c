#define _POSIX_C_SOURCE 200809L

#include "message_history.h"

#include <stdio.h>
#include <string.h>
#include <time.h>
#include "widgets.h"

enum {
    CURSOR_COUNT = 12, // Число предыдущих позиций чтения в памяти
    ROW_WIDTH = 250,   // Ширина строки архива, пиксели
    ROW_HEIGHT = 45   // Высота строки архива, пиксели
};

typedef enum { PAGE_SAME, PAGE_OLDER, PAGE_NEWER } PageMove_t;
typedef enum { MOVE_BACK, MOVE_FORWARD, CREATE, MANAGE, DELETE_CANCEL, DELETE_ACCEPT,
    PAIR_ACCEPT, PAIR_CANCEL, PAIR_KEEP, PAIR_REVOKE, COMPOSE_VOICE, COMPOSE_HEART,
    COMPOSE_HUG, COMPOSE_FLOWER, COMPOSE_CANCEL } Action_t;

typedef struct {
    lv_obj_t *item;             // Область выбора сообщения
    lv_obj_t *unheard;          // Метка непрослушанного
    Label_t title, description; // Основная и вспомогательная строки
    MessageArchiveEntry_t entry; // Снимок записи до обновления страницы
} Row_t;

static Row_t rows[MESSAGE_HISTORY_PAGE_COUNT]; // Строки от новой к старой
static lv_obj_t *back_button, *next_button, *retry_button, *new_button, *confirmation;
static lv_obj_t *pair_accept, *pair_cancel, *pair_confirmation, *manage_button;
static lv_obj_t *compose_popup;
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
static uint64_t shown_before, requested_before; // Границы показанной и ожидаемой страниц
static PageMove_t pending_move;       // Направление еще не завершенного перехода
static bool older_available, active, pending, reading_error, confirming, refresh_deferred;
static bool card_checked, card_available; // Снимок проверки и доступности microSD
static char delete_id[MESSAGE_ID_BYTES]; // ID выбранного удаления по индексу байта
static void (*new_action)(void);
static bool (*page_action)(uint64_t before);
static void (*open_action)(const MessageArchiveEntry_t *);
static bool (*remove_action)(const char *id);
static bool (*consent_action)(bool);
static bool (*event_action)(MessageEvent_t);

static void Visible(lv_obj_t *object, bool visible)
{
    if (!object)
        return;
    if (visible)
        lv_obj_clear_flag(object, LV_OBJ_FLAG_HIDDEN);
    else
        lv_obj_add_flag(object, LV_OBJ_FLAG_HIDDEN);
}

static void Enable(lv_obj_t *button, bool enabled)
{
    if (enabled)
        lv_obj_clear_state(button, LV_STATE_DISABLED);
    else
        lv_obj_add_state(button, LV_STATE_DISABLED);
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
    bool modal = confirming || pair_confirming || composing;
    bool show_manage = managing || CanRevoke() || CanDelete();
    Visible(heading.object, !modal);
    Visible(pair_label.object, !modal);
    Visible(manage_button, !modal && show_manage);
    Ui_Text(&heading, "%s", managing && CanDelete() ? "Удалить запись" :
        managing ? "Управление" : "Сообщения");
    Ui_Text(&manage_label, "%s", managing ? "Готово" : "Правка");
    lv_obj_set_width(pair_label.object, show_manage ? 138 : 216);
    lv_obj_align(pair_label.object, LV_ALIGN_TOP_MID, show_manage ? -54 : 0, 50);
    Visible(back_button, card_available && shown_before != 0 && !modal);
    Visible(next_button, card_available && older_available && !reading_error && !modal);
    Visible(retry_button, card_available && reading_error && !modal);
    Visible(new_button, !modal && !managing && !reading_error && CanCompose());
    Visible(pair_accept, !modal && !managing && !reading_error && pair_state == MESSAGE_PAIR_AVAILABLE);
    Visible(pair_cancel, !modal && managing && !reading_error && CanRevoke());
    Enable(back_button, !pending);
    Enable(next_button, !pending);
    Ui_Text(&empty_label, "%s", !card_checked ? "Проверка microSD" :
        !card_available ? "Вставьте microSD\nи перезапустите" :
        pending ? "Чтение архива" : reading_error ?
        "Архив недоступен" : "Нет сообщений");
    Visible(empty_label.object, row_count == 0 && !modal);
    for (unsigned index = 0; index < MESSAGE_HISTORY_PAGE_COUNT; ++index)
        Visible(rows[index].item, index < row_count && !modal);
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

static void Click(lv_event_t *event)
{
    if (!active)
        return;
    Action_t action = (Action_t)(uintptr_t)lv_event_get_user_data(event);
    if (action >= COMPOSE_VOICE && action <= COMPOSE_CANCEL) {
        if (!composing)
            return;
        SetComposePopup(false);
        if (action == COMPOSE_VOICE && new_action)
            new_action();
        else if (action != COMPOSE_CANCEL && action != COMPOSE_VOICE &&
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

    if (confirming || pair_confirming || composing)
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
    if (action == MOVE_BACK && shown_before)
        Request(cursor_count ? cursors[cursor_count - 1] : 0, PAGE_NEWER);
    else if (action == MOVE_FORWARD && reading_error)
        Request(requested_before, pending_move);
    else if (action == MOVE_FORWARD && older_available && row_count)
        Request(rows[row_count - 1].entry.sequence, PAGE_OLDER);
}

/* В режиме правки первое касание сохраняет ID записи для подтверждения. */
static void SelectRow(lv_event_t *event)
{
    size_t index = (size_t)(uintptr_t)lv_event_get_user_data(event);
    if (!active || pending || confirming || pair_confirming || composing || index >= row_count)
        return;
    if (managing && CanDelete()) {
        strcpy(delete_id, rows[index].entry.message.id);
        confirming = true;
        Visible(confirmation, true);
        Controls();
    } else if (open_action) {
        open_action(&rows[index].entry);
    }
}

static lv_obj_t *Button(lv_obj_t *parent, int x, int y, int width, const char *text, Action_t action)
{
    lv_obj_t *button = lv_obj_get_parent(Ui_Button(parent, x, y, width, text));
    lv_obj_add_event_cb(button, Click, LV_EVENT_CLICKED, (void *)(uintptr_t)action);
    return button;
}

static void BuildRow(lv_obj_t *root, unsigned index)
{
    Row_t *row = &rows[index];
    *row = (Row_t){0};
    int y = 104 + (int)index * 49;
    row->item = lv_obj_get_parent(Ui_Button(root, 180, y, ROW_WIDTH, ""));
    lv_obj_set_size(row->item, ROW_WIDTH, ROW_HEIGHT);
    lv_obj_set_y(row->item, y - ROW_HEIGHT / 2);
    lv_obj_set_style_pad_all(row->item, 0, LV_PART_MAIN);
    lv_obj_set_style_radius(row->item, 13, LV_PART_MAIN);
    lv_obj_set_style_bg_opa(row->item, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_bg_opa(row->item, LV_OPA_COVER, LV_STATE_PRESSED);
    lv_obj_add_event_cb(row->item, SelectRow, LV_EVENT_CLICKED, (void *)(uintptr_t)index);

    row->unheard = lv_obj_create(row->item);
    lv_obj_remove_style_all(row->unheard);
    lv_obj_clear_flag(row->unheard, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(row->unheard, 6, 6);
    lv_obj_set_pos(row->unheard, 8, 11);
    lv_obj_set_style_radius(row->unheard, LV_RADIUS_CIRCLE, LV_PART_MAIN);
    lv_obj_set_style_bg_opa(row->unheard, LV_OPA_COVER, LV_PART_MAIN);
    Ui_ThemeStyle(row->unheard, UI_TONE_ACCENT, LV_PART_MAIN);

    row->title.object = lv_label_create(row->item);
    lv_obj_set_width(row->title.object, ROW_WIDTH - 27);
    lv_obj_set_height(row->title.object, 25);
    lv_obj_set_pos(row->title.object, 20, 1);
    lv_label_set_long_mode(row->title.object, LV_LABEL_LONG_DOT);

    row->description.object = lv_label_create(row->item);
    lv_obj_set_width(row->description.object, ROW_WIDTH - 27);
    lv_label_set_long_mode(row->description.object, LV_LABEL_LONG_CLIP);
    lv_obj_set_pos(row->description.object, 20, 26);
    lv_obj_set_style_text_font(row->description.object, LV_FONT_DEFAULT, LV_PART_MAIN);
    Ui_ThemeStyle(row->description.object, UI_TONE_MUTED, LV_PART_MAIN);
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
    heading.object = Ui_Label(root, 29, 214, "");
    pair_label.object = Ui_Label(root, 65, 216, "");
    Ui_ThemeStyle(pair_label.object, UI_TONE_MUTED, LV_PART_MAIN);
    empty_label.object = Ui_Label(root, 170, 240, "");
    lv_label_set_long_mode(empty_label.object, LV_LABEL_LONG_WRAP);

    for (unsigned index = 0; index < MESSAGE_HISTORY_PAGE_COUNT; ++index)
        BuildRow(root, index);
    back_button = Button(root, 95, 302, 43, "<", MOVE_BACK);
    new_button = Button(root, 180, 302, 118, "Новое", CREATE);
    next_button = Button(root, 265, 302, 43, ">", MOVE_FORWARD);
    retry_button = Button(root, 180, 302, 124, "Повторить", MOVE_FORWARD);
    pair_accept = Button(root, 180, 302, 108, "Связать", PAIR_ACCEPT);
    pair_cancel = Button(root, 180, 302, 118, "Отвязать", PAIR_CANCEL);
    manage_button = Button(root, 250, 63, 104, "", MANAGE);
    manage_label.object = lv_obj_get_child(manage_button, 0);
    lv_obj_set_height(manage_button, 32);
    lv_obj_set_y(manage_button, 47);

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
    lv_obj_set_size(compose_popup, 268, 178);
    lv_obj_center(compose_popup);
    lv_obj_clear_flag(compose_popup, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_radius(compose_popup, 17, LV_PART_MAIN);
    lv_obj_set_style_bg_opa(compose_popup, LV_OPA_COVER, LV_PART_MAIN);
    Ui_ThemeStyle(compose_popup, UI_TONE_SCREEN, LV_PART_MAIN);
    Ui_Label(compose_popup, 15, 230, "Новое сообщение");
    Ui_ThemeStyle(Button(compose_popup, 72, 60, 106, "Голос", COMPOSE_VOICE), UI_TONE_ACTIVE, LV_PART_MAIN);
    Button(compose_popup, 196, 60, 106, "Сердце", COMPOSE_HEART);
    Button(compose_popup, 72, 109, 106, "Обнять", COMPOSE_HUG);
    Button(compose_popup, 196, 109, 106, "Цветок", COMPOSE_FLOWER);
    Button(compose_popup, 134, 154, 104, "Назад", COMPOSE_CANCEL);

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
    MessageHistory_Leave();
    pair_state = -1;
    MessageHistory_Pair(MESSAGE_PAIR_UNCONFIGURED);
}

void MessageHistory_Enter(void)
{
    card_checked = card_available = false;
    active = true;
    cursor_count = row_count = 0;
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
    if (card_available)
        Request(0, PAGE_SAME);
    else
        Controls();
}

void MessageHistory_Leave(void)
{
    active = pending = refresh_deferred = false;
    managing = false;
    pair_confirming = false;
    Visible(pair_confirmation, false);
    CancelDelete();
    SetComposePopup(false);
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

static void FinishRefresh(void)
{
    if (refresh_deferred) {
        refresh_deferred = false;
        Request(shown_before, PAGE_SAME);
    } else {
        Controls();
    }
}

/* Часовой пояс UTC отмечается рядом со временем. */
static void Description(Label_t *label, const Message_t *message)
{
    time_t stamp = (time_t)message->created_at;
    struct tm date;
    bool valid = message->created_at > 0 && (int64_t)stamp == message->created_at && gmtime_r(&stamp, &date);
    unsigned seconds = (unsigned)(((uint64_t)message->duration_ms + 999) / 1000);
    if (valid && seconds)
        Ui_Text(label, "%02d.%02d %02d:%02d UTC  %u:%02u",
            date.tm_mday, date.tm_mon + 1, date.tm_hour, date.tm_min, seconds / 60, seconds % 60);
    else if (valid)
        Ui_Text(label, "%02d.%02d %02d:%02d UTC", date.tm_mday, date.tm_mon + 1, date.tm_hour, date.tm_min);
    else if (seconds)
        Ui_Text(label, "%u:%02u", seconds / 60, seconds % 60);
    else
        Ui_Text(label, "");
}

static void RefreshRow(Row_t *row, const MessageArchiveEntry_t *entry)
{
    row->entry = *entry;
    const Message_t *message = &row->entry.message;
    bool wish = message->type == SPEECH_MESSAGE_WISH;
    char preview[sizeof(row->title.text)]; // Строка LVGL в байтах UTF-8
    if (message->text[0])
        snprintf(preview, sizeof(preview), "%s%s", wish ? "Пожелание  " : "", message->text);
    else
        snprintf(preview, sizeof(preview), "%s", wish ? "Пожелание" : "Сообщение");
    if (strcmp(preview, row->title.text)) {
        strcpy(row->title.text, preview);
        lv_label_set_text(row->title.object, preview);
    }
    Description(&row->description, message);
    lv_obj_set_y(row->title.object, row->description.text[0] ? 1 : 9);
    Visible(row->unheard, !message->heard);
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
}

void MessageHistory_Show(uint64_t before, const MessageArchiveEntry_t *entries, size_t count,
    bool has_older)
{
    if (!active)
        return;
    if (before != (pending ? requested_before : shown_before))
        return;
    if (!entries)
        count = 0;
    if (pending) {
        pending = false;
        reading_error = false;
        if (pending_move == PAGE_OLDER) {
            if (!count) {
                older_available = false;
                FinishRefresh();
                return;
            }
            if (cursor_count == CURSOR_COUNT) {
                memmove(cursors, cursors + 1, sizeof(cursors) - sizeof(cursors[0]));
                --cursor_count;
            }
            cursors[cursor_count++] = shown_before;
        } else if (pending_move == PAGE_NEWER && cursor_count) {
            --cursor_count;
        }
        shown_before = before;
    }

    row_count = LV_MIN(count, MESSAGE_HISTORY_PAGE_COUNT);
    older_available = has_older && row_count != 0;
    for (unsigned index = 0; index < MESSAGE_HISTORY_PAGE_COUNT; ++index) {
        bool selected = index < row_count;
        if (selected)
            RefreshRow(&rows[index], &entries[index]);
    }
    FinishRefresh();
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
