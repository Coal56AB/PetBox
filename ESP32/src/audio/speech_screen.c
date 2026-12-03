#include "speech_screen.h"

#include <string.h>
#include "ui/widgets.h"
#include "pet/face.h"

enum {
    CAPTURE_WIDTH = 124, // Ширина основной кнопки, пиксели
    CAPTURE_X = 142,     // Центр основной кнопки рядом с воспроизведением, пиксели
    ANSWER_HEIGHT = 154 // Максимальная высота карточки ответа, пиксели
};

static Label_t caption, capture_label, send_label, answer_label, kind_label;
static lv_obj_t *meter, *send_button, *icon, *answer_panel;
static unsigned reply_mouth; // Высота раскрытия рта, пиксели
static bool heart_eyes; // Ответ или выбранное сообщение помечено пожеланием
static lv_color_t face_palette[PET_COLOR_COUNT]; // Цвета по деталям лица
static uint32_t previous_palette[PET_COLOR_COUNT]; // Исходные цвета по деталям лица
static bool palette_ready; // Первый снимок палитры обработан
static void (*kind_action)(void);
static TransportButton_t replay;
static void (*capture_action)(void);
static void (*replay_action)(void);
static void (*send_action)(void);

/* Значок расположен в собственной области для локальной перерисовки. */
static void DrawSpeech(lv_event_t *event)
{
    lv_area_t box;
    lv_obj_get_coords(lv_event_get_target(event), &box);
    Face_DrawSpeech(lv_event_get_draw_ctx(event), &box, face_palette, heart_eyes, reply_mouth);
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

static void ChangeKind(lv_event_t *event)
{
    (void)event;
    if (kind_action)
        kind_action();
}

void SpeechScreen_Build(lv_obj_t *root, void (*capture_or_cancel)(void), void (*replay_or_stop)(void),
    void (*send_clip)(void), void (*change_kind)(void))
{
    capture_action = capture_or_cancel;
    replay_action = replay_or_stop;
    send_action = send_clip;
    kind_action = change_kind;
    Ui_Label(root, 40, 190, "Речь");

    icon = lv_obj_create(root);
    lv_obj_remove_style_all(icon);
    lv_obj_clear_flag(icon, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(icon, 200, 116);
    lv_obj_align(icon, LV_ALIGN_TOP_MID, 0, 61);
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
    kind_label.object = Ui_Button(root, 180, 226, 160, "Авто");
    lv_obj_t *kind_button = lv_obj_get_parent(kind_label.object);
    lv_obj_set_height(kind_button, 33);
    lv_obj_set_y(kind_button, 210);
    lv_obj_add_event_cb(kind_button, ChangeKind, LV_EVENT_CLICKED, NULL);
    SpeechScreen_Show(SPEECH_STATUS_IDLE, 0, 0, false, false, false, NULL, SPEECH_MESSAGE_AUTO,
        false, pet_default_colors);
}

void SpeechScreen_Show(SpeechStatus_t status, unsigned level, unsigned milliseconds, bool playing, bool can_send,
    bool replying, const char *answer, SpeechMessageKind_t kind, bool wish, const uint32_t palette[PET_COLOR_COUNT])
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
        if (wish)
            lv_obj_clear_flag(icon, LV_OBJ_FLAG_HIDDEN);
        else
            lv_obj_add_flag(icon, LV_OBJ_FLAG_HIDDEN);
        lv_obj_clear_flag(answer_panel, LV_OBJ_FLAG_HIDDEN);
        lv_obj_align(answer_panel, LV_ALIGN_CENTER, 0, wish ? 33 : -25);
        if (strcmp(answer_label.text, answer)) {
            Ui_Text(&answer_label, "%s", answer);
            lv_obj_update_layout(answer_panel);
            lv_obj_scroll_to_y(answer_panel, 0, LV_ANIM_OFF);
        }
        lv_obj_set_height(answer_panel, LV_MIN(wish ? 68 : ANSWER_HEIGHT, lv_obj_get_height(answer_label.object) + 24));
    }
    else {
        lv_obj_clear_flag(icon, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(answer_panel, LV_OBJ_FLAG_HIDDEN);
        Ui_Text(&answer_label, "");
    }
    if (listening)
        lv_obj_clear_flag(meter, LV_OBJ_FLAG_HIDDEN);
    else
        lv_obj_add_flag(meter, LV_OBJ_FLAG_HIDDEN);

    bool palette_changed = !palette_ready || memcmp(previous_palette, palette, sizeof(previous_palette));
    if (palette_changed) {
        memcpy(previous_palette, palette, sizeof(previous_palette));
        Face_VisibleColors(palette, face_palette);
        palette_ready = true;
    }
    unsigned mouth = (replying || playing || listening) && level > 1 ? 2 + LV_MIN(level, 40) / 4 : 0;
    if (status == SPEECH_STATUS_SENDING && !replying) {
        static const unsigned syllables[] = {0, 6, 11, 4, 0, 9, 5, 0}; // Раскрытие рта по шагам отправки, пиксели
        mouth = syllables[lv_tick_get() / 70 % (sizeof(syllables) / sizeof(*syllables))];
    }
    if (mouth != reply_mouth || wish != heart_eyes || palette_changed) {
        reply_mouth = mouth;
        heart_eyes = wish;
        lv_obj_invalidate(icon);
    }
    lv_bar_set_value(meter, listening ? (level > 100 ? 100 : level) : 0, LV_ANIM_OFF);
    unsigned index = (unsigned)status;
    const char *title = !answering && index < sizeof(labels) / sizeof(*labels) ? labels[index] : "";
    lv_obj_set_y(caption.object, can_send ? 182 : 200);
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
    lv_obj_t *kind_button = lv_obj_get_parent(kind_label.object);
    if (can_send) {
        const char *kind_name = kind == SPEECH_MESSAGE_WISH ? "Пожелание" :
            kind == SPEECH_MESSAGE_MESSAGE ? "Сообщение" : "Авто";
        Ui_Text(&kind_label, "%s  >", kind_name);
        lv_obj_clear_flag(kind_button, LV_OBJ_FLAG_HIDDEN);
        Ui_Text(&send_label, "%s", ready ? "Отправить" : "Повторить");
        lv_obj_clear_flag(send_button, LV_OBJ_FLAG_HIDDEN);
    }
    else {
        lv_obj_add_flag(kind_button, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(send_button, LV_OBJ_FLAG_HIDDEN);
    }
    Ui_TransportUpdate(&replay, playing ? TRANSPORT_STOP : TRANSPORT_PLAY);
}
