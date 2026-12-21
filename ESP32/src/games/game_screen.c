#include "game_screen.h"
#include "games.h"
#include "ui/widgets.h"
#include "ui/motion.h"

#include <stdlib.h>

static Label_t round_title, round_detail;
static GameKind_t selected_game;
static GameRound_t round_state;
static lv_obj_t *game_strip, *game_cards[GAME_COUNT]; // Карточки по GameKind_t
static lv_obj_t *game_keys[MEMORY_KEYS];              // Клавиши по номеру ответа
static Label_t key_text[MEMORY_KEYS];                 // Подпись по номеру клавиши
static lv_obj_t *lights_progress;
static int strip_origin_y;
/* Размеры в пикселях. По вертикали у края экрана видны 42 пикселя соседнего круга */
enum { LIST_SIZE = 360, CARD_DIAMETER = 276, CARD_STEP = CARD_DIAMETER + 6,
    STRIP_CENTER = (LIST_SIZE - CARD_DIAMETER) / 2,
    LIGHT_DOT_SIZE = 8, LIGHT_DOT_STEP = 18 };
static const char *const game_titles[GAME_COUNT] = { "Огоньки", "Сигнал", "Эхо" };
static const char *const game_hints[GAME_COUNT] = { "Поймай пять огоньков", "Дождись сигнала", "Повтори вспышки" };

/* Геометрия игровой карточки или клавиши задает и видимую область, и область касания */
static lv_obj_t *GameBox(lv_obj_t *parent, int x, int y, int width, int height, int radius, UiTone_t tone)
{
    lv_obj_t *box = lv_obj_create(parent);
    lv_obj_remove_style_all(box);
    lv_obj_clear_flag(box, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(box, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_ADV_HITTEST);
    lv_obj_set_size(box, width, height);
    lv_obj_set_pos(box, x, y);
    lv_obj_set_style_radius(box, radius, 0);
    Ui_ThemeStyle(box, tone, LV_PART_MAIN);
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
    for (unsigned i = 0; i < GAME_COUNT; ++i) {
        if (i == (unsigned)selected_game)
            lv_obj_add_state(game_cards[i], LV_STATE_CHECKED);
        else
            lv_obj_clear_state(game_cards[i], LV_STATE_CHECKED);
    }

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
    lv_anim_set_path_cb(&slide, lv_anim_path_ease_in_out);
    lv_anim_set_time(&slide, UI_MOTION_PAGE_MS);
    lv_anim_start(&slide);
}

void GameList_Build(lv_obj_t *root)
{
    game_strip = GameBox(root, STRIP_CENTER, 0, CARD_DIAMETER,
        (GAME_COUNT - 1) * CARD_STEP + CARD_DIAMETER, 0, UI_TONE_SCREEN);
    for (unsigned i = 0; i < GAME_COUNT; ++i) {
        game_cards[i] = GameBox(game_strip, 0, i * CARD_STEP, CARD_DIAMETER, CARD_DIAMETER, LV_RADIUS_CIRCLE, UI_TONE_CARD);
        lv_obj_set_style_border_width(game_cards[i], 3, LV_STATE_CHECKED);
        lv_obj_set_style_border_width(game_cards[i], 3, LV_STATE_CHECKED);
        Ui_ThemeStyle(Ui_Label(game_cards[i], CARD_DIAMETER / 2 - 18, 252, game_titles[i]),
            UI_TONE_TEXT, LV_PART_MAIN);
        lv_obj_t *hint = Ui_Label(game_cards[i], CARD_DIAMETER / 2 + 18, 252, game_hints[i]);
        Ui_ThemeStyle(hint, UI_TONE_MUTED, LV_PART_MAIN);
    }
    SelectGame(selected_game, false);
}

static bool GameHit(lv_obj_t *object, int x, int y)
{
    lv_point_t point = { .x = x, .y = y };
    return !lv_obj_has_flag(object, LV_OBJ_FLAG_HIDDEN) && lv_obj_hit_test(object, &point);
}

/* Покой до касания, вертикальный сдвиг за пальцем и один шаг после отпускания */
bool GameList_Touch(const TouchGesture_t *touch, bool started, bool released, int x, int y)
{
    if (started) {
        lv_anim_del(game_strip, StripPosition);
        strip_origin_y = lv_obj_get_y(game_strip);
    }
    int dy = y - touch->origin_y, dx = x - touch->origin_x;
    if (touch->down && abs(dy) > 10 && abs(dy) > abs(dx)) {
        int position = strip_origin_y + dy;
        position = LV_CLAMP(STRIP_CENTER - (GAME_COUNT - 1) * CARD_STEP, position, STRIP_CENTER);
        lv_obj_set_y(game_strip, position);
    }
    if (!released)
        return false;

    int selected = selected_game;
    if (abs(dy) >= 38 && abs(dy) > abs(dx))
        selected += dy < 0 ? 1 : -1;
    else if (!touch->skip_click) {
        for (int i = 0; i < GAME_COUNT; ++i) {
            lv_area_t bounds;
            lv_obj_get_coords(game_cards[i], &bounds);
            int radius = CARD_DIAMETER / 2;
            int dx_card = x - (bounds.x1 + radius), dy_card = y - (bounds.y1 + radius);
            if (dx_card * dx_card + dy_card * dy_card < radius * radius) {
                if (i == selected)
                    return true;
                selected = i;
                break;
            }
        }
    }
    SelectGame(selected, true);
    return false;
}

/* Заполненные точки показывают число собранных огоньков. */
static void DrawLightsProgress(lv_event_t *event)
{
    lv_area_t box;
    lv_obj_get_coords(lv_event_get_target(event), &box);
    lv_draw_rect_dsc_t dot;
    lv_draw_rect_dsc_init(&dot);
    dot.radius = LV_RADIUS_CIRCLE;
    for (unsigned index = 0; index < LIGHT_COUNT; ++index) {
        int x = box.x1 + (int)index * LIGHT_DOT_STEP;
        lv_area_t area = {x, box.y1, x + LIGHT_DOT_SIZE - 1, box.y2};
        dot.bg_color = Ui_ThemeTone(index < round_state.hits ? UI_TONE_ACCENT : UI_TONE_LINE);
        lv_draw_rect(lv_event_get_draw_ctx(event), &dot, &area);
    }
}

void GameScreen_Build(lv_obj_t *root)
{
    round_title.text[0] = 0;
    round_detail.text[0] = 0;
    round_title.object = Ui_Label(root, 48, 188, "");
    round_detail.object = Ui_Label(root, 94, 250, "");
    Ui_ThemeStyle(round_title.object, UI_TONE_MUTED, LV_PART_MAIN);
    Ui_ThemeStyle(round_detail.object, UI_TONE_TEXT, LV_PART_MAIN);
    lights_progress = lv_obj_create(root);
    lv_obj_remove_style_all(lights_progress);
    lv_obj_clear_flag(lights_progress, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(lights_progress, (LIGHT_COUNT - 1) * LIGHT_DOT_STEP + LIGHT_DOT_SIZE, LIGHT_DOT_SIZE);
    lv_obj_align(lights_progress, LV_ALIGN_TOP_MID, 0, 90);
    lv_obj_add_event_cb(lights_progress, DrawLightsProgress, LV_EVENT_DRAW_MAIN, NULL);
    for (unsigned i = 0; i < MEMORY_KEYS; ++i) {
        game_keys[i] = GameBox(root, 0, 0, 66, 66, 33, UI_TONE_CARD);
        Ui_ThemeStyle(game_keys[i], UI_TONE_ACCENT, LV_STATE_USER_1);
        Ui_ThemeStyle(game_keys[i], UI_TONE_ACTIVE, LV_STATE_USER_2);
        key_text[i].object = Ui_Label(game_keys[i], 33, 64, "");
        key_text[i].text[0] = 0;
    }
}

/* Содержимое площадки меняется на границах игровых состояний */
static void PaintRound(void)
{
    GameRound_t *round = &round_state;
    bool ended = round->phase == ROUND_LOST || round->phase == ROUND_WON;
    if (!ended && round->kind == GAME_LIGHTS) {
        lv_obj_clear_flag(lights_progress, LV_OBJ_FLAG_HIDDEN);
        lv_obj_invalidate(lights_progress);
    }
    else
        lv_obj_add_flag(lights_progress, LV_OBJ_FLAG_HIDDEN);
    Ui_Text(&round_title, "%s", game_titles[round->kind]);
    if (ended) {
        if (round->phase == ROUND_LOST)
            Ui_Text(&round_detail, "%s", round->kind == GAME_SIGNAL ? "Рановато!" : "Другая клавиша");
        else if (round->kind == GAME_LIGHTS)
            Ui_Text(&round_detail, "Пять за %lld,%02lld с", (long long)(round->result_ms / 1000), (long long)(round->result_ms / 10 % 100));
        else if (round->kind == GAME_SIGNAL)
            Ui_Text(&round_detail, "Реакция %lld мс", (long long)round->result_ms);
        else
            Ui_Text(&round_detail, "Все пять верно!");
    }
    else if (round->kind != GAME_MEMORY)
        Ui_Text(&round_detail, "");
    else
        Ui_Text(&round_detail, round->phase == ROUND_INPUT ? "Твой ход %u / %u" : "Запомни %u / %u",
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
        /* Готовность и вспышка выделяются акцентом, ожидание отдельным тоном. */
        lv_state_t key_state = LV_STATE_DEFAULT;
        if (ended)
            Ui_Text(&key_text[i], "Еще раз");
        else if (round->kind == GAME_LIGHTS) {
            x = centers[round->light][0];
            y = centers[round->light][1];
            size = 54;
            key_state = LV_STATE_USER_1;
            Ui_Text(&key_text[i], "");
        }
        else if (round->kind == GAME_SIGNAL) {
            key_state = round->phase == ROUND_WAIT ? LV_STATE_USER_2 : LV_STATE_USER_1;
            Ui_Text(&key_text[i], "%s", round->phase == ROUND_WAIT ? "Жди" : "Жми!");
        }
        else {
            x = 98 + 82 * (int)i;
            size = 68;
            if (round->phase == ROUND_FLASH && round->sequence[round->shown] == i)
                key_state = LV_STATE_USER_1;
            Ui_Text(&key_text[i], "%u", i + 1);
        }
        lv_obj_clear_flag(key, LV_OBJ_FLAG_HIDDEN);
        lv_obj_set_size(key, size, size);
        lv_obj_set_pos(key, x - size / 2, y - size / 2);
        lv_obj_set_style_radius(key, size / 2, 0);
        lv_obj_clear_state(key, (LV_STATE_USER_1 | LV_STATE_USER_2) & ~key_state);
        lv_obj_add_state(key, key_state);
        lv_obj_set_width(key_text[i].object, size);
        lv_obj_center(key_text[i].object);
    }
}

/* Одна игровая команда на начало контакта, включая фальстарт до сигнала */
void GameScreen_Touch(int x, int y, int64_t now)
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


void GameScreen_Start(int64_t now_ms)
{
    Game_Start(&round_state, selected_game, now_ms);
    PaintRound();
}

void GameScreen_Ready(int64_t now_ms)
{
    if (round_state.kind == GAME_LIGHTS)
        round_state.start_ms = now_ms;
}

void GameScreen_Update(int64_t now_ms)
{
    if (Game_Tick(&round_state, now_ms))
        PaintRound();
}
