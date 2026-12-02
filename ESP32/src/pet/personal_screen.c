#include "personal_screen.h"

#include <string.h>

#include "ui/widgets.h"

enum { NOTE_WIDTH = 252, NOTE_HEIGHT = 174, NOTE_TOP = 78, NOTE_PADDING = 14, TEXT_HEIGHT = 137,
    TITLE_Y = 50, CENTER_TITLE_Y = 118, CENTER_ACTION_Y = 184, NOTE_ACTION_Y = 286 }; // Пиксели

static lv_obj_t *title;
static lv_obj_t *card;
static lv_obj_t *viewport;
static lv_obj_t *text;
static lv_obj_t *empty;
static lv_obj_t *voice;
static lv_obj_t *voice_caption;
static bool (*allowed)(void);
static void (*command)(void);

/* Экран передает владельцу аудио одно нажатие. */
static void VoiceClicked(lv_event_t *event)
{
    lv_obj_t *button = lv_event_get_current_target(event);
    if (!lv_obj_has_state(button, LV_STATE_DISABLED) && allowed())
        command();
}

/* Область текста занимает центральную часть круга и прокручивается по вертикали. */
void PersonalScreen_Build(lv_obj_t *root, bool (*input_allowed)(void), void (*play_or_stop)(void))
{
    allowed = input_allowed;
    command = play_or_stop;
    title = Ui_Label(root, TITLE_Y, 192, "Записка");
    card = lv_obj_create(root);
    lv_obj_remove_style_all(card);
    lv_obj_set_size(card, NOTE_WIDTH, NOTE_HEIGHT);
    lv_obj_align(card, LV_ALIGN_TOP_MID, 0, NOTE_TOP);
    lv_obj_set_style_bg_color(card, lv_color_hex(CARD), 0);
    lv_obj_set_style_bg_opa(card, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(card, 18, 0);
    lv_obj_clear_flag(card, LV_OBJ_FLAG_SCROLLABLE);

    // Внутренние границы сохраняют поля у текста при любой позиции прокрутки.
    viewport = lv_obj_create(card);
    lv_obj_remove_style_all(viewport);
    lv_obj_set_size(viewport, NOTE_WIDTH - NOTE_PADDING, TEXT_HEIGHT);
    lv_obj_set_pos(viewport, NOTE_PADDING, (NOTE_HEIGHT - TEXT_HEIGHT) / 2);
    lv_obj_set_style_pad_right(viewport, NOTE_PADDING, 0);
    lv_obj_set_scroll_dir(viewport, LV_DIR_VER);
    lv_obj_clear_flag(viewport, LV_OBJ_FLAG_SCROLL_CHAIN);
    lv_obj_set_scrollbar_mode(viewport, LV_SCROLLBAR_MODE_AUTO);
    lv_obj_set_style_width(viewport, 3, LV_PART_SCROLLBAR);
    lv_obj_set_style_pad_right(viewport, 6, LV_PART_SCROLLBAR);
    lv_obj_set_style_radius(viewport, 2, LV_PART_SCROLLBAR);
    lv_obj_set_style_bg_color(viewport, lv_color_hex(MINT), LV_PART_SCROLLBAR);
    lv_obj_set_style_bg_opa(viewport, LV_OPA_70, LV_PART_SCROLLBAR);

    text = lv_label_create(viewport);
    lv_obj_set_width(text, lv_pct(100));
    lv_obj_set_style_text_color(text, lv_color_hex(WHITE), 0);
    lv_obj_set_style_text_line_space(text, 3, 0);
    lv_label_set_long_mode(text, LV_LABEL_LONG_WRAP);
    lv_label_set_text_static(text, "");

    empty = Ui_Label(root, CENTER_ACTION_Y, 230, "Записки нет");
    voice_caption = Ui_Button(root, 180, NOTE_ACTION_Y, 158, "Прослушать");
    voice = lv_obj_get_parent(voice_caption);
    lv_obj_set_style_opa(voice, LV_OPA_70, LV_STATE_DISABLED);
    lv_obj_add_event_cb(voice, VoiceClicked, LV_EVENT_CLICKED, NULL);

    const PersonalScreenSnapshot_t initial = {0};
    PersonalScreen_Update(&initial);
}

/* Смена текста возвращает начало записки, остальные обновления сохраняют позицию. */
void PersonalScreen_Update(const PersonalScreenSnapshot_t *snapshot)
{
    const char *note = snapshot->text ? snapshot->text : "";
    bool has_text = *note != '\0';
    bool has_voice = snapshot->voice_available || snapshot->playing;
    if (strcmp(lv_label_get_text(text), note)) {
        lv_obj_scroll_to_y(viewport, 0, LV_ANIM_OFF);
        lv_label_set_text(text, note);
    }

    lv_obj_set_y(title, (has_text ? TITLE_Y : CENTER_TITLE_Y) - 13);
    if (has_text)
        lv_obj_clear_flag(card, LV_OBJ_FLAG_HIDDEN);
    else
        lv_obj_add_flag(card, LV_OBJ_FLAG_HIDDEN);
    if (has_text || has_voice)
        lv_obj_add_flag(empty, LV_OBJ_FLAG_HIDDEN);
    else
        lv_obj_clear_flag(empty, LV_OBJ_FLAG_HIDDEN);
    if (!has_voice) {
        lv_obj_add_flag(voice, LV_OBJ_FLAG_HIDDEN);
        return;
    }

    lv_obj_set_y(voice, (has_text ? NOTE_ACTION_Y : CENTER_ACTION_Y) - 21);
    const char *caption = snapshot->playing ? "Остановить" : "Прослушать";
    if (strcmp(lv_label_get_text(voice_caption), caption))
        lv_label_set_text_static(voice_caption, caption);
    if (snapshot->playing || snapshot->playback_allowed)
        lv_obj_clear_state(voice, LV_STATE_DISABLED);
    else
        lv_obj_add_state(voice, LV_STATE_DISABLED);
    lv_obj_clear_flag(voice, LV_OBJ_FLAG_HIDDEN);
}
