#include "speech_screen.h"

#include <string.h>
#include "ui/widgets.h"
#include "ui/media_layout.h"
#include "speech_assets.inc"

enum { PRIMARY_WIDTH = 116, RETRY_WIDTH = 142, PRIMARY_Y = 315, READY_Y = 307,
    DRAFT_CONTROL_Y = 55, DRAFT_CONTROL_HEIGHT = 36,
    ANSWER_Y = 258, ANSWER_HEIGHT = 57, ANSWER_WIDTH = 228, ANSWER_ACTION_Y = 54,
    LISTEN_RING_DIAMETER = 352, LISTEN_RING_WIDTH = 3, LISTEN_RING_UPDATE_MS = 90,
    VOICE_METER_COLUMNS = 13, VOICE_METER_STEP_MS = 70 };
static Label_t caption, capture_label, send_label, answer_label, kind_label;
static lv_obj_t *overlay, *send_button, *answer_panel, *listen_ring, *failure_ring;
static uint32_t listen_ring_tick; // Последнее обновление яркости, мс
static unsigned listen_ring_level; // Сглаженный уровень, 0-100
static TransportButton_t replay;
static lv_obj_t *personal_panel, *personal_dot, *personal_mic, *personal_meter, *personal_progress;
static lv_obj_t *personal_send;
static Label_t personal_time, personal_notice;
static lv_obj_t *personal_record_title, *personal_ready_title;
static lv_obj_t *personal_capture, *personal_replay, *personal_capture_icon, *personal_replay_icon;
static uint8_t personal_levels[VOICE_METER_COLUMNS]; // Последние уровни от старого к новому
static uint32_t personal_meter_tick, personal_replay_tick, personal_capture_tick; // Метки плавного индикатора и предпрослушивания
static bool speech_visible, personal_prev_capturing, personal_prev_playing;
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
    if (!lv_obj_has_flag(lv_event_get_target(event), LV_OBJ_FLAG_HIDDEN) && replay_action)
        replay_action();
}

static void Send(lv_event_t *event)
{
    if (!lv_obj_has_flag(lv_event_get_target(event), LV_OBJ_FLAG_HIDDEN) && send_action)
        send_action();
}

static void ChangeKind(lv_event_t *event)
{
    (void)event;
    if (kind_action)
        kind_action();
}

static void DrawVoiceMeter(lv_event_t *event)
{
    lv_area_t box;
    lv_obj_get_coords(lv_event_get_target(event), &box);
    lv_draw_ctx_t *context = lv_event_get_draw_ctx(event);
    lv_draw_rect_dsc_t fill;
    lv_draw_rect_dsc_init(&fill);
    fill.bg_opa = LV_OPA_COVER;
    fill.radius = LV_RADIUS_CIRCLE;
    for (unsigned index = 0; index < VOICE_METER_COLUMNS; ++index) {
        unsigned level = personal_levels[index];
        int height = 6 + (int)(level * 35 / 100);
        int x = box.x1 + (int)index * 12;
        int y = box.y1 + (42 - height) / 2;
        lv_area_t column = {x, y, x + 5, y + height - 1}; // Область столбца
        fill.bg_color = MediaTone(height >= 19 ? MEDIA_ACCENT : MEDIA_TRACK);
        lv_draw_rect(context, &fill, &column);
    }
}

static void BuildPersonal(lv_obj_t *root)
{
    personal_panel = MediaShape(root, 0, 0, 360, 360, 0, MEDIA_BACKGROUND);
    lv_obj_add_flag(personal_panel, LV_OBJ_FLAG_HIDDEN);
    personal_record_title = MediaMask(personal_panel, 180, 53, &recording_title, MEDIA_TEXT);
    personal_ready_title = MediaMask(personal_panel, 180, 53, &recording_ready_title, MEDIA_TEXT);
    personal_time.object = Ui_Label(personal_panel, 151, 190, "");
    MediaLabel(personal_time.object, &petbox_ui_counter_font, MEDIA_TEXT);
    personal_notice.object = Ui_Label(personal_panel, 183, 224, "");
    MediaLabel(personal_notice.object, &petbox_ui_font, MEDIA_MUTED);

    personal_dot = MediaShape(personal_panel, 228, 50, 8, 8, 4, MEDIA_RECORDING);
    personal_mic = MediaMask(personal_panel, 180, 105, &mic_icon, MEDIA_ACCENT);
    personal_meter = MediaShape(personal_panel, 105, 191, 150, 42, 0, MEDIA_BACKGROUND);
    lv_obj_add_event_cb(personal_meter, DrawVoiceMeter, LV_EVENT_DRAW_MAIN_END, NULL);

    personal_progress = lv_slider_create(personal_panel);
    lv_obj_remove_style_all(personal_progress);
    lv_obj_clear_flag(personal_progress, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_pos(personal_progress, 78, 156);
    lv_obj_set_size(personal_progress, 204, 8);
    lv_obj_set_style_radius(personal_progress, LV_RADIUS_CIRCLE, LV_PART_MAIN);
    lv_obj_set_style_radius(personal_progress, LV_RADIUS_CIRCLE, LV_PART_INDICATOR);
    lv_obj_set_style_radius(personal_progress, LV_RADIUS_CIRCLE, LV_PART_KNOB);
    lv_obj_set_style_pad_all(personal_progress, 8, LV_PART_KNOB);
    MediaStyle(personal_progress, MEDIA_TRACK, LV_STYLE_BG_COLOR, LV_PART_MAIN);
    MediaStyle(personal_progress, MEDIA_ACCENT, LV_STYLE_BG_COLOR, LV_PART_INDICATOR);
    MediaStyle(personal_progress, MEDIA_ACCENT, LV_STYLE_BG_COLOR, LV_PART_KNOB);
    lv_obj_set_style_bg_opa(personal_progress, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_bg_opa(personal_progress, LV_OPA_COVER, LV_PART_INDICATOR);
    lv_obj_set_style_bg_opa(personal_progress, LV_OPA_COVER, LV_PART_KNOB);

    personal_capture = MediaControl(personal_panel, 180, 281, 60, &mic_icon, true, &personal_capture_icon, Capture);
    MediaStyle(personal_capture, MEDIA_SELECTED, LV_STYLE_BG_COLOR, LV_STATE_CHECKED);
    MediaStyle(personal_capture_icon, MEDIA_TEXT, LV_STYLE_IMG_RECOLOR, LV_STATE_CHECKED);
    personal_replay = MediaControl(personal_panel, 220, 216, 52, &play_icon, false, &personal_replay_icon, Replay);
    personal_send = MediaShape(personal_panel, 104, 269, 152, 49, 24, MEDIA_ACCENT);
    lv_obj_add_flag(personal_send, LV_OBJ_FLAG_CLICKABLE);
    MediaMask(personal_send, 27, 24, &send_icon, MEDIA_ON_ACCENT);
    MediaMask(personal_send, 89, 24, &send_text, MEDIA_ON_ACCENT);
    lv_obj_add_event_cb(personal_send, Send, LV_EVENT_CLICKED, NULL);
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

    failure_ring = lv_obj_create(overlay);
    lv_obj_remove_style_all(failure_ring);
    lv_obj_set_size(failure_ring, LISTEN_RING_DIAMETER, LISTEN_RING_DIAMETER);
    lv_obj_center(failure_ring);
    lv_obj_set_style_radius(failure_ring, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_border_width(failure_ring, LISTEN_RING_WIDTH, 0);
    lv_obj_set_style_border_color(failure_ring, MediaTone(MEDIA_RECORDING), 0);
    lv_obj_clear_flag(failure_ring, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(failure_ring, LV_OBJ_FLAG_HIDDEN);
    MediaShape(failure_ring, LISTEN_RING_DIAMETER / 2 - 2 - LISTEN_RING_WIDTH, 8, 4, 12, 2, MEDIA_RECORDING);
    MediaShape(failure_ring, LISTEN_RING_DIAMETER / 2 - 2 - LISTEN_RING_WIDTH, 23, 4, 4, 2, MEDIA_RECORDING);

    answer_panel = lv_obj_create(overlay);
    lv_obj_remove_style_all(answer_panel);
    lv_obj_set_size(answer_panel, ANSWER_WIDTH, ANSWER_HEIGHT);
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
    answer_label.object = Ui_Label(answer_panel, 17, ANSWER_WIDTH - 26, "");
    lv_label_set_long_mode(answer_label.object, LV_LABEL_LONG_WRAP);

    caption.object = Ui_Label(overlay, 278, 224, "");
    Ui_ThemeStyle(caption.object, UI_TONE_TEXT, LV_PART_MAIN);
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
    BuildPersonal(root);
}

void SpeechScreen_Visible(bool visible)
{
    speech_visible = visible;
    if (visible) {
        lv_obj_clear_flag(overlay, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(overlay, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(personal_panel, LV_OBJ_FLAG_HIDDEN);
        personal_prev_capturing = personal_prev_playing = false;
    }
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

/* Личное голосовое отделяет захват, проверку фразы и явную отправку. */
static void ShowPersonal(SpeechStatus_t status, bool playing, bool can_send, unsigned level, unsigned duration_ms)
{
    bool capturing = status == SPEECH_STATUS_WAITING || status == SPEECH_STATUS_ACTIVE;
    bool reviewing = status == SPEECH_STATUS_READY || can_send;
    bool delivery = status == SPEECH_STATUS_DRAFT_SAVED || status == SPEECH_STATUS_DRAFT_SENT ||
        status == SPEECH_STATUS_DRAFT_DELIVERED;
    Visible(personal_record_title, !reviewing);
    Visible(personal_ready_title, reviewing);
    const char *notice = status == SPEECH_STATUS_EMPTY ? "Не услышал" :
        status == SPEECH_STATUS_ERROR ? "Ошибка записи" :
        status == SPEECH_STATUS_INTERRUPTED ? "Запись прервана" :
        status == SPEECH_STATUS_DRAFT_SAVED ? "В очереди" :
        status == SPEECH_STATUS_DRAFT_SENT ? "Отправлено" :
        status == SPEECH_STATUS_DRAFT_DELIVERED ? "Доставлено" : "";
    Ui_Text(&personal_notice, "%s", notice);
    Visible(personal_notice.object, *notice);
    Visible(personal_dot, capturing);
    Visible(personal_mic, !reviewing && !delivery);
    Visible(personal_meter, capturing);
    Visible(personal_time.object, capturing || reviewing);
    if (capturing && !personal_prev_capturing)
        personal_capture_tick = lv_tick_get();
    if (capturing || reviewing) {
        if (capturing && !duration_ms)
            duration_ms = lv_tick_elaps(personal_capture_tick);
        unsigned seconds = duration_ms / 1000;
        lv_obj_set_style_text_font(personal_time.object,
            reviewing ? &petbox_ui_number_font : &petbox_ui_counter_font, LV_PART_MAIN);
        Ui_Text(&personal_time, "%u:%02u", seconds / 60, seconds % 60);
        lv_obj_align(personal_time.object, LV_ALIGN_CENTER, 0, reviewing ? -68 : -29);
    }

    if (capturing && (!personal_prev_capturing || lv_tick_elaps(personal_meter_tick) >= VOICE_METER_STEP_MS)) {
        if (!personal_prev_capturing)
            memset(personal_levels, 0, sizeof(personal_levels));
        memmove(personal_levels, personal_levels + 1, sizeof(personal_levels) - 1);
        personal_levels[VOICE_METER_COLUMNS - 1] = LV_MIN(level * 5u, 100u);
        personal_meter_tick = lv_tick_get();
        lv_obj_invalidate(personal_meter);
    }
    personal_prev_capturing = capturing;

    int size = reviewing ? 52 : 60;
    lv_obj_set_pos(personal_capture, reviewing ? 114 : 150, reviewing ? 190 : 251);
    lv_obj_set_size(personal_capture, size, size);
    if (reviewing) {
        lv_obj_add_state(personal_capture, LV_STATE_CHECKED);
        lv_obj_add_state(personal_capture_icon, LV_STATE_CHECKED);
    } else {
        lv_obj_clear_state(personal_capture, LV_STATE_CHECKED);
        lv_obj_clear_state(personal_capture_icon, LV_STATE_CHECKED);
    }
    lv_img_set_src(personal_capture_icon, reviewing ? &reset_icon : capturing ? &stop_icon : &mic_icon);
    lv_obj_center(personal_capture_icon);
    Visible(personal_capture, !playing && !delivery);
    Visible(personal_replay, reviewing);
    lv_img_set_src(personal_replay_icon, playing ? &pause_icon : &play_icon);
    Visible(personal_send, can_send && !playing);
    Visible(personal_progress, reviewing);
    if (playing && !personal_prev_playing)
        personal_replay_tick = lv_tick_get();
    if (reviewing) {
        unsigned elapsed = playing ? lv_tick_elaps(personal_replay_tick) : 0;
        lv_bar_set_value(personal_progress, duration_ms ? LV_MIN((uint64_t)elapsed * 100u / duration_ms, 100u) : 0,
            LV_ANIM_OFF);
    }
    personal_prev_playing = playing;
}

void SpeechScreen_Show(SpeechStatus_t status, bool playing, bool can_send,
    bool replying, const char *answer, SpeechMessageKind_t kind, bool conversation,
    unsigned microphone_level, unsigned playback_level, bool personal, unsigned duration_ms, bool reading)
{
    Visible(overlay, speech_visible && !personal);
    Visible(personal_panel, speech_visible && personal);
    if (personal) {
        ShowPersonal(status, playing, can_send, microphone_level, duration_ms);
        return;
    }
    static const char *const labels[] = { // Ошибки и подтверждения доставки
        [SPEECH_STATUS_EMPTY] = "Не услышал",
        [SPEECH_STATUS_BUSY] = "Занято",
        [SPEECH_STATUS_INTERRUPTED] = "Прервано",
        [SPEECH_STATUS_ERROR] = "Ошибка",
        [SPEECH_STATUS_UNKNOWN] = "Не распознано",
        [SPEECH_STATUS_OFFLINE] = "Нет Wi-Fi",
        [SPEECH_STATUS_DRAFT_SAVED] = "В очереди",
        [SPEECH_STATUS_DRAFT_SENT] = "Отправлено",
        [SPEECH_STATUS_DRAFT_DELIVERED] = "Доставлено"
    };
    bool listening = status == SPEECH_STATUS_WAITING || status == SPEECH_STATUS_ACTIVE;
    bool ready = status == SPEECH_STATUS_READY;
    bool answering = (reading || status == SPEECH_STATUS_ANSWER) && answer && *answer;
    Visible(answer_panel, answering);
    if (answering && strcmp(answer_label.text, answer)) {
        Ui_Text(&answer_label, "%s", answer);
        lv_obj_update_layout(answer_label.object);
        lv_obj_set_height(answer_panel, LV_MIN(lv_obj_get_height(answer_label.object) + 8, ANSWER_HEIGHT));
        lv_obj_scroll_to_y(answer_panel, 0, LV_ANIM_OFF);
    } else if (!answering)
        Ui_Text(&answer_label, "");

    bool failed = status == SPEECH_STATUS_TIMEOUT || status == SPEECH_STATUS_GATEWAY_ERROR;
    Visible(failure_ring, !reading && failed);
    bool ring_visible = !reading && !failed && (conversation || listening || replying ||
        status == SPEECH_STATUS_SENDING || status == SPEECH_STATUS_SYNC_TIME);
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
    Visible(caption.object, !reading && *title && !(conversation && status == SPEECH_STATUS_EMPTY));
    Ui_Text(&caption, "%s", title);

    lv_obj_t *capture = lv_obj_get_parent(capture_label.object);
    Visible(capture, !reading);
    int action_width = can_send ? 90 : failed ? RETRY_WIDTH : PRIMARY_WIDTH;
    lv_obj_set_x(capture, can_send ? 69 : ready ? 157 : 180 - action_width / 2);
    int action_y = answering ? ANSWER_ACTION_Y : can_send ? DRAFT_CONTROL_Y : ready ? READY_Y : PRIMARY_Y;
    int action_height = can_send ? DRAFT_CONTROL_HEIGHT : 43;
    lv_obj_set_y(capture, action_y - action_height / 2);
    lv_obj_set_width(capture, action_width);
    lv_obj_set_height(capture, action_height);
    Ui_Text(&capture_label, "%s", replying ? "Стоп" : listening || status == SPEECH_STATUS_SENDING ?
        "Отмена" : ready || can_send ? "Заново" : failed ? "Повторить" : "Начать");
    Visible(replay.button, !reading && ready);
    Visible(lv_obj_get_parent(kind_label.object), !reading && can_send);
    Visible(send_button, !reading && can_send);
    if (can_send) {
        const char *kind_name = kind == SPEECH_MESSAGE_WISH ? "Пожелание" :
            kind == SPEECH_MESSAGE_MESSAGE ? "Сообщение" : "Авто";
        Ui_Text(&kind_label, "%s", kind_name);
        Ui_Text(&send_label, "%s", ready ? "Отправить" : "Повторить");
    }
    Ui_TransportUpdate(&replay, playing ? TRANSPORT_STOP : TRANSPORT_PLAY);
}
