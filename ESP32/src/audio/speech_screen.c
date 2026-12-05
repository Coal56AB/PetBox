#include "speech_screen.h"

#include <string.h>
#include "ui/widgets.h"

enum { PRIMARY_WIDTH = 116, PRIMARY_Y = 315, READY_Y = 307,
    DRAFT_CONTROL_Y = 55, DRAFT_CONTROL_HEIGHT = 36,
    ANSWER_Y = 258, ANSWER_HEIGHT = 57, ANSWER_ACTION_Y = 54,
    LISTEN_RING_DIAMETER = 352, LISTEN_RING_WIDTH = 3, LISTEN_RING_UPDATE_MS = 90 };
static Label_t caption, capture_label, send_label, answer_label, kind_label;
static lv_obj_t *overlay, *send_button, *answer_panel, *listen_ring;
static uint32_t listen_ring_tick; // Последнее обновление яркости, мс
static unsigned listen_ring_level; // Сглаженный уровень, 0-100
static TransportButton_t replay;
static void (*capture_action)(void);
static void (*replay_action)(void);
static void (*send_action)(void);
static void (*kind_action)(void);
/* Внешние команды срабатывают только при доступном действии. */
static void Capture(lv_event_t *event)
{
    (void)event;
    if (capture_action)
        capture_action();
}

static void Replay(lv_event_t *event)
{
    (void)event;
    if (!lv_obj_has_flag(replay.button, LV_OBJ_FLAG_HIDDEN) && replay_action)
        replay_action();
}

static void Send(lv_event_t *event)
{
    (void)event;
    if (!lv_obj_has_flag(send_button, LV_OBJ_FLAG_HIDDEN) && send_action)
        send_action();
}

static void ChangeKind(lv_event_t *event)
{
    (void)event;
    if (kind_action)
        kind_action();
}

/* Управление остается в краевых зонах полноэкранного лица. */
void SpeechScreen_Build(lv_obj_t *root, void (*capture_or_cancel)(void), void (*replay_or_stop)(void),
    void (*send_clip)(void), void (*change_kind)(void))
{
    capture_action = capture_or_cancel;
    replay_action = replay_or_stop;
    send_action = send_clip;
    kind_action = change_kind;

    overlay = lv_obj_create(root);
    lv_obj_remove_style_all(overlay);
    lv_obj_set_size(overlay, LV_PCT(100), LV_PCT(100));
    lv_obj_clear_flag(overlay, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(overlay, LV_OBJ_FLAG_HIDDEN);

    listen_ring = lv_obj_create(overlay);
    lv_obj_remove_style_all(listen_ring);
    lv_obj_set_size(listen_ring, LISTEN_RING_DIAMETER, LISTEN_RING_DIAMETER);
    lv_obj_center(listen_ring);
    lv_obj_set_style_radius(listen_ring, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_border_width(listen_ring, LISTEN_RING_WIDTH, 0);
    lv_obj_clear_flag(listen_ring, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(listen_ring, LV_OBJ_FLAG_HIDDEN);

    answer_panel = lv_obj_create(overlay);
    lv_obj_remove_style_all(answer_panel);
    lv_obj_set_size(answer_panel, 190, ANSWER_HEIGHT);
    lv_obj_align(answer_panel, LV_ALIGN_TOP_MID, 0, ANSWER_Y);
    lv_obj_set_style_radius(answer_panel, 15, 0);
    Ui_ThemeStyle(answer_panel, UI_TONE_CARD, LV_PART_MAIN);
    lv_obj_set_style_bg_opa(answer_panel, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_bottom(answer_panel, 4, 0);
    lv_obj_set_scroll_dir(answer_panel, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(answer_panel, LV_SCROLLBAR_MODE_AUTO);
    Ui_ThemeStyle(answer_panel, UI_TONE_ACCENT, LV_PART_SCROLLBAR);
    lv_obj_set_style_bg_opa(answer_panel, LV_OPA_COVER, LV_PART_SCROLLBAR);
    lv_obj_set_style_width(answer_panel, 3, LV_PART_SCROLLBAR);
    lv_obj_set_style_pad_right(answer_panel, 5, LV_PART_SCROLLBAR);
    lv_obj_set_style_pad_top(answer_panel, 4, LV_PART_SCROLLBAR);
    lv_obj_set_style_pad_bottom(answer_panel, 4, LV_PART_SCROLLBAR);
    answer_label.object = Ui_Label(answer_panel, 17, 164, "");
    lv_label_set_long_mode(answer_label.object, LV_LABEL_LONG_WRAP);

    caption.object = Ui_Label(overlay, 278, 224, "");
    capture_label.object = Ui_Button(overlay, 180, PRIMARY_Y, PRIMARY_WIDTH, "");
    lv_obj_add_event_cb(lv_obj_get_parent(capture_label.object), Capture, LV_EVENT_CLICKED, NULL);
    lv_obj_t *play_label = Ui_Button(overlay, 111, READY_Y, 62, "");
    Ui_TransportAttach(&replay, play_label, TRANSPORT_PLAY);
    lv_obj_add_event_cb(replay.button, Replay, LV_EVENT_CLICKED, NULL);
    send_label.object = Ui_Button(overlay, 218, READY_Y, 124, "");
    send_button = lv_obj_get_parent(send_label.object);
    lv_obj_add_event_cb(send_button, Send, LV_EVENT_CLICKED, NULL);
    kind_label.object = Ui_Button(overlay, 232, DRAFT_CONTROL_Y, 132, "Авто");
    lv_obj_t *kind_button = lv_obj_get_parent(kind_label.object);
    lv_obj_set_y(kind_button, DRAFT_CONTROL_Y - DRAFT_CONTROL_HEIGHT / 2);
    lv_obj_set_height(kind_button, DRAFT_CONTROL_HEIGHT);
    lv_obj_add_event_cb(kind_button, ChangeKind, LV_EVENT_CLICKED, NULL);
}

void SpeechScreen_Visible(bool visible)
{
    if (visible)
        lv_obj_clear_flag(overlay, LV_OBJ_FLAG_HIDDEN);
    else
        lv_obj_add_flag(overlay, LV_OBJ_FLAG_HIDDEN);
}

/* Вертикальная прокрутка принадлежит доступному текстовому ответу. */
bool SpeechScreen_AnswerAt(int x, int y)
{
    if (!answer_panel || lv_obj_has_flag(answer_panel, LV_OBJ_FLAG_HIDDEN))
        return false;
    lv_area_t box;
    lv_obj_get_coords(answer_panel, &box);
    return x >= box.x1 && x <= box.x2 && y >= box.y1 && y <= box.y2;
}

static void Visible(lv_obj_t *object, bool visible)
{
    if (lv_obj_has_flag(object, LV_OBJ_FLAG_HIDDEN) != visible)
        return;
    if (visible)
        lv_obj_clear_flag(object, LV_OBJ_FLAG_HIDDEN);
    else
        lv_obj_add_flag(object, LV_OBJ_FLAG_HIDDEN);
}

void SpeechScreen_Show(SpeechStatus_t status, unsigned milliseconds, bool playing, bool can_send,
    bool replying, const char *answer, SpeechMessageKind_t kind, bool conversation,
    unsigned microphone_level, unsigned playback_level)
{
    static const char *const labels[] = { // Подпись по состоянию сессии
        [SPEECH_STATUS_IDLE] = "",
        [SPEECH_STATUS_READY] = "Фраза",
        [SPEECH_STATUS_EMPTY] = "Не услышал",
        [SPEECH_STATUS_BUSY] = "Занято",
        [SPEECH_STATUS_INTERRUPTED] = "Прервано",
        [SPEECH_STATUS_SENDING] = "Отправляю",
        [SPEECH_STATUS_ERROR] = "Ошибка",
        [SPEECH_STATUS_APPLIED] = "Принято",
        [SPEECH_STATUS_UNKNOWN] = "Не распознано",
        [SPEECH_STATUS_GATEWAY_ERROR] = "Голос недоступен",
        [SPEECH_STATUS_OFFLINE] = "Нет Wi-Fi",
        [SPEECH_STATUS_SYNC_TIME] = "Сверка времени",
        [SPEECH_STATUS_TIMEOUT] = "Нет ответа",
        [SPEECH_STATUS_DRAFT_SAVED] = "В очереди",
        [SPEECH_STATUS_DRAFT_SENT] = "Отправлено",
        [SPEECH_STATUS_DRAFT_DELIVERED] = "Доставлено"
    };
    bool listening = status == SPEECH_STATUS_WAITING || status == SPEECH_STATUS_ACTIVE;
    bool ready = status == SPEECH_STATUS_READY;
    bool answering = status == SPEECH_STATUS_ANSWER && answer && *answer;
    Visible(answer_panel, answering);
    if (answering && strcmp(answer_label.text, answer)) {
        Ui_Text(&answer_label, "%s", answer);
        lv_obj_update_layout(answer_label.object);
        lv_obj_set_height(answer_panel, LV_MIN(lv_obj_get_height(answer_label.object) + 8, ANSWER_HEIGHT));
        lv_obj_scroll_to_y(answer_panel, 0, LV_ANIM_OFF);
    } else if (!answering)
        Ui_Text(&answer_label, "");

    bool ring_visible = conversation || listening;
    bool ring_opening = ring_visible && lv_obj_has_flag(listen_ring, LV_OBJ_FLAG_HIDDEN);
    Visible(listen_ring, ring_visible);
    if (ring_visible && (ring_opening || lv_tick_elaps(listen_ring_tick) >= LISTEN_RING_UPDATE_MS)) {
        unsigned input = listening ? microphone_level * 5 : replying ? playback_level * 2 : 0;
        input = LV_MIN(input, 100u);
        listen_ring_level = ring_opening || input > listen_ring_level ? input :
            (2 * listen_ring_level + input) / 3;
        listen_ring_tick = lv_tick_get();
        lv_color_t color = Ui_ThemeTone(UI_TONE_ACCENT);
        unsigned steps = listen_ring_level / 10;
        lv_opa_t opacity = LV_OPA_40 + (LV_OPA_COVER - LV_OPA_40) * steps / 10;
        if (lv_obj_get_style_border_color(listen_ring, 0).full != color.full)
            lv_obj_set_style_border_color(listen_ring, color, 0);
        if (lv_obj_get_style_border_opa(listen_ring, 0) != opacity)
            lv_obj_set_style_border_opa(listen_ring, opacity, 0);
    }
    unsigned index = (unsigned)status;
    const char *title = index < sizeof(labels) / sizeof(*labels) && labels[index] ? labels[index] : "";
    bool routine = conversation && (status == SPEECH_STATUS_EMPTY || status == SPEECH_STATUS_APPLIED || ready);
    if (listening)
        title = "Говорите";
    else if (!conversation && !can_send && status == SPEECH_STATUS_IDLE)
        title = "Нажмите и говорите";
    Visible(caption.object, !answering && !routine && *title);
    if (ready)
        Ui_Text(&caption, "%s  %u,%u с", title, milliseconds / 1000, milliseconds / 100 % 10);
    else
        Ui_Text(&caption, "%s", title);

    lv_obj_t *capture = lv_obj_get_parent(capture_label.object);
    lv_obj_set_x(capture, can_send ? 69 : ready ? 157 : 180 - PRIMARY_WIDTH / 2);
    int action_y = answering ? ANSWER_ACTION_Y : can_send ? DRAFT_CONTROL_Y : ready ? READY_Y : PRIMARY_Y;
    int action_height = can_send ? DRAFT_CONTROL_HEIGHT : 43;
    lv_obj_set_y(capture, action_y - action_height / 2);
    lv_obj_set_width(capture, can_send ? 90 : PRIMARY_WIDTH);
    lv_obj_set_height(capture, action_height);
    Ui_Text(&capture_label, "%s", replying ? "Стоп" : listening || status == SPEECH_STATUS_SENDING ?
        "Отмена" : ready || can_send ? "Заново" : "Начать");
    Visible(replay.button, ready);
    Visible(lv_obj_get_parent(kind_label.object), can_send);
    Visible(send_button, can_send);
    if (can_send) {
        const char *kind_name = kind == SPEECH_MESSAGE_WISH ? "Пожелание" :
            kind == SPEECH_MESSAGE_MESSAGE ? "Сообщение" : "Авто";
        Ui_Text(&kind_label, "%s", kind_name);
        Ui_Text(&send_label, "%s", ready ? "Отправить" : "Повторить");
    }
    Ui_TransportUpdate(&replay, playing ? TRANSPORT_STOP : TRANSPORT_PLAY);
}
