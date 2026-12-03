#include "speech_screen.h"

#include <string.h>
#include "ui/widgets.h"

enum {
    CAPTURE_WIDTH = 124, // Ширина основной кнопки, пиксели
    CAPTURE_X = 142,     // Центр основной кнопки рядом с воспроизведением, пиксели
    ANSWER_HEIGHT = 154 // Максимальная высота карточки ответа, пиксели
};

static Label_t caption, capture_label, send_label, answer_label;
static lv_obj_t *meter, *send_button, *icon, *answer_panel;
static int reply_mouth = -1; // Высота раскрытия рта, пиксели, -1 для микрофона
static TransportButton_t replay;
static void (*capture_action)(void);
static void (*replay_action)(void);
static void (*send_action)(void);

/* Значок расположен в собственной области для локальной перерисовки. */
static void DrawSpeech(lv_event_t *event)
{
    lv_area_t box;
    lv_obj_get_coords(lv_event_get_target(event), &box);
    lv_draw_ctx_t *context = lv_event_get_draw_ctx(event);
    int x = (box.x1 + box.x2 + 1) / 2;
    int y = box.y1 + 8;

    lv_draw_rect_dsc_t capsule;
    lv_draw_rect_dsc_init(&capsule);
    capsule.bg_color = Ui_ThemeTone(UI_TONE_ACCENT);
    capsule.radius = LV_RADIUS_CIRCLE;
    if (reply_mouth >= 0) {
        y += 12;
        lv_area_t left = {x - 23, y + 11, x - 13, y + 23};
        lv_area_t right = {x + 13, y + 11, x + 23, y + 23};
        lv_area_t mouth = {x - 9, y + 37 - reply_mouth / 2, x + 9, y + 37 + reply_mouth / 2};
        lv_draw_rect(context, &capsule, &left);
        lv_draw_rect(context, &capsule, &right);
        lv_draw_rect(context, &capsule, &mouth);
        return;
    }
    lv_area_t grille = {x - 11, y, x + 11, y + 38};
    lv_draw_rect(context, &capsule, &grille);

    lv_draw_arc_dsc_t holder;
    lv_draw_arc_dsc_init(&holder);
    holder.color = capsule.bg_color;
    holder.width = 3;
    holder.rounded = 1;
    lv_point_t center = {x, y + 25};
    lv_draw_arc(context, &holder, &center, 20, 0, 180);

    lv_draw_line_dsc_t stand;
    lv_draw_line_dsc_init(&stand);
    stand.color = capsule.bg_color;
    stand.width = 3;
    stand.round_start = stand.round_end = 1;
    lv_point_t top = {x, y + 43}, foot = {x, y + 53};
    lv_point_t left = {x - 10, foot.y}, right = {x + 10, foot.y};
    lv_draw_line(context, &stand, &top, &foot);
    lv_draw_line(context, &stand, &left, &right);
}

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

void SpeechScreen_Build(lv_obj_t *root, void (*capture_or_cancel)(void), void (*replay_or_stop)(void),
    void (*send_clip)(void))
{
    capture_action = capture_or_cancel;
    replay_action = replay_or_stop;
    send_action = send_clip;
    Ui_Label(root, 40, 190, "Речь");

    icon = lv_obj_create(root);
    lv_obj_remove_style_all(icon);
    lv_obj_clear_flag(icon, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(icon, 64, 72);
    lv_obj_align(icon, LV_ALIGN_TOP_MID, 0, 92);
    lv_obj_add_event_cb(icon, DrawSpeech, LV_EVENT_DRAW_MAIN, NULL);

    meter = lv_bar_create(root);
    lv_obj_remove_style_all(meter);
    lv_obj_set_size(meter, 104, 7);
    lv_obj_align(meter, LV_ALIGN_TOP_MID, 0, 176);
    lv_obj_set_style_radius(meter, LV_RADIUS_CIRCLE, LV_PART_MAIN);
    lv_obj_set_style_radius(meter, LV_RADIUS_CIRCLE, LV_PART_INDICATOR);
    Ui_ThemeStyle(meter, UI_TONE_CARD, LV_PART_MAIN);
    Ui_ThemeStyle(meter, UI_TONE_ACCENT, LV_PART_INDICATOR);
    lv_obj_set_style_bg_opa(meter, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_bg_opa(meter, LV_OPA_COVER, LV_PART_INDICATOR);

    answer_panel = lv_obj_create(root);
    lv_obj_remove_style_all(answer_panel);
    lv_obj_set_size(answer_panel, 254, ANSWER_HEIGHT);
    lv_obj_align(answer_panel, LV_ALIGN_CENTER, 0, -25);
    lv_obj_set_style_radius(answer_panel, 18, 0);
    Ui_ThemeStyle(answer_panel, UI_TONE_CARD, LV_PART_MAIN);
    lv_obj_set_style_bg_opa(answer_panel, LV_OPA_COVER, 0);
    lv_obj_set_style_pad_bottom(answer_panel, 12, 0);
    lv_obj_set_scroll_dir(answer_panel, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(answer_panel, LV_SCROLLBAR_MODE_ACTIVE);
    answer_label.object = Ui_Label(answer_panel, 24, 226, "");
    lv_label_set_long_mode(answer_label.object, LV_LABEL_LONG_WRAP);

    caption = (Label_t){.object = Ui_Label(root, 213, 230, "")};
    capture_label = (Label_t){.object = Ui_Button(root, 180, 271, CAPTURE_WIDTH, "")};
    lv_obj_add_event_cb(lv_obj_get_parent(capture_label.object), Capture, LV_EVENT_CLICKED, NULL);
    lv_obj_t *play_label = Ui_Button(root, 245, 271, 58, "");
    Ui_TransportAttach(&replay, play_label, TRANSPORT_PLAY);
    lv_obj_add_event_cb(replay.button, Replay, LV_EVENT_CLICKED, NULL);
    send_label.object = Ui_Button(root, 180, 321, 128, "");
    send_button = lv_obj_get_parent(send_label.object);
    lv_obj_add_event_cb(send_button, Send, LV_EVENT_CLICKED, NULL);
    SpeechScreen_Show(SPEECH_STATUS_IDLE, 0, 0, false, false, false, NULL);
}

void SpeechScreen_Show(SpeechStatus_t status, unsigned level, unsigned milliseconds, bool playing, bool can_send,
    bool replying, const char *answer)
{
    if (!meter)
        return;

    static const char *const labels[] = { // Подпись по состоянию сессии
        [SPEECH_STATUS_IDLE] = "",
        [SPEECH_STATUS_WAITING] = "Говорите",
        [SPEECH_STATUS_ACTIVE] = "Слушаю",
        [SPEECH_STATUS_READY] = "Фраза",
        [SPEECH_STATUS_EMPTY] = "Тишина",
        [SPEECH_STATUS_BUSY] = "Занято",
        [SPEECH_STATUS_INTERRUPTED] = "Прервано",
        [SPEECH_STATUS_ERROR] = "Ошибка",
        [SPEECH_STATUS_SENDING] = "Отправляю",
        [SPEECH_STATUS_APPLIED] = "Принято",
        [SPEECH_STATUS_UNKNOWN] = "Не распознано",
        [SPEECH_STATUS_GATEWAY_ERROR] = "Ошибка шлюза",
        [SPEECH_STATUS_OFFLINE] = "Нет Wi-Fi",
        [SPEECH_STATUS_SYNC_TIME] = "Сверка времени",
        [SPEECH_STATUS_TIMEOUT] = "Нет ответа",
        [SPEECH_STATUS_ANSWER] = "Голосовой ответ"
    };
    bool listening = status == SPEECH_STATUS_WAITING || status == SPEECH_STATUS_ACTIVE;
    bool ready = status == SPEECH_STATUS_READY;
    bool answering = status == SPEECH_STATUS_ANSWER && answer && *answer;
    if (answering) {
        lv_obj_add_flag(icon, LV_OBJ_FLAG_HIDDEN);
        lv_obj_clear_flag(answer_panel, LV_OBJ_FLAG_HIDDEN);
        if (strcmp(answer_label.text, answer)) {
            Ui_Text(&answer_label, "%s", answer);
            lv_obj_update_layout(answer_panel);
            lv_obj_set_height(answer_panel, LV_MIN(ANSWER_HEIGHT, lv_obj_get_height(answer_label.object) + 24));
            lv_obj_scroll_to_y(answer_panel, 0, LV_ANIM_OFF);
        }
    }
    else {
        lv_obj_clear_flag(icon, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(answer_panel, LV_OBJ_FLAG_HIDDEN);
        Ui_Text(&answer_label, "");
    }
    if (answering || replying)
        lv_obj_add_flag(meter, LV_OBJ_FLAG_HIDDEN);
    else
        lv_obj_clear_flag(meter, LV_OBJ_FLAG_HIDDEN);
    int mouth = replying ? 4 + (int)(level > 50 ? 50 : level) / 3 : -1;
    if (mouth != reply_mouth) {
        reply_mouth = mouth;
        lv_obj_invalidate(icon);
    }
    lv_bar_set_value(meter, listening ? (level > 100 ? 100 : level) : 0, LV_ANIM_OFF);
    unsigned index = (unsigned)status;
    const char *title = !answering && index < sizeof(labels) / sizeof(*labels) ? labels[index] : "";
    if (ready)
        Ui_Text(&caption, "%s  %u,%u с", title, milliseconds / 1000, milliseconds / 100 % 10);
    else
        Ui_Text(&caption, "%s", title);
    Ui_Text(&capture_label, "%s", replying ? "Стоп" : listening || status == SPEECH_STATUS_SENDING ? "Отмена" : "Запись");

    lv_obj_set_x(lv_obj_get_parent(capture_label.object), (ready ? CAPTURE_X : 180) - CAPTURE_WIDTH / 2);
    if (ready)
        lv_obj_clear_flag(replay.button, LV_OBJ_FLAG_HIDDEN);
    else
        lv_obj_add_flag(replay.button, LV_OBJ_FLAG_HIDDEN);
    if (can_send) {
        Ui_Text(&send_label, "%s", ready ? "Отправить" : "Повторить");
        lv_obj_clear_flag(send_button, LV_OBJ_FLAG_HIDDEN);
    }
    else
        lv_obj_add_flag(send_button, LV_OBJ_FLAG_HIDDEN);
    Ui_TransportUpdate(&replay, playing ? TRANSPORT_STOP : TRANSPORT_PLAY);
}
