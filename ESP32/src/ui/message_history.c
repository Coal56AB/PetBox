#define _POSIX_C_SOURCE 200809L

#include "message_history.h"

#include <stdio.h>
#include <string.h>
#include <time.h>
#include "esp_heap_caps.h"
#include "miniz.h"
#include "widgets.h"
#include "media_layout.h"
#include "message_transition.h"
#include "message_waveform.h"
#include "display/emoji_font.h"
#include "message_assets.inc"
#include "message_reaction_art.inc"

enum {
    CURSOR_COUNT = 12, // Число предыдущих позиций чтения в памяти
    ROW_WIDTH = 236,   // Максимальная ширина сообщения, пиксели
    ROW_GAP = 5,      // Интервал между сообщениями, пиксели
    LIST_TOP = 88,    // Верх прокрутки, пиксели
    LIST_HEIGHT = 180, // Обычная область диалога, пиксели
    MANAGE_TOP = 64, // Верх диалога при удалении, пиксели
    MANAGE_BOTTOM = 296, // Низ диалога над кнопкой отвязки, пиксели
    STICKER_PREVIEW = 68, // Сторона стикера в переписке, пиксели
    STICKER_BYTES = 64 + STICKER_PREVIEW * STICKER_PREVIEW / 2,
    ROW_COUNT = 2 * MESSAGE_HISTORY_PAGE_COUNT // Две соседние порции под одним окном
};

typedef enum { PAGE_SAME, PAGE_OLDER, PAGE_NEWER } PageMove_t;
typedef enum { RETRY, CREATE, MANAGE, DELETE_CANCEL, DELETE_ACCEPT,
    PAIR_ACCEPT, PAIR_CANCEL, PAIR_KEEP, PAIR_REVOKE, COMPOSE_VOICE, COMPOSE_HEART,
    COMPOSE_HUG, COMPOSE_FLOWER, COMPOSE_KISS } Action_t;

typedef struct {
    lv_obj_t *item;             // Область выбора сообщения
    lv_obj_t *envelope;         // Иллюстрация реакции
    lv_obj_t *voice_control;    // Компактная кнопка голосового сообщения
    MessageWaveform_t waveform; // Шкала реальной записи
    lv_obj_t *unheard;          // Метка непрослушанного
    Label_t title, description; // Основная и вспомогательная строки
    MessageArchiveEntry_t entry; // Снимок записи до обновления страницы
    unsigned height;            // Высота сообщения с подписью, пиксели
} Row_t;

static Row_t rows[ROW_COUNT]; // Строки от новой к старой
static lv_obj_t *history_scroll; // Прокрутка страницы между заголовком и кнопками
static lv_obj_t *retry_button, *new_button, *confirmation;
static lv_obj_t *pair_accept, *pair_cancel, *pair_confirmation, *manage_button;
static lv_obj_t *compose_popup;
static lv_obj_t *reaction_page, *reaction_icon; // Просмотр выбранной реакции
static lv_obj_t *reaction_caption, *reaction_mark; // Фраза и маленький эмодзи в одной строке
static bool reaction_open; // Реакция занимает экран истории
static lv_obj_t *text_page, *text_scroll, *text_body; // Полноэкранное чтение короткого сообщения
static bool text_open; // Текст остаётся открытым при обновлении архива
#ifdef PETBOX_FACE_GIFT
static bool gift_open; // Открыто локальное письмо знакомства
static const char gift_letter[] = GIFT_GREETING "\nНадеюсь тебе\nпонравится\nподарок 😊\nЯ тебя люблю ❤️";
#endif
static char text_source[MESSAGE_TEXT_BYTES]; // Исходный UTF-8 открытого сообщения
static bool emoji_color_ready; // Последний вид эмодзи в показанной истории
static lv_img_dsc_t themed_art[3], themed_mark[3]; // Изображения в текущей палитре
static lv_img_dsc_t kiss_art; // Цветной стикер поцелуя
static lv_img_dsc_t sticker_preview[4]; // Готовые миниатюры без преобразований декодера LVGL
static uint8_t *reaction_pixels; // Общие растры трёх реакций в PSRAM
static lv_color_t reaction_background; // Цвет палитры последних растров
static bool transitioning; // Раскрытие или сворачивание сообщения
static lv_area_t detail_origin; // Координаты выбранного сообщения в диалоге
static lv_area_t element_origin; // Координаты раскрываемого элемента в сообщении
static lv_obj_t *detail_source_row, *detail_source_element; // Исходные элементы перехода
static lv_obj_t *voice_page, *voice_reply;
static MessageWaveform_t voice_waveform; // Увеличенная шкала и отметка прослушивания
static Label_t voice_title, voice_date, voice_elapsed, voice_duration, voice_error;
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
static void Description(Label_t *label, const Message_t *message, bool detail);
static void RefreshRow(Row_t *row, const MessageArchiveEntry_t *entry);
static void LayoutRows(void);
static Label_t heading;
static int history_top = LIST_TOP, history_height = LIST_HEIGHT; // Видимое окно диалога, пиксели
static uint32_t event_at; // Время показа результата по монотонным тикам LVGL
static bool event_result_visible;
static bool composing, managing;
static Label_t pair_label, empty_label;
static MessagePairState_t pair_state = -1; // Состояние до первого снимка
static bool pair_confirming;
static MessageArchiveCursor_t cursors[CURSOR_COUNT]; // Предыдущие курсоры по порядку переходов
static size_t cursor_count;           // Число сохраненных курсоров
static size_t row_count;              // Число заполненных строк
static size_t first_count;            // Число строк в первой порции окна
static bool touch_scroll;            // Прокрутка начата пальцем
static MessageArchiveCursor_t shown_before, requested_before; // Границы показанной и ожидаемой страниц
static PageMove_t pending_move;       // Направление еще не завершенного перехода
static bool older_available, active, pending, reading_error, confirming, refresh_deferred;
static bool card_checked, card_available; // Снимок проверки и доступности microSD
static int clock_offset_seconds; // Смещение времени колонки относительно UTC, секунды
static char delete_id[MESSAGE_ID_BYTES]; // ID выбранного удаления по индексу байта
static void (*new_action)(void);
static bool (*page_action)(MessageArchiveCursor_t before);
static void (*open_action)(const MessageArchiveEntry_t *);
static bool (*remove_action)(const char *id);
static bool (*consent_action)(bool);
static bool (*event_action)(MessageEvent_t);
static const lv_img_dsc_t *const reaction_icons[] = {&heart_icon, &hug_icon, &flower_icon}; // Пиктограмма по типу реакции
static const char *const reaction_phrases[] = {
    "Думаю о тебе", "Обнимаю крепко", "Это тебе", "Целую"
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

/* При правке окно занимает свободную область между заголовком и кнопкой пары. */
static void HistoryViewport(bool show_manage)
{
    int top = show_manage ? MANAGE_TOP : LIST_TOP;
    int height = show_manage ? MANAGE_BOTTOM - top : LIST_HEIGHT;
    if (history_top == top && history_height == height)
        return;
    bool latest = lv_obj_get_scroll_bottom(history_scroll) <= 0;
    int scroll = lv_obj_get_scroll_y(history_scroll);
    history_top = top;
    history_height = height;
    lv_obj_set_y(history_scroll, top);
    lv_obj_set_height(history_scroll, height);
    lv_obj_set_style_pad_right(history_scroll, show_manage ? 44 : 27, LV_PART_SCROLLBAR);
    LayoutRows();
    lv_obj_update_layout(history_scroll);
    if (latest)
        scroll = lv_obj_get_scroll_y(history_scroll) + lv_obj_get_scroll_bottom(history_scroll);
    lv_obj_scroll_to_y(history_scroll, LV_MAX(0, scroll), LV_ANIM_OFF);
}

static void Controls(void)
{
    bool modal = confirming || pair_confirming ||
        (!transitioning && (composing || voice_open || reaction_open || text_open));
    bool show_manage = managing;
    Visible(history_title, !modal && !managing);
    Visible(heading.object, !modal && managing);
    bool show_status = !managing && (pair_state != MESSAGE_PAIR_ACTIVE || event_result_visible);
    Visible(pair_label.object, !modal && show_status);
    Visible(manage_button, !modal && show_manage);
    Visible(history_menu, !modal && !managing && (CanRevoke() || CanDelete()));
    Ui_Text(&heading, "%s", managing && CanDelete() ? "Удаление" :
        managing ? "Управление" : "Сообщения");
    lv_obj_set_width(pair_label.object, 216);
    lv_obj_align(pair_label.object, LV_ALIGN_TOP_MID, 0, 62);
    HistoryViewport(show_manage);
    Visible(retry_button, card_available && reading_error && !modal);
    Visible(new_button, !modal && !managing && !reading_error && CanCompose());
    Visible(pair_accept, !modal && !managing && !reading_error && pair_state == MESSAGE_PAIR_AVAILABLE);
    Visible(pair_cancel, !modal && managing && !reading_error && CanRevoke());
    Ui_Text(&empty_label, "%s", !card_checked ? "Загрузка..." :
        !card_available ? "Вставьте карту памяти\nи перезапустите" :
        pending ? "Загрузка..." : reading_error ?
        "Не удалось загрузить\nсообщения" : "Нет сообщений");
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

static void ComposeTransitionDone(void)
{
    transitioning = false;
    Visible(compose_popup, composing);
    Controls();
    if (refresh_deferred && !pending) {
        refresh_deferred = false;
        MessageHistory_Refresh();
    }
}

static void AnimateCompose(bool visible)
{
    composing = visible;
    transitioning = true;
    Visible(compose_popup, true);
    Controls();
    if (!MessageTransition_Menu(compose_popup, visible, ComposeTransitionDone))
        ComposeTransitionDone();
}

/* Старый снимок остается доступен до принятия новой страницы. */
static MessageArchiveCursor_t EntryCursor(const MessageArchiveEntry_t *entry)
{
    return (MessageArchiveCursor_t){entry->message.created_at, entry->sequence};
}

static bool SameCursor(MessageArchiveCursor_t left, MessageArchiveCursor_t right)
{
    return left.sequence == right.sequence && left.created_at == right.created_at;
}

static void Request(MessageArchiveCursor_t before, PageMove_t move)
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
    if (older_available && row_count && lv_obj_get_scroll_y(history_scroll) <= 0)
        Request(EntryCursor(&rows[row_count - 1].entry), PAGE_OLDER);
    else if (cursor_count && lv_obj_get_scroll_bottom(history_scroll) <= 0)
        Request(cursors[cursor_count - 1], PAGE_NEWER);
}

static void Click(lv_event_t *event)
{
    if (!active || transitioning)
        return;
    Action_t action = (Action_t)(uintptr_t)lv_event_get_user_data(event);
    if (action >= COMPOSE_VOICE && action <= COMPOSE_KISS) {
        if (!composing)
            return;
        if (action == COMPOSE_VOICE && new_action) {
            new_action();
        } else if (action != COMPOSE_VOICE) {
            AnimateCompose(false);
            if (!event_action || !event_action((MessageEvent_t)(action - COMPOSE_HEART)))
                MessageHistory_EventResult(false);
        }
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

    if (confirming || pair_confirming || composing || voice_open || reaction_open || text_open)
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
        AnimateCompose(true);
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

/* Пересчитывает строку и высоту после открытия или появления цветного атласа. */
static void RenderText(int scroll)
{
    const char *source = text_source;
    int area_height = 180; // Высота области чтения, пиксели
    int spacing = 3; // Межстрочный интервал, пиксели
#ifdef PETBOX_FACE_GIFT
    // В архиве хранится короткое поздравление, полный текст письма входит в образ.
    if (gift_open) {
        source = gift_letter;
        area_height = 224;
        spacing = 2;
    }
    lv_obj_set_y(text_scroll, gift_open ? 78 : 90);
    lv_obj_set_height(text_scroll, area_height);
    lv_obj_set_style_text_line_space(text_body, spacing, 0);
#endif
    char formatted[4 * MESSAGE_TEXT_BYTES]; // UTF-8 после объединения последовательностей эмодзи
    EmojiFont_Format(source, formatted, sizeof(formatted));
    const lv_font_t *sizes[] = {EmojiFont_LargeFont(), EmojiFont_TitleFont(), EmojiFont_ReadFont(), EmojiFont_Font()};
    lv_point_t bounds;
    unsigned index = 0;
    int width = 252;
    do {
        lv_txt_get_size(&bounds, formatted, sizes[index], 0, spacing, width, LV_TEXT_FLAG_NONE);
        if (bounds.y <= area_height || index == 3)
            break;
        ++index;
    } while (true);
    if (bounds.y <= sizes[index]->line_height)
        width = LV_MIN(252, bounds.x + 2);
    lv_obj_set_style_text_font(text_body, sizes[index], 0);
    lv_obj_set_width(text_body, width);
    lv_obj_set_x(text_body, (260 - width) / 2);
    lv_label_set_text(text_body, formatted);
    lv_obj_update_layout(text_body);
    int height = lv_obj_get_height(text_body);
    lv_obj_set_style_text_align(text_body, index < 2 || bounds.y <= sizes[index]->line_height ? LV_TEXT_ALIGN_CENTER : LV_TEXT_ALIGN_LEFT, 0);
    lv_obj_set_y(text_body, LV_MAX(0, (area_height - height) / 2));
    lv_obj_scroll_to_y(text_scroll, LV_MIN(scroll, LV_MAX(0, height - area_height)), LV_ANIM_OFF);
}

/* Текст занимает центральную читаемую область круга без лица питомца. */
static void OpenText(const MessageArchiveEntry_t *entry)
{
#ifdef PETBOX_FACE_GIFT
    gift_open = !strcmp(entry->message.sender_id, "petbox") && !strcmp(entry->message.text, GIFT_GREETING) &&
        !strncmp(entry->message.id, "petbox-welcome-", sizeof("petbox-welcome-") - 1);
#endif
    strlcpy(text_source, entry->message.text, sizeof(text_source));
    text_open = true;
    Visible(text_page, true);
    RenderText(0);
    Controls();
}

static void CloseText(void)
{
    text_open = false;
    Visible(text_page, false);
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
    Ui_Text(&voice_title, "%s", entry->message.text);
    Visible(voice_title.object, entry->message.text[0] != '\0');
    lv_obj_set_y(voice_date.object, entry->message.text[0] ? 132 : 111);
    Message_t date = entry->message;
    date.duration_ms = 0;
    Description(&voice_date, &date, true);
    unsigned total_seconds = (entry->message.duration_ms + 999u) / 1000u;
    Ui_Text(&voice_duration, "%u:%02u", total_seconds / 60u, total_seconds % 60u);
    MessageWaveform_Set(&voice_waveform, entry->waveform, entry->waveform_ready, 0);
    MessageHistory_Playback(false, 0, false, NULL);
    Visible(voice_page, true);
    Controls();
}

/* Индексы и прозрачность сохраняются, яркость палитры задает светотень. */
static void SetReactionImage(lv_img_dsc_t *image, unsigned size, uint8_t *pixels, bool themed)
{
    lv_img_cache_invalidate_src(image);
    *image = (lv_img_dsc_t){ .header = {.cf = LV_IMG_CF_INDEXED_4BIT, .w = size, .h = size},
        .data_size = 64 + size * size / 2, .data = pixels };
    if (!themed)
        return;
    lv_color_t accent = MediaTone(MEDIA_ACCENT);
    lv_color_t low = lv_color_mix(accent, MediaTone(MEDIA_BACKGROUND), 102);
    lv_color_t high = lv_color_mix(MediaTone(MEDIA_TEXT), accent, 140);
    lv_color32_t *palette = (lv_color32_t *)pixels;
    for (unsigned index = 0; index < 16; ++index) {
        unsigned brightness = (77u * palette[index].ch.red + 150u * palette[index].ch.green + 29u * palette[index].ch.blue) / 256u;
        lv_color_t tone = lv_color_mix(high, low, brightness);
        lv_color32_t rgb = { .full = lv_color_to32(tone) };
        rgb.ch.alpha = palette[index].ch.alpha;
        palette[index] = rgb;
    }
}

/* Индексированные изображения LVGL читает построчно, поэтому миниатюры имеют готовый размер. */
static void MakeStickerPreview(unsigned index, const lv_img_dsc_t *source)
{
    uint8_t *pixels = reaction_pixels + REACTION_BYTES + index * STICKER_BYTES;
    memcpy(pixels, source->data, 64);
    const uint8_t *bitmap = source->data + 64;
    for (unsigned y = 0; y < STICKER_PREVIEW; ++y) {
        for (unsigned x = 0; x < STICKER_PREVIEW; x += 2) {
            unsigned from = y * 2 * STICKER_PREVIEW + x;
            pixels[64 + y * STICKER_PREVIEW / 2 + x / 2] = (bitmap[from] & 0xf0) | (bitmap[from + 1] >> 4);
        }
    }
    SetReactionImage(&sticker_preview[index], STICKER_PREVIEW, pixels, false);
}

/* Одна палитра и один набор растров обслуживают стикеры диалога и детали. */
static bool ReactionImages(void)
{
    lv_color_t background = MediaTone(MEDIA_BACKGROUND);
    if (reaction_pixels && reaction_background.full == background.full)
        return true;
    tinfl_decompressor *decoder = heap_caps_malloc(sizeof(*decoder), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!decoder)
        return reaction_pixels != NULL;
    if (!reaction_pixels)
        reaction_pixels = heap_caps_malloc(REACTION_BYTES + 4 * STICKER_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    size_t input = sizeof(reaction_compressed), output = REACTION_BYTES;
    tinfl_init(decoder);
    tinfl_status status = reaction_pixels ? tinfl_decompress(decoder, reaction_compressed, &input,
        reaction_pixels, reaction_pixels, &output, TINFL_FLAG_PARSE_ZLIB_HEADER | TINFL_FLAG_USING_NON_WRAPPING_OUTPUT_BUF) : TINFL_STATUS_FAILED;
    heap_caps_free(decoder);
    if (status != TINFL_STATUS_DONE || output != REACTION_BYTES || input != sizeof(reaction_compressed)) {
        heap_caps_free(reaction_pixels);
        reaction_pixels = NULL;
        return false;
    }
    reaction_background = background;
    for (unsigned index = 0; index < 3; ++index) {
        uint8_t *pixels = reaction_pixels + index * (REACTION_ART_BYTES + REACTION_MARK_BYTES);
        SetReactionImage(&themed_art[index], 136, pixels, true);
        SetReactionImage(&themed_mark[index], 20, pixels + REACTION_ART_BYTES, true);
        MakeStickerPreview(index, &themed_art[index]);
    }
    SetReactionImage(&kiss_art, 136, reaction_pixels + 3 * (REACTION_ART_BYTES + REACTION_MARK_BYTES), true);
    MakeStickerPreview(MESSAGE_EVENT_KISS, &kiss_art);
    return true;
}

static void SetSticker(lv_obj_t *image, int reaction, unsigned pixels)
{
    bool ready = ReactionImages();
    const lv_img_dsc_t *art = ready ? (pixels == STICKER_PREVIEW ? &sticker_preview[reaction] :
        reaction == MESSAGE_EVENT_KISS ? &kiss_art : &themed_art[reaction]) :
        reaction_icons[reaction == MESSAGE_EVENT_KISS ? MESSAGE_EVENT_HEART : reaction];
    lv_img_set_src(image, art);
    lv_obj_set_style_img_recolor_opa(image, ready ? LV_OPA_TRANSP : LV_OPA_COVER, 0);
    lv_img_set_zoom(image, LV_IMG_ZOOM_NONE);
}

/* Выбранная реакция увеличивается из стикера в диалоге. */
static void OpenReaction(int reaction)
{
    SetSticker(reaction_icon, reaction, 136);
    lv_obj_align(reaction_icon, LV_ALIGN_CENTER, 0, -30);
    lv_label_set_text_static(reaction_caption, reaction_phrases[reaction]);
    bool mark = ReactionImages();
    if (mark)
        lv_img_set_src(reaction_mark, &themed_mark[reaction == MESSAGE_EVENT_KISS ? MESSAGE_EVENT_HEART : reaction]);
    Visible(reaction_mark, mark);
    reaction_open = true;
    Visible(reaction_page, true);
    Controls();
}

static void DetailOpened(void)
{
    transitioning = false;
    Controls();
}

static void DetailClosed(void)
{
    CloseVoice();
    CloseText();
    reaction_open = false;
    Visible(reaction_page, false);
    transitioning = false;
    Controls();
    if (refresh_deferred) {
        refresh_deferred = false;
        MessageHistory_Refresh();
    }
}

/* Одна строка раскрывается как текст, длинный прокручиваемый текст как область чтения. */
static lv_obj_t *TextElement(void)
{
    return lv_obj_get_height(text_body) <= lv_obj_get_height(text_scroll) ? text_body : text_scroll;
}

/* Геометрия сообщения остаётся опорой обратного перехода. */
static void ExpandDetail(lv_obj_t *detail_page, lv_obj_t *detail_element)
{
    if (!MessageTransition_Start(&detail_origin, &element_origin, detail_source_element,
            detail_page, detail_element, voice_open ? &voice_waveform : NULL,
            text_open ? text_body : NULL, true, DetailOpened) &&
        !MessageTransition_Menu(detail_page, true, DetailOpened))
        DetailOpened();
}

/* В режиме правки первое касание сохраняет ID записи для подтверждения. */
static void SelectRow(lv_event_t *event)
{
    size_t index = (size_t)(uintptr_t)lv_event_get_user_data(event);
    if (!active || pending || confirming || pair_confirming || composing || voice_open || reaction_open || text_open || transitioning || index >= row_count)
        return;
    if (managing && CanDelete()) {
        strcpy(delete_id, rows[index].entry.message.id);
        confirming = true;
        Visible(confirmation, true);
        Controls();
        return;
    }
    lv_area_t viewport, bounds;
    lv_obj_get_coords(history_scroll, &viewport);
    lv_obj_get_coords(rows[index].item, &bounds);
    if (!_lv_area_intersect(&detail_origin, &viewport, &bounds))
        return;
    Row_t *row = &rows[index];
    bool voice = row->entry.message.audio_id[0] != '\0';
    int reaction = Messages_Event(&row->entry.message);
    detail_source_row = row->item;
    detail_source_element = voice ? row->waveform.object : reaction != MESSAGE_EVENT_NONE ? row->envelope : row->title.object;
    lv_obj_get_coords(detail_source_element, &element_origin);
    transitioning = true;
    if (voice) {
        OpenVoice(&row->entry);
        ExpandDetail(voice_page, voice_waveform.object);
    } else if (open_action) {
        const MessageArchiveEntry_t *entry = &row->entry;
        open_action(entry);
        if (reaction != MESSAGE_EVENT_NONE) {
            OpenReaction(reaction);
            ExpandDetail(reaction_page, reaction_icon);
        } else {
            OpenText(entry);
            ExpandDetail(text_page, TextElement());
        }
    } else {
        transitioning = false;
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

static void BuildComposeChoice(lv_obj_t *root, int x, int y, const char *caption, Action_t action)
{
    unsigned index = action - COMPOSE_HEART;
    lv_obj_t *target = MediaShape(root, x - 57, y, 114, 88, 0, MEDIA_BACKGROUND);
    lv_obj_set_style_bg_opa(target, LV_OPA_TRANSP, 0);
    lv_obj_add_flag(target, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(target, Click, LV_EVENT_CLICKED, (void *)(uintptr_t)action);
    lv_obj_t *image = lv_img_create(target);
    MediaStyle(image, MEDIA_ACCENT, LV_STYLE_IMG_RECOLOR, 0);
    SetSticker(image, index, STICKER_PREVIEW);
    lv_obj_align(image, LV_ALIGN_TOP_MID, 0, 0);
    lv_obj_t *label = Ui_Label(target, 68, 114, caption);
    MediaLabel(label, &petbox_ui_caption_font, MEDIA_TEXT);
    lv_obj_align(label, LV_ALIGN_TOP_MID, 0, 68);
}

static void BuildRow(lv_obj_t *root, unsigned index)
{
    Row_t *row = &rows[index];
    *row = (Row_t){0};
    row->item = MediaShape(root, 48, 0, ROW_WIDTH, 54, 17, MEDIA_SURFACE);
    lv_obj_add_flag(row->item, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(row->item, SelectRow, LV_EVENT_CLICKED, (void *)(uintptr_t)index);
    row->envelope = MediaMask(row->item, 23, 20, &play_icon, MEDIA_ACCENT);
    row->voice_control = MediaShape(row->item, 7, 5, 32, 32, 16, MEDIA_ACCENT);
    MediaMask(row->voice_control, 16, 16, &play_small_icon, MEDIA_ON_ACCENT);
    MessageWaveform_Build(&row->waveform, row->item, 43, 4, ROW_WIDTH - 55, 17);
    MediaStyle(row->item, MEDIA_SELECTED, LV_STYLE_BG_COLOR, LV_STATE_CHECKED);
    MediaStyle(row->item, MEDIA_SELECTED, LV_STYLE_BG_COLOR, LV_STATE_USER_1);
    lv_obj_set_style_bg_opa(row->item, LV_OPA_TRANSP, LV_STATE_USER_2);
    MediaStyle(row->envelope, MEDIA_TEXT, LV_STYLE_IMG_RECOLOR, LV_STATE_CHECKED);
    row->unheard = MediaShape(row->item, ROW_WIDTH - 18, 14, 8, 8, 4, MEDIA_ACCENT);

    row->title.object = lv_label_create(row->item);
    lv_obj_set_width(row->title.object, ROW_WIDTH - 30);
    lv_obj_set_height(row->title.object, 25);
    lv_obj_set_pos(row->title.object, 14, 6);
    MediaLabel(row->title.object, EmojiFont_Font(), MEDIA_TEXT);
    lv_label_set_long_mode(row->title.object, LV_LABEL_LONG_DOT);
    lv_obj_set_style_text_line_space(row->title.object, 2, 0);

    row->description.object = lv_label_create(row->item);
    lv_obj_set_width(row->description.object, ROW_WIDTH - 28);
    lv_label_set_long_mode(row->description.object, LV_LABEL_LONG_CLIP);
    lv_obj_set_pos(row->description.object, 14, 31);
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

    MessageWaveform_Build(&voice_waveform, voice_page, 66, 153, 228, 44);
    voice_elapsed.object = Ui_Label(voice_page, 207, 70, "");
    lv_obj_set_x(voice_elapsed.object, -88);
    MediaLabel(voice_elapsed.object, &petbox_ui_font, MEDIA_MUTED);
    voice_duration.object = Ui_Label(voice_page, 207, 70, "");
    lv_obj_set_x(voice_duration.object, 88);
    MediaLabel(voice_duration.object, &petbox_ui_font, MEDIA_MUTED);
    voice_error.object = Ui_Label(voice_page, 102, 248, "");
    MediaLabel(voice_error.object, &petbox_ui_font, MEDIA_RECORDING);
    lv_label_set_long_mode(voice_error.object, LV_LABEL_LONG_WRAP);
    Visible(voice_error.object, false);

    MediaControl(voice_page, 180, 253, 60, &play_icon, true, &voice_play_icon, PlayVoice);
    voice_reply = MediaShape(voice_page, 118, 294, 124, 36, 18, MEDIA_SELECTED);
    lv_obj_add_flag(voice_reply, LV_OBJ_FLAG_CLICKABLE);
    MediaMask(voice_reply, 62, 18, &reply_text, MEDIA_TEXT);
    lv_obj_add_event_cb(voice_reply, ReplyVoice, LV_EVENT_CLICKED, NULL);
    Visible(voice_page, false);
}

static void BuildTextPage(lv_obj_t *root)
{
    text_page = MediaShape(root, 0, 0, 360, 360, 0, MEDIA_BACKGROUND);
    lv_obj_t *title = Ui_Label(text_page, 53, 242, "Сообщение");
    MediaLabel(title, &petbox_ui_title_font, MEDIA_TEXT);
    lv_obj_set_y(title, 36);
    text_scroll = MediaShape(text_page, 50, 90, 260, 180, 0, MEDIA_BACKGROUND);
    lv_obj_add_flag(text_scroll, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(text_scroll, LV_OBJ_FLAG_SCROLL_ELASTIC | LV_OBJ_FLAG_SCROLL_CHAIN_VER);
    lv_obj_set_scroll_dir(text_scroll, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(text_scroll, LV_SCROLLBAR_MODE_AUTO);
    lv_obj_set_style_width(text_scroll, 3, LV_PART_SCROLLBAR);
    MediaStyle(text_scroll, MEDIA_TRACK, LV_STYLE_BG_COLOR, LV_PART_SCROLLBAR);
    lv_obj_set_style_bg_opa(text_scroll, LV_OPA_COVER, LV_PART_SCROLLBAR);
    text_body = lv_label_create(text_scroll);
    lv_obj_set_width(text_body, 252);
    lv_obj_set_x(text_body, 4);
    lv_obj_set_style_text_line_space(text_body, 3, 0);
    lv_label_set_long_mode(text_body, LV_LABEL_LONG_WRAP);
    MediaLabel(text_body, EmojiFont_ReadFont(), MEDIA_TEXT);
    CloseText();
}

void MessageHistory_Build(lv_obj_t *root, void (*new_message)(void),
    bool (*request_page)(MessageArchiveCursor_t before), void (*open)(const MessageArchiveEntry_t *),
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
    heading.object = Ui_Label(root, 43, 156, "");
    lv_obj_align(heading.object, LV_ALIGN_TOP_MID, -35, 30);
    MediaLabel(heading.object, &petbox_ui_title_font, MEDIA_TEXT);
    pair_label.object = Ui_Label(root, 65, 216, "");
    MediaStyle(pair_label.object, MEDIA_MUTED, LV_STYLE_TEXT_COLOR, LV_PART_MAIN);
    empty_label.object = Ui_Label(root, 170, 240, "");
    lv_label_set_long_mode(empty_label.object, LV_LABEL_LONG_WRAP);

    history_top = LIST_TOP;
    history_height = LIST_HEIGHT;
    history_scroll = MediaShape(root, 0, LIST_TOP, 360, LIST_HEIGHT, 0, MEDIA_BACKGROUND);
    /* Прозрачная область прокрутки сохраняет подсветку края за карточками. */
    lv_obj_set_style_bg_opa(history_scroll, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_add_flag(history_scroll, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(history_scroll, LV_OBJ_FLAG_SCROLL_ELASTIC | LV_OBJ_FLAG_SCROLL_CHAIN_VER);
    lv_obj_set_scroll_dir(history_scroll, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(history_scroll, LV_SCROLLBAR_MODE_AUTO);
    lv_obj_set_style_pad_bottom(history_scroll, 2, LV_PART_MAIN);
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
    pair_cancel = Button(root, 180, 316, 118, "Отвязать", PAIR_CANCEL);
    lv_obj_set_height(pair_cancel, 36);
    lv_obj_set_y(pair_cancel, 298);
    history_menu = MediaShape(root, 58, 46, 236, 28, 0, MEDIA_BACKGROUND);
    lv_obj_set_style_bg_opa(history_menu, LV_OPA_TRANSP, 0);
    lv_obj_add_flag(history_menu, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(history_menu, Click, LV_EVENT_LONG_PRESSED, (void *)(uintptr_t)MANAGE);
    manage_button = Button(root, 250, 43, 42, LV_SYMBOL_OK, MANAGE);
    lv_obj_set_style_radius(manage_button, 21, LV_PART_MAIN);
    lv_obj_set_style_text_font(lv_obj_get_child(manage_button, 0), LV_FONT_DEFAULT, LV_PART_MAIN);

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
    BuildComposeChoice(compose_popup, 111, 80, "Сердечко", COMPOSE_HEART);
    BuildComposeChoice(compose_popup, 249, 80, "Объятие", COMPOSE_HUG);
    BuildComposeChoice(compose_popup, 111, 173, "Цветочек", COMPOSE_FLOWER);
    BuildComposeChoice(compose_popup, 249, 173, "Поцелуй", COMPOSE_KISS);
    lv_obj_t *record = MediaShape(compose_popup, 86, 280, 188, 46, 23, MEDIA_ACCENT);
    lv_obj_add_flag(record, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(record, Click, LV_EVENT_CLICKED, (void *)(uintptr_t)COMPOSE_VOICE);
    MediaMask(record, 27, 23, &mic_icon, MEDIA_ON_ACCENT);
    lv_obj_t *record_label = lv_label_create(record);
    MediaLabel(record_label, &petbox_ui_font, MEDIA_ON_ACCENT);
    lv_label_set_text_static(record_label, "Голосовое");
    lv_obj_align(record_label, LV_ALIGN_CENTER, 16, 0);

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
    BuildTextPage(root);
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
    MessageTransition_Build(root);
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
    shown_before = (MessageArchiveCursor_t){0};
    older_available = pending = reading_error = refresh_deferred = false;
    emoji_color_ready = EmojiFont_ColorReady();
    managing = false;
    CancelDelete();
    Controls();
}

void MessageHistory_ReturnToCompose(void)
{
    if (active && CanCompose())
        SetComposePopup(true);
}

void MessageHistory_Storage(bool checked, bool available)
{
    if (!active || (card_checked == checked && card_available == available))
        return;
    card_checked = checked;
    card_available = available;
    if (!card_available) {
        MessageTransition_Cancel();
        transitioning = false;
        CloseVoice();
        CloseText();
        reaction_open = false;
        Visible(reaction_page, false);
    }
    if (card_available)
        Request((MessageArchiveCursor_t){0}, PAGE_SAME);
    else
        Controls();
}

void MessageHistory_Leave(void)
{
    MessageTransition_Cancel();
    transitioning = false;
    CloseVoice();
    CloseText();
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
    if (transitioning)
        return true;
    if (text_open || reaction_open || voice_open) {
        lv_obj_t *detail_page = text_open ? text_page : reaction_open ? reaction_page : voice_page;
        if (voice_open && voice_playing && stop_voice_action) {
            stop_voice_action();
            voice_playing = false;
        }
        transitioning = true;
        Controls();
        lv_obj_update_layout(history_scroll);
        lv_area_t viewport, bounds;
        lv_obj_get_coords(history_scroll, &viewport);
        lv_obj_get_coords(detail_source_row, &bounds);
        if (_lv_area_intersect(&bounds, &viewport, &bounds)) {
            detail_origin = bounds;
            lv_obj_get_coords(detail_source_element, &element_origin);
        }
        lv_obj_t *detail_element = text_open ? TextElement() : reaction_open ? reaction_icon : voice_waveform.object;
        if (!MessageTransition_Start(&detail_origin, &element_origin, detail_source_element,
                detail_page, detail_element, voice_open ? &voice_waveform : NULL,
                text_open ? text_body : NULL, false, DetailClosed) &&
            !MessageTransition_Menu(detail_page, false, DetailClosed))
            DetailClosed();
        return true;
    }
    if (composing) {
        AnimateCompose(false);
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

MessageHistoryView_t MessageHistory_View(void)
{
    if (transitioning)
        return MESSAGE_HISTORY_TRANSITION;
    return text_open || reaction_open || voice_open ? MESSAGE_HISTORY_DETAIL : MESSAGE_HISTORY_LIST;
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

void MessageHistory_Playback(bool playing, unsigned elapsed_ms, bool reply_available, const char *error)
{
    if (!voice_open)
        return;
    voice_playing = playing;
    lv_img_set_src(voice_play_icon, playing ? &pause_icon : &play_icon);
    Visible(voice_reply, !voice_entry.message.outgoing && !error && !playing && reply_available && reply_voice_action);
    // Предупреждение занимает место подписи, звуковая волна остаётся на экране.
    Visible(voice_title.object, !error && voice_entry.message.text[0] != '\0');
    Visible(voice_date.object, !error);
    Visible(voice_error.object, error != NULL);
    Ui_Text(&voice_error, "%s", error ? error : "");
    uint32_t length = voice_entry.message.duration_ms;
    unsigned elapsed = LV_MIN(elapsed_ms, length);
    MessageWaveform_Set(&voice_waveform, voice_entry.waveform, voice_entry.waveform_ready,
        length ? (uint64_t)elapsed * 100u / length : 0);
    unsigned seconds = elapsed / 1000u;
    Ui_Text(&voice_elapsed, "%u:%02u", seconds / 60u, seconds % 60u);
}

void MessageHistory_Refresh(void)
{
    if (!active)
        return;
    if (pending || transitioning || text_open || reaction_open || voice_open)
        refresh_deferred = true;
    else
        Request(shown_before, PAGE_SAME);
}

bool MessageHistory_WelcomeTarget(const char *id, lv_point_t *center)
{
    if (!active || pending || transitioning || text_open || voice_open || reaction_open)
        return false;
    lv_area_t viewport; // Видимое окно истории, пиксели
    lv_obj_get_coords(history_scroll, &viewport);
    for (unsigned index = 0; index < row_count; ++index) {
        if (strcmp(rows[index].entry.message.id, id))
            continue;
        lv_area_t bounds, visible; // Границы записи и видимая часть, пиксели
        lv_obj_get_coords(rows[index].item, &bounds);
        if (!_lv_area_intersect(&visible, &viewport, &bounds))
            return false;
        center->x = (visible.x1 + visible.x2) / 2;
        center->y = (visible.y1 + visible.y2) / 2;
        return true;
    }
    return false;
}

bool MessageHistory_DragAt(int x, int y)
{
    if (transitioning)
        return true;
    if (text_open) {
        lv_point_t point = { .x = x, .y = y };
        return lv_obj_hit_test(text_scroll, &point);
    }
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
static void Description(Label_t *label, const Message_t *message, bool detail)
{
    bool dated = message->created_at > 0 && message->created_at <= INT64_C(253402300799);
    int64_t local = dated ? message->created_at + clock_offset_seconds : 0;
    time_t stamp = (time_t)local;
    struct tm date;
    bool valid = dated && (int64_t)stamp == local && gmtime_r(&stamp, &date);
    unsigned seconds = (unsigned)(((uint64_t)message->duration_ms + 999) / 1000);
    const char *sender = detail ? (message->outgoing ? "Вы  " : "Партнёр  ") : "";
    if (valid)
        Ui_Text(label, "%s%02d.%02d %02d:%02d", sender, date.tm_mday, date.tm_mon + 1, date.tm_hour, date.tm_min);
    else if (seconds)
        Ui_Text(label, "%s%u:%02u", sender, seconds / 60, seconds % 60);
    else
        Ui_Text(label, "%s", sender);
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
    bool voice = message->audio_id[0] != '\0';
    int reaction = Messages_Event(message);
    bool sticker = reaction != MESSAGE_EVENT_NONE;
    if (message->outgoing)
        lv_obj_add_state(row->item, LV_STATE_USER_1);
    else
        lv_obj_clear_state(row->item, LV_STATE_USER_1);
    if (sticker)
        lv_obj_add_state(row->item, LV_STATE_USER_2);
    else
        lv_obj_clear_state(row->item, LV_STATE_USER_2);
    char preview[sizeof(row->title.text)]; // Строка LVGL в байтах UTF-8
    if (voice) {
        unsigned seconds = (message->duration_ms + 999u) / 1000u;
        snprintf(preview, sizeof(preview), "%u:%02u", seconds / 60u, seconds % 60u);
    } else if (message->text[0])
        EmojiFont_Format(message->text, preview, sizeof(preview));
    else
        snprintf(preview, sizeof(preview), "%s", wish ? "Пожелание" : "Сообщение");
    if (strcmp(preview, row->title.text)) {
        strcpy(row->title.text, preview);
        lv_label_set_text(row->title.object, preview);
    }
    Description(&row->description, message, false);
    lv_point_t body, caption;
    lv_txt_get_size(&body, preview, EmojiFont_Font(), 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
    lv_txt_get_size(&caption, row->description.text, &petbox_ui_caption_font, 0, 0, ROW_WIDTH - 24, LV_TEXT_FLAG_NONE);
    int width = LV_CLAMP(94, LV_MAX(body.x + (voice ? 52 : 26), caption.x + 24), ROW_WIDTH);
    if (sticker)
        width = LV_MAX(118, caption.x + 16);
    else if (voice)
        width = ROW_WIDTH;
    row->height = sticker ? 85 : 43;
    lv_obj_set_size(row->item, width, row->height);
    lv_obj_set_x(row->item, message->outgoing ? 312 - width : 48);
    lv_obj_set_x(row->unheard, width - 15);
    lv_obj_set_style_text_font(row->title.object, voice ? &petbox_ui_caption_font : EmojiFont_Font(), 0);
    lv_obj_set_pos(row->title.object, voice ? 43 : 12, voice ? 23 : 3);
    lv_obj_set_size(row->title.object, voice ? 64 : width - 24, voice ? 18 : 24);
    lv_obj_set_pos(row->description.object, 12, row->height - 20);
    lv_obj_set_size(row->description.object, width - 24, 18);
    lv_obj_set_style_text_align(row->description.object, sticker ? LV_TEXT_ALIGN_CENTER : LV_TEXT_ALIGN_RIGHT, 0);
    Visible(row->title.object, !sticker);
    Visible(row->envelope, sticker);
    Visible(row->voice_control, voice);
    Visible(row->waveform.object, voice);
    if (voice) {
        lv_obj_set_width(row->waveform.object, width - 55);
        MessageWaveform_Set(&row->waveform, entry->waveform, entry->waveform_ready, 0);
    }
    if (sticker) {
        SetSticker(row->envelope, reaction, STICKER_PREVIEW);
        const lv_img_dsc_t *art = lv_img_get_src(row->envelope);
        lv_obj_set_pos(row->envelope, (width - art->header.w) / 2, (68 - art->header.h) / 2);
    }
    SetHeard(row, message->heard || message->outgoing);
}

/* Порядок хранения от новых к старым, порядок диалога обратный. */
static void LayoutRows(void)
{
    int height = 0;
    for (size_t index = 0; index < row_count; ++index)
        height += rows[index].height + ROW_GAP;
    int y = LV_MAX(0, history_height - height);
    for (size_t index = row_count; index; --index) {
        lv_obj_set_y(rows[index - 1].item, y);
        y += rows[index - 1].height + ROW_GAP;
    }
}

/* Новый атлас меняет только представление уже открытых строк. */
void MessageHistory_UpdateEmoji(void)
{
    if (transitioning)
        return;
    if (reaction_pixels && reaction_background.full != MediaTone(MEDIA_BACKGROUND).full)
        ReactionImages();
    bool ready = EmojiFont_ColorReady();
    if (emoji_color_ready == ready)
        return;
    emoji_color_ready = ready;
    for (unsigned index = 0; index < row_count; ++index) {
        MediaLabel(rows[index].title.object, EmojiFont_Font(), MEDIA_TEXT);
        RefreshRow(&rows[index], &rows[index].entry);
    }
    LayoutRows();
    if (text_open)
        RenderText(lv_obj_get_scroll_y(text_scroll));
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

void MessageHistory_Show(MessageArchiveCursor_t before, const MessageArchiveEntry_t *entries, size_t count,
    bool has_older)
{
    if (!active)
        return;
    if (!SameCursor(before, pending ? requested_before : shown_before))
        return;
    count = entries ? LV_MIN(count, MESSAGE_HISTORY_PAGE_COUNT) : 0;
    PageMove_t move = pending ? pending_move : PAGE_SAME;
    pending = false;
    reading_error = false;
    bool at_latest = move == PAGE_SAME && !before.sequence && (!row_count || lv_obj_get_scroll_bottom(history_scroll) <= 0);
    char anchor[MESSAGE_ID_BYTES] = ""; // Видимое сообщение, положение которого сохраняется при подгрузке
    lv_area_t viewport, bounds;
    lv_obj_get_coords(history_scroll, &viewport);
    int anchor_top = 0;
    for (size_t index = row_count; index; --index) {
        lv_obj_get_coords(rows[index - 1].item, &bounds);
        if (bounds.y2 >= viewport.y1 && bounds.y1 <= viewport.y2) {
            strlcpy(anchor, rows[index - 1].entry.message.id, sizeof(anchor));
            anchor_top = bounds.y1;
            break;
        }
    }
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
            shown_before = EntryCursor(&rows[first_count - 1].entry);
            for (size_t index = first_count; index < row_count; ++index)
                RefreshRow(&rows[index - first_count], &rows[index].entry);
            row_count -= first_count;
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
    LayoutRows();
    FinishRefresh();
    lv_obj_update_layout(history_scroll);
    int scroll = lv_obj_get_scroll_y(history_scroll);
    if (at_latest)
        scroll += lv_obj_get_scroll_bottom(history_scroll);
    else if (anchor[0]) {
        for (size_t index = 0; index < row_count; ++index) {
            if (strcmp(rows[index].entry.message.id, anchor))
                continue;
            lv_obj_get_coords(rows[index].item, &bounds);
            scroll += bounds.y1 - anchor_top;
            break;
        }
    }
    lv_obj_scroll_to_y(history_scroll, LV_MAX(0, scroll), LV_ANIM_OFF);
}

void MessageHistory_Error(MessageArchiveCursor_t before)
{
    if (!active || !SameCursor(before, pending ? requested_before : shown_before))
        return;
    if (!pending) {
        requested_before = shown_before;
        pending_move = PAGE_SAME;
    }
    pending = false;
    reading_error = true;
    FinishRefresh();
}
