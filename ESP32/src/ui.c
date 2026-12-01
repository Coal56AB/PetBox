#include "ui.h"
#include "gesture.h"
#include "games.h"

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "esp_app_desc.h"
#include "esp_heap_caps.h"
#include "lvgl.h"
#include "performance.h"

LV_FONT_DECLARE(petbox_font);
typedef enum { FACE, MENU, CLOCK, TIMER, RECORDER, PLAYER, SETTINGS, EDITOR, DIAGNOSTICS, PALETTE, SOUND_LOCATOR, PACE_METER, GAME_LIST, GAME_PLAY, PAGE_COUNT } Page_t;
typedef enum { GO_MENU, GO_FACE, GO_CLOCK, GO_TIMER, GO_REC, GO_PLAYER, GO_SETTINGS, GO_EDIT, GO_DIAG, GO_PALETTE, GO_LOCATOR, GO_MEASURE, GO_GAMES,
    LESS, MORE, ACTION, SECONDARY, NEXT, PREVIOUS, PERF, PICK_EYES, PICK_EXPRESSION, PICK_CHEEKS, PALETTE_RESET } Action_t;
typedef enum { DATE_YEAR, DATE_MONTH, DATE_DAY, DATE_HOUR, DATE_MINUTE, DATE_FIELDS } DateField_t;
typedef struct {
    lv_obj_t *object;       // Объект строки
    char text[144];         // Байты текста UTF-8 по позиции
} Label_t;
typedef struct {
    lv_obj_t *root;         // Постоянный экран
    Label_t value, detail;  // Значение и пояснение
    Label_t action;         // Изменяемая подпись главной кнопки
} View_t;
typedef struct {
    lv_obj_t *object;       // Элемент лица
    int x, y, w, h;         // Последняя геометрия, пиксели
} Shape_t;
enum { BACKGROUND = 0x142932, CARD = 0x254652, MINT = 0x9fe5cd, INK = 0x142d35,
    WHITE = 0xf3f2db };
static View_t pages[PAGE_COUNT];
static Shape_t tongue;
static Shape_t eyes[2], pupils[2], glints[2], cheeks[2], brows[2], mouth, mouth_cover;
static App_t *app;
static Face_t pose;
static TouchGesture_t touch;
static bool screen_loading;
static unsigned wink_side;
static Label_t face_charge;
static PetColor_t color_role;
static uint32_t draft_colors[PET_COLOR_COUNT];   // RGB888 по детали лица
static lv_obj_t *role_buttons[PET_COLOR_COUNT];  // Кнопка выбора детали по PetColor_t
static lv_obj_t *channels[3];                    // Ползунки красного, зеленого и синего каналов
static lv_obj_t *palette_preview;
static lv_obj_t *sound_ring;
typedef enum { RING_EMPTY, RING_LEFT, RING_RIGHT, RING_BOTH } RingSector_t;
static RingSector_t ring_sector;

static lv_obj_t *menu_hint;
static int64_t hint_until_ms, startup_profile_until_ms;
enum { CHARGE_TOP_PX = 10 };
static lv_obj_t *charge_icon, *charge_fill;
static int visible_charge = -1;
static Page_t page, target;
static bool profile, setting_clock;
/* Скрытые замеры остаются совместимыми с сохраненными данными версии 5 */
enum { SETTINGS_PAGES = SET_COUNT };
static unsigned setting_field;
static lv_obj_t *setting_minus, *setting_plus, *measure_button;
static bool measuring, short_sample;
static const char *const pace_names[PACE_COUNT] = {
    [PACE_FOLLOW] = "Веду пальцем", [PACE_STROKE] = "Глажу", [PACE_TICKLE] = "Смешу"
};
static DateField_t date_field;
static struct tm editor;
static int64_t next_frame;
static GameKind_t selected_game;
static GameRound_t round_state;
static lv_obj_t *game_strip, *game_cards[GAME_COUNT]; // Карточки по GameKind_t
static lv_obj_t *game_keys[MEMORY_KEYS];              // Клавиши по номеру ответа
static Label_t key_text[MEMORY_KEYS];                 // Подпись по номеру клавиши
static int strip_origin_y;
enum { CARD_HEIGHT = 72, CARD_STEP = 80, STRIP_CENTER = 62 };
static const char *const game_titles[GAME_COUNT] = { "Огоньки", "Сигнал", "Эхо" };
static const char *const game_hints[GAME_COUNT] = { "Поймай пять огоньков", "Дождись сигнала", "Повтори вспышки" };


/* Одно и то же значение сохраняет текущую область экрана чистой */
static void Text(Label_t *label, const char *format, ...)
{
    if (!label->object)
        return;
    char buffer[sizeof(label->text)];
    va_list args;
    va_start(args, format);
    vsnprintf(buffer, sizeof(buffer), format, args);
    va_end(args);
    if (!strcmp(buffer, label->text))
        return;
    strlcpy(label->text, buffer, sizeof(label->text));
    lv_label_set_text_static(label->object, label->text);
}

/* Настраивает строку по центру видимой хорды */
static lv_obj_t *Label(lv_obj_t *parent, int center_y, int width, const char *caption)
{
    lv_obj_t *label = lv_label_create(parent);
    lv_obj_set_width(label, width);
    lv_obj_set_style_text_align(label, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_color(label, lv_color_hex(WHITE), 0);
    lv_label_set_long_mode(label, LV_LABEL_LONG_CLIP);
    lv_label_set_text_static(label, caption);
    lv_obj_align(label, LV_ALIGN_TOP_MID, 0, center_y - 13);
    return label;
}

/* Календарное поле остается в допустимом диапазоне после изменения месяца */
static void EditDate(int step)
{
    int year = editor.tm_year + 1900, month = editor.tm_mon + 1;
    switch (date_field) {
    case DATE_YEAR: editor.tm_year = 100 + (editor.tm_year - 100 + step + 100) % 100; break;
    case DATE_MONTH: editor.tm_mon = (editor.tm_mon + step + 12) % 12; break;
    case DATE_DAY: {
        int days = Board_MonthDays(year, month);
        editor.tm_mday = 1 + (editor.tm_mday - 1 + step + days) % days;
        break;
    }
    case DATE_HOUR: editor.tm_hour = (editor.tm_hour + step + 24) % 24; break;
    case DATE_MINUTE: editor.tm_min = (editor.tm_min + step + 60) % 60; break;
    default: break;
    }
    int days = Board_MonthDays(editor.tm_year + 1900, editor.tm_mon + 1);
    if (editor.tm_mday > days)
        editor.tm_mday = days;
}

static void ShowPalette(void);
static void SavePalette(void);

/* Навигация откладывается до выхода из обработчика LVGL */
static void Click(lv_event_t *event)
{
    if (screen_loading || touch.skip_click || target != page)
        return;
    Action_t action = (Action_t)(intptr_t)lv_event_get_user_data(event);
    static const Page_t destination[] = { MENU, FACE, CLOCK, TIMER, RECORDER, PLAYER, SETTINGS, EDITOR, DIAGNOSTICS, PALETTE, SOUND_LOCATOR, PACE_METER, GAME_LIST };
    if (action <= GO_GAMES) {
        target = destination[action];
        return;
    }
    int step = action == LESS ? -1 : 1;
    if (page == TIMER) {
        if (action == ACTION)
            App_TimerToggle(app);
        else if (action == SECONDARY)
            App_TimerReset(app);
        else
            App_Duration(app, (int)app->duration_min + step);
    }
    else if (page == PLAYER) {
        if (action == ACTION)
            App_Audio(app, app->audio.mode == AUDIO_MUSIC ? AUDIO_STOP : AUDIO_PLAY);
        else if (action == NEXT)
            App_Audio(app, AUDIO_NEXT);
        else
            App_Adjust(app, SET_VOLUME, step * 5);
    }
    else if (page == RECORDER) {
        if (action == ACTION)
            App_Audio(app, app->audio.mode == AUDIO_RECORD ? AUDIO_STOP : AUDIO_CAPTURE);
        else
            App_Audio(app, app->audio.mode == AUDIO_REPLAY ? AUDIO_STOP : AUDIO_LAST);
    }
    else if (page == SETTINGS) {
        if (action == PREVIOUS)
            setting_field = (setting_field + SETTINGS_PAGES - 1) % SETTINGS_PAGES;
        else if (action == NEXT)
            setting_field = (setting_field + 1) % SETTINGS_PAGES;
        else if (setting_field < SET_COUNT && (action == LESS || action == MORE)) {
            int amount = setting_field == SET_SLEEP || setting_field == SET_SOUNDS || setting_field == SET_MIC_FLIP ? 1 : 5;
            if (setting_field == SET_EMPTY_MV || setting_field == SET_FULL_MV)
                amount = 10;
            App_Adjust(app, setting_field, step * amount);
        }
    }
    else if (page == PALETTE) {
        if (action == PALETTE_RESET) {
            memcpy(draft_colors, pet_default_colors, sizeof(draft_colors));
            SavePalette();
        }
        else
            color_role = (PetColor_t)(action - PICK_EYES);
        ShowPalette();
    }
    else if (page == EDITOR) {
        if (action == NEXT)
            date_field = (date_field + 1) % DATE_FIELDS;
        else if (action == ACTION) {
            if (Services_SetClock(editor)) {
                target = CLOCK;
                setting_clock = true;
            }
        }
        else
            EditDate(step);
    }
    else if (page == DIAGNOSTICS && action == PERF) {
        startup_profile_until_ms = 0;
        profile = !profile;
        Performance_Enable(profile);
    }
}

/* Плашка кнопки имеет устойчивый размер и простую зону касания */
static lv_obj_t *Button(View_t *view, int x, int y, int width, const char *caption, Action_t action)
{
    lv_obj_t *button = lv_btn_create(view->root);
    lv_obj_remove_style_all(button);
    lv_obj_set_size(button, width, 43);
    lv_obj_set_pos(button, x - width / 2, y - 21);
    lv_obj_set_style_radius(button, 17, 0);
    lv_obj_set_style_bg_color(button, lv_color_hex(CARD), 0);
    lv_obj_set_style_bg_opa(button, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(button, lv_color_hex(0x416765), LV_STATE_PRESSED);
    lv_obj_add_event_cb(button, Click, LV_EVENT_CLICKED, (void *)(intptr_t)action);
    lv_obj_t *label = lv_label_create(button);
    lv_label_set_text_static(label, caption);
    lv_obj_set_style_text_color(label, lv_color_hex(MINT), 0);
    lv_obj_center(label);
    return label;
}

/* Геометрия игровой карточки или клавиши задает и видимую область, и область касания */
static lv_obj_t *GameBox(lv_obj_t *parent, int x, int y, int width, int height, int radius, uint32_t color)
{
    lv_obj_t *box = lv_obj_create(parent);
    lv_obj_remove_style_all(box);
    lv_obj_clear_flag(box, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(box, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_ADV_HITTEST);
    lv_obj_set_size(box, width, height);
    lv_obj_set_pos(box, x, y);
    lv_obj_set_style_radius(box, radius, 0);
    lv_obj_set_style_bg_color(box, lv_color_hex(color), 0);
    lv_obj_set_style_bg_opa(box, LV_OPA_COVER, 0);
    return box;
}

static void StripPosition(void *strip, int32_t y)
{
    lv_obj_set_y(strip, y);
}

/* У границ списка остается пустое место со стороны отсутствующей карточки */
static void SelectGame(int index, bool animate)
{
    if (index >= 0 && index < GAME_COUNT)
        selected_game = (GameKind_t)index;
    for (unsigned i = 0; i < GAME_COUNT; ++i)
        lv_obj_set_style_bg_color(game_cards[i], lv_color_hex(i == (unsigned)selected_game ? 0x346661 : CARD), 0);

    int y = STRIP_CENTER - (int)selected_game * CARD_STEP;
    lv_anim_del(game_strip, StripPosition);
    if (!animate) {
        lv_obj_set_y(game_strip, y);
        return;
    }
    lv_anim_t slide;
    lv_anim_init(&slide);
    lv_anim_set_var(&slide, game_strip);
    lv_anim_set_exec_cb(&slide, StripPosition);
    lv_anim_set_values(&slide, lv_obj_get_y(game_strip), y);
    lv_anim_set_path_cb(&slide, lv_anim_path_ease_out);
    lv_anim_set_time(&slide, 130);
    lv_anim_start(&slide);
}

static void BuildGames(View_t *view)
{
    Label(view->root, 46, 180, "Игры");
    lv_obj_t *window = GameBox(view->root, 45, 70, 270, 196, 0, BACKGROUND);
    game_strip = GameBox(window, 0, 0, 270, GAME_COUNT * CARD_STEP, 0, BACKGROUND);
    for (unsigned i = 0; i < GAME_COUNT; ++i) {
        game_cards[i] = GameBox(game_strip, 5, i * CARD_STEP, 260, CARD_HEIGHT, 22, CARD);
        Label(game_cards[i], 24, 242, game_titles[i]);
        lv_obj_t *hint = Label(game_cards[i], 51, 246, game_hints[i]);
        lv_obj_set_style_text_color(hint, lv_color_hex(MINT), 0);
    }
    SelectGame(selected_game, false);
    Button(view, 180, 303, 145, "К питомцу", GO_FACE);
}

static bool GameHit(lv_obj_t *object, int x, int y)
{
    lv_point_t point = { .x = x, .y = y };
    return !lv_obj_has_flag(object, LV_OBJ_FLAG_HIDDEN) && lv_obj_hit_test(object, &point);
}

/* Покой до касания, вертикальный сдвиг за пальцем и один шаг после отпускания */
static void ListTouch(bool started, bool released, int x, int y)
{
    if (started) {
        lv_anim_del(game_strip, StripPosition);
        strip_origin_y = lv_obj_get_y(game_strip);
    }
    int dy = y - touch.origin_y, dx = x - touch.origin_x;
    if (touch.down && abs(dy) > 10 && abs(dy) > abs(dx)) {
        int position = strip_origin_y + dy;
        position = LV_CLAMP(STRIP_CENTER - (GAME_COUNT - 1) * CARD_STEP, position, STRIP_CENTER);
        lv_obj_set_y(game_strip, position);
    }
    if (!released)
        return;

    int selected = selected_game;
    if (abs(dy) >= 38 && abs(dy) > abs(dx))
        selected += dy < 0 ? 1 : -1;
    else if (!touch.skip_click && GameHit(lv_obj_get_parent(game_strip), x, y)) {
        for (int i = 0; i < GAME_COUNT; ++i) {
            if (GameHit(game_cards[i], x, y)) {
                if (i == selected)
                    target = GAME_PLAY;
                selected = i;
                break;
            }
        }
    }
    SelectGame(selected, true);
}

static void BuildRound(View_t *view)
{
    view->value.object = Label(view->root, 48, 188, "");
    view->detail.object = Label(view->root, 94, 250, "");
    for (unsigned i = 0; i < MEMORY_KEYS; ++i) {
        game_keys[i] = GameBox(view->root, 0, 0, 66, 66, 33, CARD);
        key_text[i].object = Label(game_keys[i], 33, 64, "");
        key_text[i].text[0] = 0;
    }
    Button(view, 180, 300, 140, "К играм", GO_GAMES);
}

/* Содержимое площадки меняется на границах игровых состояний */
static void PaintRound(void)
{
    View_t *view = &pages[GAME_PLAY];
    GameRound_t *round = &round_state;
    bool ended = round->phase == ROUND_LOST || round->phase == ROUND_WON;
    Text(&view->value, "%s", game_titles[round->kind]);
    if (ended) {
        if (round->phase == ROUND_LOST)
            Text(&view->detail, "%s", round->kind == GAME_SIGNAL ? "Рановато!" : "Другая клавиша");
        else if (round->kind == GAME_LIGHTS)
            Text(&view->detail, "Пять за %lld,%02lld с", (long long)(round->result_ms / 1000), (long long)(round->result_ms / 10 % 100));
        else if (round->kind == GAME_SIGNAL)
            Text(&view->detail, "Реакция %lld мс", (long long)round->result_ms);
        else
            Text(&view->detail, "Все пять верно!");
    }
    else if (round->kind == GAME_LIGHTS)
        Text(&view->detail, "Огоньки %u / %u", round->hits, LIGHT_COUNT);
    else if (round->kind == GAME_SIGNAL)
        Text(&view->detail, "%s", round->phase == ROUND_WAIT ? "Жди зеленого" : "Жми сейчас!");
    else
        Text(&view->detail, round->phase == ROUND_INPUT ? "Твой ход %u / %u" : "Запомни %u / %u",
            round->phase == ROUND_INPUT ? round->hits : round->shown + 1, round->length);

    static const int centers[LIGHT_POSITIONS][2] = { // Позиция огонька, координаты x и y в пикселях
        {90,144}, {150,142}, {215,142}, {270,154}, {264,222}, {205,238}, {144,224}, {88,210}
    };
    unsigned count = !ended && round->kind == GAME_MEMORY ? MEMORY_KEYS : 1;
    for (unsigned i = 0; i < MEMORY_KEYS; ++i) {
        lv_obj_t *key = game_keys[i];
        if (i >= count) {
            lv_obj_add_flag(key, LV_OBJ_FLAG_HIDDEN);
            continue;
        }
        int x = 180, y = 181, size = 100;
        uint32_t color = CARD;
        if (ended)
            Text(&key_text[i], "Еще раз");
        else if (round->kind == GAME_LIGHTS) {
            x = centers[round->light][0];
            y = centers[round->light][1];
            size = 54;
            color = 0xffc566;
            Text(&key_text[i], "");
        }
        else if (round->kind == GAME_SIGNAL) {
            color = round->phase == ROUND_WAIT ? 0x80504e : 0x3e8468;
            Text(&key_text[i], "%s", round->phase == ROUND_WAIT ? "Жди" : "Жми!");
        }
        else {
            x = 98 + 82 * (int)i;
            size = 68;
            if (round->phase == ROUND_FLASH && round->sequence[round->shown] == i)
                color = 0x598d76;
            Text(&key_text[i], "%u", i + 1);
        }
        lv_obj_clear_flag(key, LV_OBJ_FLAG_HIDDEN);
        lv_obj_set_size(key, size, size);
        lv_obj_set_pos(key, x - size / 2, y - size / 2);
        lv_obj_set_style_radius(key, size / 2, 0);
        lv_obj_set_style_bg_color(key, lv_color_hex(color), 0);
        lv_obj_set_width(key_text[i].object, size);
        lv_obj_center(key_text[i].object);
    }
}

/* Одна игровая команда на начало контакта, включая фальстарт до сигнала */
static void RoundTouch(int x, int y, int64_t now)
{
    for (unsigned i = 0; i < MEMORY_KEYS; ++i) {
        if (!GameHit(game_keys[i], x, y))
            continue;
        if (round_state.phase == ROUND_WON || round_state.phase == ROUND_LOST)
            Game_Start(&round_state, selected_game, now);
        else
            Game_Press(&round_state, i, now);
        PaintRound();
        return;
    }
}

/* LVGL пропускает опрос при анимации. Снимок сенсора учитывает палец на стыке экранов */
static void ScreenLoaded(lv_event_t *event)
{
    if (lv_event_get_target(event) != pages[page].root)
        return;
    int x, y;
    Gesture_Reset(&touch, Services_Touch(&x, &y));
    if (page == GAME_PLAY && round_state.kind == GAME_LIGHTS)
        round_state.start_ms = App_Now();
    screen_loading = false;
}

static void BuildPalette(View_t *view);

/* На круге видны возможные стороны. У равной оценки симметричные участки сверху и снизу */
static void DrawSoundRing(lv_event_t *event)
{
    lv_area_t box;
    lv_obj_get_coords(lv_event_get_target(event), &box);
    lv_point_t center = {box.x1 + 180, box.y1 + 180};
    lv_draw_ctx_t *ctx = lv_event_get_draw_ctx(event);
    lv_draw_arc_dsc_t pen;
    lv_draw_arc_dsc_init(&pen);
    pen.width = 8;
    pen.color = lv_color_hex(CARD);
    lv_draw_arc(ctx, &pen, &center, 172, 0, 360);
    pen.color = lv_color_hex(MINT);
    if (ring_sector == RING_LEFT)
        lv_draw_arc(ctx, &pen, &center, 172, 90, 270);
    else if (ring_sector == RING_RIGHT)
        lv_draw_arc(ctx, &pen, &center, 172, 270, 90);
    else if (ring_sector == RING_BOTH) {
        lv_draw_arc(ctx, &pen, &center, 172, 60, 120);
        lv_draw_arc(ctx, &pen, &center, 172, 240, 300);
    }
}

/* Последняя отметка кратко видна после хлопка и затем гаснет */
static void RefreshLocator(View_t *view)
{
    const AudioStatus_t *audio = &app->audio;
    int64_t now = App_Now();
    RingSector_t sector = RING_EMPTY;
    const char *caption;
    if (!audio->ready)
        caption = "Микрофоны недоступны";
    else if (!app->settings.values[SET_SENSE])
        caption = "Чувствительность 0%";
    else if (audio->mode == AUDIO_RECORD)
        caption = "Идет запись";
    else if (audio->mode == AUDIO_MUSIC || audio->mode == AUDIO_REPLAY)
        caption = "Идет воспроизведение";
    else if (audio->bearing_ms && now - audio->bearing_ms <= 500) {
        int side = App_SoundSide(app);
        sector = side < 0 ? RING_LEFT : side > 0 ? RING_RIGHT : RING_BOTH;
        caption = side < 0 ? "Слева" : side > 0 ? "Справа" : "Спереди или сзади";
    }
    else if (!audio->locating)
        caption = "Пауза измерения";
    else if (audio->signal_ms && now - audio->signal_ms <= 500)
        caption = "Сторона неясна";
    else
        caption = "Тише порога";

    Text(&view->value, "%s", caption);
    if (audio->ready && audio->mode == AUDIO_QUIET && (audio->locating || !app->settings.values[SET_SENSE]))
        Text(&view->detail, "Уровень %u%%", audio->level);
    else if (sector != RING_EMPTY)
        Text(&view->detail, "Последний отклик");
    else
        Text(&view->detail, "");
    if (sector != ring_sector) {
        ring_sector = sector;
        lv_obj_invalidate(sound_ring);
    }
}

/* Статические страницы появляются при первом входе и затем используются повторно */
static void Build(Page_t id)
{
    View_t *view = &pages[id];
    view->root = lv_obj_create(NULL);
    lv_obj_add_event_cb(view->root, ScreenLoaded, LV_EVENT_SCREEN_LOADED, NULL);
    lv_obj_remove_style_all(view->root);
    lv_obj_set_style_bg_color(view->root, lv_color_hex(BACKGROUND), 0);
    lv_obj_set_style_bg_opa(view->root, LV_OPA_COVER, 0);
    lv_obj_set_style_text_font(view->root, &petbox_font, 0);
    lv_obj_clear_flag(view->root, LV_OBJ_FLAG_SCROLLABLE);
    if (id == FACE)
        return;
    static const char *const titles[] = { "", "Помощник", "Часы", "Таймер", "Диктофон", "Музыка",
        "Настройки", "Дата и время", "Устройство", "Палитра" };
    if (id == GAME_LIST) {
        BuildGames(view);
        return;
    }
    if (id == GAME_PLAY) {
        BuildRound(view);
        return;
    }
    if (id == PALETTE) {
        BuildPalette(view);
        return;
    }
    if (id == PACE_METER) {
        view->value.object = Label(view->root, 74, 232, "");
        view->detail.object = Label(view->root, 169, 280, "");
        view->action.object = Button(view, 180, 298, 136, "Отмена", GO_SETTINGS);
        return;
    }
    if (id == SOUND_LOCATOR) {
        sound_ring = lv_obj_create(view->root);
        lv_obj_remove_style_all(sound_ring);
        lv_obj_set_size(sound_ring, 360, 360);
        lv_obj_clear_flag(sound_ring, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_add_event_cb(sound_ring, DrawSoundRing, LV_EVENT_DRAW_MAIN_END, NULL);
        Label(view->root, 73, 230, "Источник звука");
        view->value.object = Label(view->root, 161, 284, "");
        view->detail.object = Label(view->root, 201, 202, "");
        Button(view, 180, 277, 170, "К настройкам", GO_SETTINGS);
        return;
    }
    Label(view->root, 48, 210, titles[id]);
    Button(view, 180, 307, 132, "К питомцу", GO_FACE);
    if (id == MENU) {
        view->detail.object = Label(view->root, 77, 245, "");
        Button(view, 115, 116, 120, "Часы", GO_CLOCK);
        Button(view, 245, 116, 120, "Таймер", GO_TIMER);
        Button(view, 108, 174, 136, "Диктофон", GO_REC);
        Button(view, 252, 174, 136, "Музыка", GO_PLAYER);
        Button(view, 113, 231, 138, "Настройки", GO_SETTINGS);
        Button(view, 252, 231, 128, "Система", GO_DIAG);
        return;
    }
    view->value.object = Label(view->root, 94, 270, "");
    if (id == SETTINGS) {
        view->detail.object = Label(view->root, 135, 156, "");
        setting_minus = lv_obj_get_parent(Button(view, 74, 135, 48, "-", LESS));
        setting_plus = lv_obj_get_parent(Button(view, 286, 135, 48, "+", MORE));
        measure_button = lv_obj_get_parent(Button(view, 285, 135, 86, "Замер", GO_MEASURE));
        lv_obj_add_flag(measure_button, LV_OBJ_FLAG_HIDDEN);
        view->action.object = Label(view->root, 169, 236, "");
        Button(view, 113, 207, 114, "Пред.", PREVIOUS);
        Button(view, 247, 207, 114, "Далее", NEXT);
        Button(view, 91, 256, 108, "Палитра", GO_PALETTE);
        Button(view, 237, 256, 164, "Откуда звук", GO_LOCATOR);
        return;
    }
    view->detail.object = Label(view->root, 137, 304, "");
    if (id == PLAYER)
        lv_label_set_long_mode(view->value.object, LV_LABEL_LONG_SCROLL_CIRCULAR);
    if (id == CLOCK) {
        Button(view, 180, 225, 190, "Дата и время", GO_EDIT);
        return;
    }
    if (id == DIAGNOSTICS) {
        view->action.object = Button(view, 180, 247, 215, "Замеры", PERF);
        return;
    }
    if (id == RECORDER) {
        view->action.object = Button(view, 180, 207, 220, "Запись", ACTION);
        Button(view, 180, 259, 172, "Прослушка", SECONDARY);
        return;
    }
    Button(view, 81, 197, 58, "-", LESS);
    Button(view, 279, 197, 58, "+", MORE);
    if (id == TIMER) {
        view->action.object = Button(view, 180, 197, 124, "Старт", ACTION);
        Button(view, 180, 251, 140, "Сброс", SECONDARY);
    }
    else if (id == PLAYER) {
        view->action.object = Button(view, 180, 197, 124, "Пуск", ACTION);
        Button(view, 180, 251, 175, "Другая песня", NEXT);
    }
    else if (id == EDITOR) {
        Button(view, 180, 197, 124, "Поле", NEXT);
        Button(view, 180, 251, 175, "Готово", ACTION);
    }
}

/* Обновление рабочей палитры заканчивает одно изменение в NVS */
static void SavePalette(void)
{
    if (memcmp(app->settings.colors, draft_colors, sizeof(draft_colors)) == 0)
        return;
    App_SetPalette(app, draft_colors);
    for (unsigned side = 0; side < 2; ++side) {
        lv_obj_set_style_bg_color(eyes[side].object, lv_color_hex(draft_colors[COLOR_EYES]), 0);
        lv_obj_set_style_bg_color(glints[side].object, lv_color_hex(draft_colors[COLOR_EYES]), 0);
        lv_obj_set_style_bg_color(brows[side].object, lv_color_hex(draft_colors[COLOR_EXPRESSION]), 0);
        lv_obj_set_style_bg_color(cheeks[side].object, lv_color_hex(draft_colors[COLOR_CHEEKS]), 0);
    }
    lv_obj_set_style_bg_color(mouth.object, lv_color_hex(draft_colors[COLOR_EXPRESSION]), 0);
    lv_obj_set_style_bg_color(tongue.object, lv_color_hex(draft_colors[COLOR_CHEEKS]), 0);
}

/* У каждой детали миниатюры те же назначение цвета и порядок слоев, что у лица */
static void PreviewPart(lv_draw_ctx_t *ctx, int x, int y, int width, int height, uint32_t color)
{
    lv_draw_rect_dsc_t fill;
    lv_draw_rect_dsc_init(&fill);
    fill.bg_color = lv_color_hex(color);
    fill.bg_opa = LV_OPA_COVER;
    fill.radius = LV_RADIUS_CIRCLE;
    lv_area_t box = {x, y, x + width - 1, y + height - 1};
    lv_draw_rect(ctx, &fill, &box);
}

static void DrawPreview(lv_event_t *event)
{
    lv_area_t area;
    lv_obj_get_coords(lv_event_get_target(event), &area);
    lv_draw_ctx_t *ctx = lv_event_get_draw_ctx(event);
    int x = area.x1, y = area.y1;
    for (int side = 0; side < 2; ++side) {
        int eye_x = x + 24 + 59 * side;
        PreviewPart(ctx, eye_x + 2, y + 1, 21, 4, draft_colors[COLOR_EXPRESSION]);
        PreviewPart(ctx, eye_x, y + 9, 25, 28, draft_colors[COLOR_EYES]);
        PreviewPart(ctx, eye_x + 6, y + 16, 13, 14, INK);
        PreviewPart(ctx, eye_x + 8, y + 17, 4, 4, draft_colors[COLOR_EYES]);
        PreviewPart(ctx, eye_x - 7 + 12 * side, y + 38, 21, 6, draft_colors[COLOR_CHEEKS]);
    }
    PreviewPart(ctx, x + 53, y + 36, 26, 13, draft_colors[COLOR_EXPRESSION]);
    PreviewPart(ctx, x + 51, y + 32, 30, 11, BACKGROUND);
}

/* Предпросмотр обновляется при движении, запись следует после отпускания */
static void PaletteSlider(lv_event_t *event)
{
    lv_event_code_t code = lv_event_get_code(event);
    if (screen_loading || page != PALETTE || touch.blocked)
        return;
    if (code == LV_EVENT_RELEASED || code == LV_EVENT_PRESS_LOST) {
        SavePalette();
        return;
    }
    if (code != LV_EVENT_VALUE_CHANGED)
        return;
    unsigned shift = (unsigned)(uintptr_t)lv_event_get_user_data(event);
    uint32_t value = lv_slider_get_value(lv_event_get_target(event));
    draft_colors[color_role] = (draft_colors[color_role] & ~(0xffu << shift)) | (value << shift);
    lv_obj_invalidate(palette_preview);
}

/* Выбранная деталь получает обводку, компоненты RGB следуют за ее цветом */
static void ShowPalette(void)
{
    for (unsigned role = 0; role < PET_COLOR_COUNT; ++role)
        lv_obj_set_style_border_width(role_buttons[role], role == color_role ? 2 : 0, 0);
    for (unsigned channel = 0; channel < 3; ++channel) {
        unsigned shift = 16 - 8 * channel;
        lv_slider_set_value(channels[channel], (draft_colors[color_role] >> shift) & 255, LV_ANIM_OFF);
    }
    lv_obj_invalidate(palette_preview);
}

static void BuildPalette(View_t *view)
{
    Label(view->root, 33, 155, "Палитра");
    palette_preview = lv_obj_create(view->root);
    lv_obj_remove_style_all(palette_preview);
    lv_obj_set_pos(palette_preview, 114, 51);
    lv_obj_set_size(palette_preview, 132, 50);
    lv_obj_clear_flag(palette_preview, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_event_cb(palette_preview, DrawPreview, LV_EVENT_DRAW_MAIN_END, NULL);

    role_buttons[COLOR_EYES] = lv_obj_get_parent(Button(view, 74, 128, 77, "Глаза", PICK_EYES));
    role_buttons[COLOR_EXPRESSION] = lv_obj_get_parent(Button(view, 180, 128, 126, "Брови и рот", PICK_EXPRESSION));
    role_buttons[COLOR_CHEEKS] = lv_obj_get_parent(Button(view, 286, 128, 77, "Щеки", PICK_CHEEKS));
    for (unsigned role = 0; role < PET_COLOR_COUNT; ++role)
        lv_obj_set_style_border_color(role_buttons[role], lv_color_hex(MINT), 0);

    static const char *const names[] = {"R", "G", "B"};
    static const unsigned tint[] = {0xef847c, 0x7ad59c, 0x79aee5};
    for (unsigned channel = 0; channel < 3; ++channel) {
        int y = 174 + 35 * channel;
        lv_obj_t *label = Label(view->root, y, 35, names[channel]);
        lv_obj_set_x(label, -118);
        lv_obj_t *slider = lv_slider_create(view->root);
        channels[channel] = slider;
        lv_slider_set_range(slider, 0, 255);
        lv_obj_set_pos(slider, 96, y - 5);
        lv_obj_set_size(slider, 188, 10);
        lv_obj_set_ext_click_area(slider, 9);
        lv_obj_set_style_bg_color(slider, lv_color_hex(CARD), LV_PART_MAIN);
        lv_obj_set_style_bg_color(slider, lv_color_hex(tint[channel]), LV_PART_INDICATOR);
        lv_obj_set_style_bg_color(slider, lv_color_hex(tint[channel]), LV_PART_KNOB);
        lv_obj_add_event_cb(slider, PaletteSlider, LV_EVENT_ALL, (void *)(uintptr_t)(16 - 8 * channel));
    }
    Button(view, 118, 291, 126, "Исходная", PALETTE_RESET);
    Button(view, 247, 291, 110, "Готово", GO_SETTINGS);
}

/* Создает цветные детали лица только при запуске */
static void InitShape(Shape_t *shape, unsigned color)
{
    shape->object = lv_obj_create(pages[FACE].root);
    lv_obj_remove_style_all(shape->object);
    lv_obj_clear_flag(shape->object, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_radius(shape->object, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_opa(shape->object, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(shape->object, lv_color_hex(color), 0);
    shape->w = -1;
}

/* Целочисленная геометрия ограничивает инвалидацию реально измененными деталями */
static void Place(Shape_t *s, int cx, int cy, int w, int h)
{
    /* Масштаб 5/4 относительно центра экрана применяется и к границам касания */
    cx = 180 + (cx - 180) * 5 / 4;
    cy = 180 + (cy - 180) * 5 / 4;
    w = w * 5 / 4;
    h = h * 5 / 4;
    int x = cx - w / 2, y = cy - h / 2;
    if (s->w != w || s->h != h) {
        lv_obj_set_size(s->object, w, h);
        s->w = w;
        s->h = h;
    }
    if (s->x != x || s->y != y) {
        lv_obj_set_pos(s->object, x, y);
        s->x = x;
        s->y = y;
    }
}

/* Значок батареи виден только при достоверном напряжении подключенной цепи */
static void ChargeIndicator(void)
{
    int percent = app->sensors.battery.mode == BAT_CONNECTED ? app->sensors.battery.percent : -1;
    if (percent == visible_charge)
        return;
    visible_charge = percent;
    if (percent < 0) {
        lv_obj_add_flag(charge_icon, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(face_charge.object, LV_OBJ_FLAG_HIDDEN);
        return;
    }
    lv_obj_clear_flag(charge_icon, LV_OBJ_FLAG_HIDDEN);
    lv_obj_clear_flag(face_charge.object, LV_OBJ_FLAG_HIDDEN);
    lv_obj_set_width(charge_fill, 22 * percent / 100);
    Text(&face_charge, "%d%%", percent);
}

typedef enum { OPEN_EYE, ARC_EYE, HEART_EYE, SPIRAL_EYE, SQUEEZE_EYE, STAR_EYE } EyeKind_t;
/* Форму закрытого глаза определяет сторона фактического касания */
static EyeKind_t EyeKind(PetMood_t mood, unsigned side)
{
    switch (mood) {
    case PET_WINK: return side == wink_side ? ARC_EYE : OPEN_EYE;
    case PET_HAPPY:
    case PET_SLEEP: return ARC_EYE;
    case PET_LOVE: return HEART_EYE;
    case PET_DIZZY: return SPIRAL_EYE;
    case PET_LOUD:
    case PET_GIGGLE: return SQUEEZE_EYE;
    case PET_DANCE: return STAR_EYE;
    default: return OPEN_EYE;
    }
}

/* Контуры занимают малую область каждого глаза, точки заданы в процентах */
static void DrawEye(lv_event_t *event)
{
    static const lv_point_t arch[] = {{0,80},{18,41},{35,20},{50,16},{65,20},{82,41},{100,80}};
    static const lv_point_t heart[] = {{50,98},{14,63},{2,43},{1,26},{9,11},{25,5},{39,9},{50,22},
        {61,9},{75,5},{91,11},{99,26},{98,43},{86,63},{50,98}};
    static const lv_point_t spiral[] = {{51,49},{57,44},{64,51},{62,62},{49,69},{36,62},{32,49},
        {38,33},{52,25},{70,29},{81,43},{80,64},{66,81},{45,86},{24,76},{11,57},{13,32},
        {29,12},{54,4},{78,12},{98,33}};
    static const lv_point_t squeeze[] = {{10,4},{87,51},{10,96}};
    static const lv_point_t star[] = {{50,2},{63,36},{98,49},{63,63},{50,98},{36,64},{2,49},{36,36},{50,2}};
    typedef struct {
        const lv_point_t *points;  // Координаты по номеру вершины
        unsigned count;           // Число вершин
    } Outline_t;
    static const Outline_t outlines[] = {
        [ARC_EYE] = {arch, sizeof(arch) / sizeof(*arch)}, [HEART_EYE] = {heart, sizeof(heart) / sizeof(*heart)},
        [SPIRAL_EYE] = {spiral, sizeof(spiral) / sizeof(*spiral)},
        [SQUEEZE_EYE] = {squeeze, sizeof(squeeze) / sizeof(*squeeze)}, [STAR_EYE] = {star, sizeof(star) / sizeof(*star)}
    };
    unsigned side = (unsigned)(uintptr_t)lv_event_get_user_data(event);
    EyeKind_t kind = EyeKind(app->pet.mood, side);
    if (kind == OPEN_EYE)
        return;

    lv_area_t box;
    lv_obj_get_coords(lv_event_get_target(event), &box);
    lv_draw_line_dsc_t pen;
    lv_draw_line_dsc_init(&pen);
    pen.width = kind == SPIRAL_EYE ? 5 : 7;
    pen.round_start = true;
    pen.round_end = true;
    pen.color = lv_color_hex(app->settings.colors[COLOR_EYES]);
    int width = lv_area_get_width(&box) - pen.width;
    int height = lv_area_get_height(&box) - pen.width;
    lv_point_t previous = {0};
    for (unsigned vertex = 0; vertex < outlines[kind].count; ++vertex) {
        lv_point_t point = outlines[kind].points[vertex];
        int x = side ? 100 - point.x : point.x;
        int y = app->pet.mood == PET_SLEEP ? 100 - point.y : point.y;
        lv_point_t next = {box.x1 + pen.width / 2 + x * width / 100,
            box.y1 + pen.width / 2 + y * height / 100};
        if (vertex)
            lv_draw_line(lv_event_get_draw_ctx(event), &pen, &previous, &next);
        previous = next;
    }
}

/* Сплошная заливка нужна только открытому глазу со зрачком */
static void StyleFace(PetMood_t mood)
{
    static int last_mood = -1;
    static unsigned last_wink_side;
    if (last_mood == (int)mood && last_wink_side == wink_side)
        return;
    last_mood = mood;
    last_wink_side = wink_side;
    for (unsigned side = 0; side < 2; ++side) {
        bool open = EyeKind(mood, side) == OPEN_EYE;
        lv_obj_set_style_bg_opa(eyes[side].object, open ? LV_OPA_COVER : LV_OPA_TRANSP, LV_PART_MAIN);
        if (open) {
            lv_obj_clear_flag(pupils[side].object, LV_OBJ_FLAG_HIDDEN);
            lv_obj_clear_flag(glints[side].object, LV_OBJ_FLAG_HIDDEN);
        }
        else {
            lv_obj_add_flag(pupils[side].object, LV_OBJ_FLAG_HIDDEN);
            lv_obj_add_flag(glints[side].object, LV_OBJ_FLAG_HIDDEN);
        }
        lv_obj_invalidate(eyes[side].object);
    }
    if (mood == PET_GIGGLE || mood == PET_TALK)
        lv_obj_clear_flag(tongue.object, LV_OBJ_FLAG_HIDDEN);
    else
        lv_obj_add_flag(tongue.object, LV_OBJ_FLAG_HIDDEN);
}

/* Согласованная поза управляет геометрией глаз, бликов, щек и рта */
static void DrawFace(void)
{
    ChargeIndicator();
    if (hint_until_ms && App_Now() >= hint_until_ms) {
        lv_obj_add_flag(menu_hint, LV_OBJ_FLAG_HIDDEN);
        hint_until_ms = 0;
    }
    Pet_Animate(&app->pet, &pose, App_Now(), app->audio.level);
    PetMood_t mood = app->pet.mood;
    StyleFace(mood);
    int head_x = (int)(pose.x * 0.6f);
    int head_y = (int)(pose.y * 0.6f + pose.lift);
    for (unsigned side = 0; side < 2; ++side) {
        int sign = side ? 1 : -1;
        int x = 180 + sign * 64 + head_x, y = 157 + head_y;
        int height = fmaxf(3, pose.eye * 2);
        EyeKind_t kind = EyeKind(mood, side);
        if (kind == ARC_EYE)
            height = mood == PET_SLEEP ? 12 : 27;
        if (kind == SQUEEZE_EYE)
            height = mood == PET_LOUD ? 38 : 28;
        int pupil = fminf(mood == PET_SURPRISED ? 14 : 32, height - 2);
        int shine = fminf(9, pupil / 3);
        Place(&eyes[side], x, y, pose.width * 2, height);
        Place(&pupils[side], x + pose.x / 3, y + pose.y / 3, pupil, pupil);
        Place(&glints[side], x + pose.x / 3 - pupil / 5, y + pose.y / 3 - pupil / 5, shine, shine);
        Place(&cheeks[side], x + sign * 21, 200 + head_y, 25 + pose.blush, 5 + pose.blush / 2);
        Place(&brows[side], x, y - 43 + sign * pose.tilt, 29, 6);
    }
    int mouth_w = mood == PET_SURPRISED || mood == PET_DIZZY ? 22 : 26 + pose.smile;
    Place(&mouth, 180 + head_x, 213 + head_y, mouth_w, 2 * pose.mouth + pose.smile);
    if (mood == PET_GIGGLE || mood == PET_TALK)
        Place(&tongue, 180 + head_x, 217 + head_y + pose.mouth / 2, mouth_w / 2, fmaxf(4, pose.mouth * 0.6f));
    Place(&mouth_cover, 180 + head_x, 202 + head_y, 35 + pose.smile, 2 * pose.smile);
}

/* Главная страница и постоянные детали лица */
void Ui_Init(App_t *device)
{
    app = device;
    Build(FACE);
    for (unsigned side = 0; side < 2; ++side) {
        InitShape(&cheeks[side], app->settings.colors[COLOR_CHEEKS]);
        InitShape(&brows[side], app->settings.colors[COLOR_EXPRESSION]);
        InitShape(&eyes[side], app->settings.colors[COLOR_EYES]);
        lv_obj_add_event_cb(eyes[side].object, DrawEye, LV_EVENT_DRAW_MAIN_END, (void *)(uintptr_t)side);
        InitShape(&pupils[side], INK);
        InitShape(&glints[side], app->settings.colors[COLOR_EYES]);
    }
    InitShape(&mouth, app->settings.colors[COLOR_EXPRESSION]);
    InitShape(&mouth_cover, BACKGROUND);
    InitShape(&tongue, app->settings.colors[COLOR_CHEEKS]);
    charge_icon = lv_obj_create(pages[FACE].root);
    lv_obj_remove_style_all(charge_icon);
    lv_obj_set_pos(charge_icon, 137, CHARGE_TOP_PX + 6);
    lv_obj_set_size(charge_icon, 28, 14);
    lv_obj_set_style_radius(charge_icon, 3, 0);
    lv_obj_set_style_border_width(charge_icon, 1, 0);
    lv_obj_set_style_border_color(charge_icon, lv_color_hex(MINT), 0);
    lv_obj_clear_flag(charge_icon, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    charge_fill = lv_obj_create(charge_icon);
    lv_obj_remove_style_all(charge_fill);
    lv_obj_set_pos(charge_fill, 2, 2);
    lv_obj_set_size(charge_fill, 0, 8);
    lv_obj_set_style_bg_color(charge_fill, lv_color_hex(MINT), 0);
    lv_obj_set_style_bg_opa(charge_fill, LV_OPA_COVER, 0);
    face_charge.object = Label(pages[FACE].root, CHARGE_TOP_PX + 13, 66, "");
    lv_obj_set_x(face_charge.object, 22);
    lv_obj_add_flag(charge_icon, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(face_charge.object, LV_OBJ_FLAG_HIDDEN);

    menu_hint = Label(pages[FACE].root, 284, 252, "Влево - игры\nВправо - меню");
    hint_until_ms = App_Now() + 4000;
    startup_profile_until_ms = hint_until_ms;
    profile = true;
    Performance_Enable(profile);
    lv_scr_load(pages[FACE].root);
    DrawFace();
}

/* Попадание проверяется по текущим видимым границам каждого глаза */
static EyeHit_t EyeAt(int x, int y)
{
    for (unsigned side = 0; side < 2; ++side) {
        const Shape_t *shape = &eyes[side];
        int rx = shape->w / 2, ry = shape->h / 2;
        if (rx < 1 || ry < 1)
            continue;
        int dx = x - shape->x - rx, dy = y - shape->y - ry;
        if (abs(dx) > rx || abs(dy) > ry)
            continue;
        if (dx * dx * ry * ry + dy * dy * rx * rx <= rx * rx * ry * ry)
            return side ? EYE_RIGHT : EYE_LEFT;
    }
    return EYE_OUTSIDE;
}

/* Одно начало мимики и один звук на смену жеста */
static void TouchExpression(PetMood_t mood, Sound_t sound, bool down)
{
    App_Contact(app, mood, sound);
    if (app->pet.mood == mood)
        app->pet.touch_expression = down ? PET_TOUCH_HELD : PET_TOUCH_BRIEF;
}

/* Владельцем всего контакта остается экран первого касания */
void Ui_Touch(bool down, int x, int y)
{
    if (screen_loading || target != page)
        return;
    bool face = page == FACE;
    int64_t now = App_Now();
    bool started = !touch.down && !touch.blocked && down;
    bool released = touch.down && !down;
    EyeHit_t eye = face && down && !touch.down ? EyeAt(x, y) : EYE_OUTSIDE;
    TouchAction_t action = Gesture_Sample(&touch, face, down, x, y, eye, now);
    if (page == PACE_METER) {
        if (started) {
            lv_area_t cancel;
            lv_obj_get_coords(lv_obj_get_parent(pages[PACE_METER].action.object), &cancel);
            measuring = x < cancel.x1 || x > cancel.x2 || y < cancel.y1 || y > cancel.y2;
            short_sample = false;
        }
        if (released && measuring) {
            measuring = false;
            uint16_t speed = Gesture_MeasuredSpeed(&touch);
            if (speed) {
                App_SetPace(app, (PaceSample_t)(setting_field - SET_COUNT), speed);
                target = SETTINGS;
            }
            else
                short_sample = true;
        }
        return;
    }
    if (face && (released || action == TOUCH_TRACK))
        Pet_Release(&app->pet, now, action == TOUCH_TRACK || now - touch.start_ms >= TOUCH_SETTLE_MS);
    if (page == GAME_PLAY) {
        if (started)
            RoundTouch(x, y, now);
        return;
    }
    if (page == GAME_LIST) {
        if (action == TOUCH_SWIPE_RIGHT)
            target = FACE;
        else
            ListTouch(started, released, x, y);
        return;
    }
    if (face && (action == TOUCH_SWIPE_LEFT || action == TOUCH_SWIPE_RIGHT)) {
        target = action == TOUCH_SWIPE_LEFT ? GAME_LIST : MENU;
        app->pet.tracking = false;
        return;
    }
    if (!face && page != PALETTE && action == TOUCH_SWIPE_LEFT) {
        target = FACE;
        return;
    }
    if (!face)
        return;
    app->pet.tracking = touch.down;
    if (touch.down) {
        app->pet.gaze_x = (x - 180) / 9;
        app->pet.gaze_y = (y - 157) / 10;
        app->pet.contact_ms = now;
    }
    switch (action) {
    case TOUCH_TAP_BURST:
        if (app->pet.mood != PET_GIGGLE)
            TouchExpression(PET_GIGGLE, SOUND_JOY, false);
        break;
    case TOUCH_CIRCLE: TouchExpression(PET_DIZZY, SOUND_SURPRISE, down); break;
    case TOUCH_SCRATCH: TouchExpression(PET_GIGGLE, SOUND_JOY, down); break;
    case TOUCH_STROKE: TouchExpression(PET_LOVE, SOUND_STROKE, down); break;
    case TOUCH_HOLD: TouchExpression(PET_SHY, SOUND_STROKE, down); break;
    case TOUCH_DOUBLE: TouchExpression(PET_SURPRISED, SOUND_SURPRISE, false); break;
    case TOUCH_WINK_LEFT:
    case TOUCH_WINK_RIGHT:
        wink_side = action == TOUCH_WINK_RIGHT;
        TouchExpression(PET_WINK, SOUND_JOY, false);
        break;
    case TOUCH_TAP: TouchExpression(PET_CURIOUS, SOUND_JOY, false); break;
    default: break;
    }
}

/* Измененные значения служебного экрана используют постоянные строки */
static void Refresh(View_t *view)
{
    static const char *const weekdays[] = { "Воскресенье", "Понедельник", "Вторник", "Среда",
        "Четверг", "Пятница", "Суббота" };
    static const char *const fields[] = { "Год", "Месяц", "День", "Часы", "Минуты" };
    static const char *const settings[SET_COUNT] = { [SET_LIGHT] = "Яркость", [SET_VOLUME] = "Громкость",
        [SET_SOUNDS] = "Звуки питомца", [SET_SENSE] = "Чувствительность", [SET_SLEEP] = "Сон через",
        [SET_EMPTY_MV] = "Батарея 0%", [SET_FULL_MV] = "Батарея 100%", [SET_MIC_FLIP] = "Стороны звука" };
    struct tm *date = &app->sensors.date;
    unsigned seconds = (app->left_ms + 999) / 1000;
    char battery_text[48];
    if (app->sensors.battery.mode == BAT_CONNECTED)
        snprintf(battery_text, sizeof(battery_text), "Батарея %d%%", app->sensors.battery.percent);
    else if (app->sensors.battery.mode == BAT_USB_ONLY)
        strlcpy(battery_text, "USB, BAT выкл", sizeof(battery_text));
    else
        strlcpy(battery_text, "BAT неизвестно", sizeof(battery_text));

    switch (page) {
    case MENU:
        Text(&view->detail, "%s", battery_text);
        break;
    case PACE_METER:
        Text(&view->value, "%s", pace_names[setting_field - SET_COUNT]);
        Text(&view->detail, "%s", measuring ? "Идет замер" : short_sample ? "Слишком короткий след" : "Проведите пальцем");
        break;
    case SOUND_LOCATOR:
        RefreshLocator(view);
        break;
    case CLOCK:
        if (app->sensors.clock_valid) {
            Text(&view->value, "%02d:%02d:%02d", date->tm_hour, date->tm_min, date->tm_sec);
            Text(&view->detail, "%02d.%02d.%04d\n%s", date->tm_mday, date->tm_mon + 1,
                date->tm_year + 1900, weekdays[date->tm_wday]);
        }
        else {
            Text(&view->value, "Время неизвестно");
            Text(&view->detail, "Нужны дата и время");
        }
        if (setting_clock && app->sensors.clock_result < 0)
            Text(&view->detail, "Ошибка записи RTC");
        break;
    case EDITOR:
        Text(&view->value, "%02d.%02d.%04d  %02d:%02d", editor.tm_mday, editor.tm_mon + 1,
            editor.tm_year + 1900, editor.tm_hour, editor.tm_min);
        Text(&view->detail, "%s", fields[date_field]);
        break;
    case TIMER:
        Text(&view->value, "%02u:%02u", seconds / 60, seconds % 60);
        Text(&view->detail, app->finished ? "Время вышло" : "Длительность %u мин", app->duration_min);
        Text(&view->action, "%s", app->running ? "Пауза" : "Старт");
        break;
    case PLAYER:
        Text(&view->value, "%s", app->audio.title);
        Text(&view->detail, "%s  %u%%", app->audio.error ? "Ошибка" : !app->audio.ready ? "Нет звука" :
            app->audio.mode == AUDIO_MUSIC ? "Играет" : "Готово", app->settings.values[SET_VOLUME]);
        Text(&view->action, "%s", app->audio.mode == AUDIO_MUSIC ? "Стоп" : "Пуск");
        break;
    case RECORDER:
        Text(&view->value, "%s  %u:%02u", app->audio.mode == AUDIO_RECORD ? "Запись" :
            app->audio.mode == AUDIO_REPLAY ? "Прослушка" : "Диктофон",
            app->audio.recorded_ms / 60000, app->audio.recorded_ms / 1000 % 60);
        Text(&view->detail, "%s\nУровень %u%%", app->audio.error ? "Ошибка записи или чтения" :
            !app->audio.ready ? "Звук недоступен" : app->audio.card ? "Карта SD" : "Память до 30 с",
            app->audio.level);
        Text(&view->action, "%s", app->audio.mode == AUDIO_RECORD ? "Стоп" : "Запись");
        break;
    case SETTINGS:
        if (setting_field >= SET_COUNT) {
            unsigned sample = setting_field - SET_COUNT;
            unsigned speed = app->settings.pace[sample];
            lv_obj_add_flag(setting_minus, LV_OBJ_FLAG_HIDDEN);
            lv_obj_add_flag(setting_plus, LV_OBJ_FLAG_HIDDEN);
            lv_obj_clear_flag(measure_button, LV_OBJ_FLAG_HIDDEN);
            Text(&view->value, "%s", pace_names[sample]);
            if (speed)
                Text(&view->detail, "%u пикс/с", speed);
            else
                Text(&view->detail, "Нет замера");
            static const unsigned threshold[PACE_COUNT] = { [PACE_FOLLOW] = TRACK_PX_PER_S,
                [PACE_STROKE] = STROKE_PX_PER_S, [PACE_TICKLE] = SCRATCH_PX_PER_S };
            if (app->sensors.storage_error)
                Text(&view->action, "Ошибка памяти NVS");
            else
                Text(&view->action, sample == PACE_FOLLOW ? "Ориентир %u пикс/с" : "Вход от %u пикс/с", threshold[sample]);
            break;
        }
        lv_obj_clear_flag(setting_minus, LV_OBJ_FLAG_HIDDEN);
        lv_obj_clear_flag(setting_plus, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(measure_button, LV_OBJ_FLAG_HIDDEN);
        Text(&view->value, "%s", settings[setting_field]);
        if (setting_field == SET_EMPTY_MV || setting_field == SET_FULL_MV) {
            unsigned mv = app->settings.values[setting_field];
            Text(&view->detail, "%u,%02u В", mv / 1000, mv % 1000 / 10);
        }
        else if (setting_field == SET_MIC_FLIP)
            Text(&view->detail, "%s", app->settings.values[SET_MIC_FLIP] ? "Зеркально" : "Обычно");
        else if (setting_field == SET_SOUNDS)
            Text(&view->detail, "%s", app->settings.values[SET_SOUNDS] ? "Включены" : "Выключены");
        else
            Text(&view->detail, "%u %s", app->settings.values[setting_field], setting_field == SET_SLEEP ? "мин" : "%");
        if (app->sensors.storage_error)
            Text(&view->action, "Ошибка памяти NVS");
        else if ((setting_field == SET_EMPTY_MV || setting_field == SET_FULL_MV) && app->sensors.battery_mv >= 0)
            Text(&view->action, "BAT %.2f В", app->sensors.battery_mv / 1000.0);
        else
            Text(&view->action, "");
        break;
    case DIAGNOSTICS: {
        char voltage[16] = "---", temperature[16] = "---";
        if (app->sensors.battery_mv >= 0)
            snprintf(voltage, sizeof(voltage), "%.2f", app->sensors.battery_mv / 1000.0);
        if (isfinite(app->sensors.chip_c))
            snprintf(temperature, sizeof(temperature), "%.1f", app->sensors.chip_c);
        Text(&view->value, "%s", battery_text);
        Text(&view->detail, "BAT %s В   Чип %s C\nSD %s   ПО %s\nSRAM %u КБ   DMA %u КБ\nPSRAM %u КБ",
            voltage, temperature,
            app->audio.card ? "есть" : "нет", esp_app_get_description()->version,
            (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) / 1024,
            (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA) / 1024,
            (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024);
        Text(&view->action, "Замеры %s", profile ? "вкл" : "выкл");
        break;
    }
    default: break;
    }
}

/* Анимация лица использует время, статические страницы обновляют только текст */
void Ui_Update(void)
{
    int64_t now = App_Now();
    if (startup_profile_until_ms && now >= startup_profile_until_ms) {
        startup_profile_until_ms = 0;
        profile = false;
        Performance_Enable(profile);
    }

    static bool was_finished;
    if (app->finished && !was_finished)
        target = FACE;
    was_finished = app->finished;
    if (target != page) {
        if (page == PALETTE)
            SavePalette();
        screen_loading = true;
        Gesture_Reset(&touch, true);
        Pet_Release(&app->pet, now, true);
        lv_scr_load_anim_t transition = LV_SCR_LOAD_ANIM_FADE_ON;
        if ((page == FACE && target == MENU) || (page == GAME_LIST && target == FACE))
            transition = LV_SCR_LOAD_ANIM_MOVE_RIGHT;
        else if (target == FACE || (page == FACE && target == GAME_LIST))
            transition = LV_SCR_LOAD_ANIM_MOVE_LEFT;
        bool discard = page == GAME_LIST || page == GAME_PLAY;
        if (discard)
            pages[page].root = NULL;
        page = target;
        if (!pages[page].root) {
            pages[page] = (View_t){0};
            Build(page);
        }
        if (page == PALETTE) {
            memcpy(draft_colors, app->settings.colors, sizeof(draft_colors));
            ShowPalette();
        }
        if (page == GAME_PLAY) {
            Game_Start(&round_state, selected_game, now);
            PaintRound();
        }
        if (page == PACE_METER) {
            measuring = false;
            short_sample = false;
        }
        if (page == EDITOR) {
            editor = app->sensors.clock_valid ? app->sensors.date :
                (struct tm){ .tm_year = 126, .tm_mon = 0, .tm_mday = 1 };
            date_field = DATE_YEAR;
        }
        lv_scr_load_anim(pages[page].root, transition, 170, 0, discard);
        next_frame = 0;
    }
    if (page == GAME_PLAY && !screen_loading && Game_Tick(&round_state, now))
        PaintRound();
    if (now < next_frame)
        return;
    if (page == FACE)
        DrawFace();
    else
        Refresh(&pages[page]);
    next_frame = now + (page == FACE ? 16 : 80);
}
