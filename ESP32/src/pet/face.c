#include "face.h"
#include "ui/widgets.h"

#include <math.h>
#include <stdlib.h>

typedef struct {
    lv_obj_t *object;       // Элемент лица
    int x, y, w, h;         // Последняя геометрия, пиксели
} Shape_t;

static App_t *app;
static lv_obj_t *face_root;
static int64_t hint_until_ms;
static Shape_t tongue;
static Shape_t eyes[2], pupils[2], glints[2], cheeks[2], brows[2], mouth, mouth_cover;
static Face_t pose;
static unsigned wink_side;
static Label_t face_charge;
static lv_obj_t *menu_hints[2]; // Левая подсказка утилит и правая подсказка игр
static lv_opa_t hint_opacity;
static int hint_inset;
enum { CHARGE_TOP_PX = 10, HINT_LIFETIME_MS = 3000, HINT_ENTER_MS = 240, HINT_FADE_MS = 2200,
    HINT_INITIAL_OPACITY = LV_OPA_80, HINT_INITIAL_INSET = 24, HINT_FINAL_INSET = 30,
    HINT_WIDTH = 60, HINT_HEIGHT = 184, HINT_CENTER_Y = 180, HINT_ARC_RADIUS = 154, HINT_ARC_REACH = 56 };
static lv_obj_t *charge_icon, *charge_fill;
static int visible_charge = -1;

/* Создает цветные детали лица только при запуске */
static void InitShape(Shape_t *shape, unsigned color)
{
    shape->object = lv_obj_create(face_root);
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
    Ui_Text(&face_charge, "%d%%", percent);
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

static void HintShape(lv_draw_ctx_t *context, lv_area_t box, int radius, lv_color_t color)
{
    lv_draw_rect_dsc_t fill;
    lv_draw_rect_dsc_init(&fill);
    fill.bg_color = color;
    fill.bg_opa = LV_OPA_COVER;
    fill.radius = radius;
    lv_draw_rect(context, &fill, &box);
}

static void HintGear(lv_draw_ctx_t *context, lv_point_t center, lv_color_t color)
{
    int x = center.x, y = center.y;
    for (int angle = 0; angle < 360; angle += 45) {
        int tooth_x = x + lv_trigo_cos(angle) * 17 / LV_TRIGO_SIN_MAX;
        int tooth_y = y + lv_trigo_sin(angle) * 17 / LV_TRIGO_SIN_MAX;
        lv_area_t tooth = {tooth_x - 4, tooth_y - 4, tooth_x + 4, tooth_y + 4};
        HintShape(context, tooth, 2, color);
    }
    lv_area_t body = {x - 16, y - 16, x + 16, y + 16};
    lv_area_t hub = {x - 7, y - 7, x + 7, y + 7};
    HintShape(context, body, LV_RADIUS_CIRCLE, color);
    HintShape(context, hub, LV_RADIUS_CIRCLE, lv_color_hex(Settings_Color(&app->settings, COLOR_BACKGROUND)));
}

static void HintGamepad(lv_draw_ctx_t *context, lv_point_t center, lv_color_t color)
{
    int x = center.x, y = center.y;
    lv_color_t cut = lv_color_hex(Settings_Color(&app->settings, COLOR_BACKGROUND));
    lv_area_t body = {x - 21, y - 14, x + 21, y + 14};
    lv_area_t grip_gap = {x - 9, y + 9, x + 9, y + 19};
    lv_area_t pad_horizontal = {x - 15, y - 2, x - 5, y + 2};
    lv_area_t pad_vertical = {x - 12, y - 5, x - 8, y + 5};
    lv_area_t button_up = {x + 9, y - 6, x + 14, y - 1};
    lv_area_t button_down = {x + 4, y, x + 9, y + 5};
    HintShape(context, body, 11, color);
    HintShape(context, grip_gap, 5, cut);
    HintShape(context, pad_horizontal, 2, cut);
    HintShape(context, pad_vertical, 2, cut);
    HintShape(context, button_up, LV_RADIUS_CIRCLE, cut);
    HintShape(context, button_down, LV_RADIUS_CIRCLE, cut);
}

/* Каждый изгиб и значок перерисовываются в своей полосе у края. */
static void DrawMenuHint(lv_event_t *event)
{
    lv_area_t box;
    lv_obj_get_coords(lv_event_get_target(event), &box);
    lv_draw_ctx_t *context = lv_event_get_draw_ctx(event);
    bool games = lv_event_get_user_data(event) != NULL;
    int edge = games ? box.x2 : box.x1, direction = games ? -1 : 1;
    int center_y = box.y1 + HINT_HEIGHT / 2;
    lv_color_t background = lv_color_hex(Settings_Color(&app->settings, COLOR_BACKGROUND));
    lv_color_t color = lv_color_brightness(background) > 145 ? lv_color_hex(INK) : lv_color_hex(games ? 0xffba70 : MINT);
    lv_draw_arc_dsc_t divider;
    lv_draw_arc_dsc_init(&divider);
    divider.color = color;
    divider.width = 2;
    divider.rounded = true;
    divider.opa = hint_opacity * 3 / 5;
    lv_point_t divider_center = {edge + direction * (HINT_ARC_REACH - HINT_ARC_RADIUS), center_y};
    lv_draw_arc(context, &divider, &divider_center, HINT_ARC_RADIUS, games ? 145 : 325, games ? 215 : 35);

    lv_point_t center = {edge + direction * hint_inset, center_y};
    /* Один цвет заливки исключает швы на стыках деталей при затухании. */
    color = lv_color_mix(color, background, hint_opacity);
    if (games)
        HintGamepad(context, center, color);
    else
        HintGear(context, center, color);
}

static void FadeMenuHints(int64_t now_ms)
{
    if (!hint_until_ms)
        return;
    int64_t remaining = hint_until_ms - now_ms;
    lv_opa_t opacity = LV_OPA_COVER;
    int inset = HINT_FINAL_INSET;
    if (remaining > HINT_LIFETIME_MS - HINT_ENTER_MS) {
        int entrance_left = (int)(remaining - (HINT_LIFETIME_MS - HINT_ENTER_MS));
        int fraction = entrance_left * entrance_left;
        int scale = HINT_ENTER_MS * HINT_ENTER_MS;
        inset -= (HINT_FINAL_INSET - HINT_INITIAL_INSET) * fraction / scale;
        opacity -= (LV_OPA_COVER - HINT_INITIAL_OPACITY) * fraction / scale;
    }
    else if (remaining < HINT_FADE_MS)
        opacity = remaining > 0 ? remaining * LV_OPA_COVER / HINT_FADE_MS : LV_OPA_TRANSP;

    if (opacity == hint_opacity && inset == hint_inset)
        return;

    hint_opacity = opacity;
    hint_inset = inset;
    for (unsigned side = 0; side < 2; ++side) {
        if (opacity)
            lv_obj_invalidate(menu_hints[side]);
        else
            lv_obj_add_flag(menu_hints[side], LV_OBJ_FLAG_HIDDEN);
    }
    if (!opacity)
        hint_until_ms = 0;
}

/* Согласованная поза управляет геометрией глаз, бликов, щек и рта */
void Face_Draw(void)
{
    int64_t now_ms = App_Now();
    ChargeIndicator();
    FadeMenuHints(now_ms);
    Pet_Animate(&app->pet, &pose, now_ms, app->audio.level);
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
void Face_Build(lv_obj_t *root, App_t *device)
{
    app = device;
    face_root = root;
    uint32_t background = Settings_Color(&app->settings, COLOR_BACKGROUND);
    lv_obj_set_style_bg_color(face_root, lv_color_hex(background), LV_PART_MAIN);
    for (unsigned side = 0; side < 2; ++side) {
        InitShape(&cheeks[side], app->settings.colors[COLOR_CHEEKS]);
        InitShape(&brows[side], Settings_Color(&app->settings, COLOR_BROWS));
        InitShape(&eyes[side], app->settings.colors[COLOR_EYES]);
        lv_obj_add_event_cb(eyes[side].object, DrawEye, LV_EVENT_DRAW_MAIN_END, (void *)(uintptr_t)side);
        InitShape(&pupils[side], INK);
        InitShape(&glints[side], app->settings.colors[COLOR_EYES]);
    }
    InitShape(&mouth, app->settings.colors[COLOR_EXPRESSION]);
    InitShape(&mouth_cover, background);
    InitShape(&tongue, app->settings.colors[COLOR_CHEEKS]);
    charge_icon = lv_obj_create(face_root);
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
    face_charge.object = Ui_Label(face_root, CHARGE_TOP_PX + 13, 66, "");
    lv_obj_set_x(face_charge.object, 22);
    lv_obj_add_flag(charge_icon, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(face_charge.object, LV_OBJ_FLAG_HIDDEN);

    for (unsigned side = 0; side < 2; ++side) {
        lv_obj_t *hint = lv_obj_create(face_root);
        lv_obj_remove_style_all(hint);
        lv_obj_set_size(hint, HINT_WIDTH, HINT_HEIGHT);
        lv_obj_set_pos(hint, side ? 360 - HINT_WIDTH : 0, HINT_CENTER_Y - HINT_HEIGHT / 2);
        lv_obj_clear_flag(hint, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_add_event_cb(hint, DrawMenuHint, LV_EVENT_DRAW_MAIN_END, (void *)(uintptr_t)side);
        menu_hints[side] = hint;
    }
    hint_opacity = HINT_INITIAL_OPACITY;
    hint_inset = HINT_INITIAL_INSET;
    hint_until_ms = App_Now() + HINT_LIFETIME_MS;
    Face_Palette();
}

/* Попадание проверяется по текущим видимым границам каждого глаза */
EyeHit_t Face_EyeAt(int x, int y)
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

void Face_Wink(bool right)
{
    wink_side = right;
}

void Face_Palette(void)
{
    lv_color_t background = lv_color_hex(Settings_Color(&app->settings, COLOR_BACKGROUND));
    lv_obj_set_style_bg_color(face_root, background, LV_PART_MAIN);
    lv_obj_set_style_bg_color(mouth_cover.object, background, LV_PART_MAIN);
    lv_color_t charge = lv_color_hex(lv_color_brightness(background) > 145 ? INK : MINT);
    lv_obj_set_style_border_color(charge_icon, charge, LV_PART_MAIN);
    lv_obj_set_style_bg_color(charge_fill, charge, LV_PART_MAIN);
    lv_obj_set_style_text_color(face_charge.object, charge, LV_PART_MAIN);
    for (unsigned side = 0; side < 2; ++side) {
        lv_obj_set_style_bg_color(eyes[side].object, lv_color_hex(app->settings.colors[COLOR_EYES]), 0);
        lv_obj_set_style_bg_color(glints[side].object, lv_color_hex(app->settings.colors[COLOR_EYES]), 0);
        lv_obj_set_style_bg_color(brows[side].object, lv_color_hex(Settings_Color(&app->settings, COLOR_BROWS)), 0);
        lv_obj_set_style_bg_color(cheeks[side].object, lv_color_hex(app->settings.colors[COLOR_CHEEKS]), 0);
    }
    lv_obj_set_style_bg_color(mouth.object, lv_color_hex(app->settings.colors[COLOR_EXPRESSION]), 0);
    lv_obj_set_style_bg_color(tongue.object, lv_color_hex(app->settings.colors[COLOR_CHEEKS]), 0);
}
