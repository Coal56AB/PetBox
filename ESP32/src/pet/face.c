#include "face.h"
#include "face_curve.h"
#include "ui/widgets.h"

#include <math.h>
#include <stdlib.h>

typedef struct {
    lv_obj_t *object;       // Элемент лица
    int x, y, w, h;         // Последняя геометрия, пиксели
} Shape_t;

static App_t *app;
static lv_obj_t *face_root;
static lv_color_t face_colors[PET_COLOR_COUNT]; // Видимые цвета по детали лица
static int64_t hint_until_ms;
static Shape_t eyes[2], cheeks[2], brows[2], pupils[2], mouth;
#ifndef PETBOX_FACE_GIFT
static Shape_t glints[2], tongue, mouth_cover;
#endif
static Face_t pose;
static unsigned wink_side;
static PetMood_t drawn_mood; // Выражение в текущем кадре лица
static bool speech_active, speech_wish; // Временная поза речи
static unsigned speech_output; // Уровень отданного в I2S PCM, 0..100
typedef enum { MESSAGE_OPEN, MESSAGE_REPEAT, MESSAGE_STOP, MESSAGE_REPLY, MESSAGE_CONTROL_COUNT } MessageControl_t;
static lv_obj_t *message_controls[MESSAGE_CONTROL_COUNT]; // Кнопки по назначению действия
static void (*message_actions[MESSAGE_CONTROL_COUNT])(void); // Обработчики по назначению действия
static Label_t message_count; // Счетчик непрослушанных сообщений
static Label_t message_error; // Сообщение об ошибке локального воспроизведения
static bool message_wish; // Значок следующего сообщения показывает сердце

void Face_Speech(bool active, bool talking, bool wish, unsigned level)
{
    speech_active = active;
    bool next_wish = active && wish;
    if (speech_wish != next_wish && eyes[0].object) {
        lv_obj_invalidate(eyes[0].object);
        lv_obj_invalidate(eyes[1].object);
    }
    speech_wish = next_wish;
    unsigned next_output = active && talking ? LV_MIN(level, 100) : 0;
    if ((speech_output != 0) != (next_output != 0) && mouth.object)
        lv_obj_invalidate(mouth.object);
    speech_output = next_output;
}
static Label_t face_charge;
static lv_obj_t *menu_hints[2]; // Левая подсказка утилит и правая подсказка игр
static lv_opa_t hint_opacity;
static int hint_inset;
enum { CHARGE_TOP_PX = 10, HINT_LIFETIME_MS = 3000, HINT_ENTER_MS = 240, HINT_FADE_MS = 2200,
    HINT_INITIAL_OPACITY = LV_OPA_80, HINT_INITIAL_INSET = 24, HINT_FINAL_INSET = 30,
    HINT_WIDTH = 60, HINT_HEIGHT = 184, HINT_CENTER_Y = 180, HINT_ARC_RADIUS = 154, HINT_ARC_REACH = 56 };
static lv_obj_t *charge_icon, *charge_fill;
static int visible_charge = -1;
#ifdef PETBOX_FACE_GIFT
static lv_obj_t *welcome_card;

/* Приветствие остается читаемым при любом цвете фона. */
void Face_Welcome(bool visible)
{
    if (!visible) {
        if (welcome_card)
            lv_obj_del(welcome_card);
        welcome_card = NULL;
        return;
    }

    welcome_card = lv_obj_create(face_root);
    lv_obj_remove_style_all(welcome_card);
    lv_obj_clear_flag(welcome_card, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(welcome_card, 150, 60);
    lv_obj_align(welcome_card, LV_ALIGN_BOTTOM_MID, 0, -39);
    lv_obj_set_style_radius(welcome_card, 22, 0);
    Ui_ThemeStyle(welcome_card, UI_TONE_CARD, LV_PART_MAIN);
    lv_obj_set_style_bg_opa(welcome_card, LV_OPA_COVER, 0);
    Ui_Label(welcome_card, 18, 150, "Привет!");
    Ui_Label(welcome_card, 41, 150, "Пропустить");
}
#endif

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
    case PET_GIGGLE: return SQUEEZE_EYE;
    case PET_DANCE: return STAR_EYE;
    default: return OPEN_EYE;
    }
}

#ifdef PETBOX_FACE_GIFT
/* Координаты контуров заданы в процентах прямоугольника. */
static void Gift_Path(lv_event_t *event, const lv_point_t *path, unsigned count,
    bool mirror, lv_color_t color, unsigned stroke, bool fill)
{
    lv_area_t box;
    lv_obj_get_coords(lv_event_get_target(event), &box);
    FaceCurve_Draw(lv_event_get_draw_ctx(event), &box, path, count, color, stroke, fill, mirror);
}

/* Границы ряда используются при отрисовке овала и проверке касания. */
static bool Gift_OvalSpan(const lv_area_t *box, int y, int tilt, bool soft, float *left, float *right)
{
    float rx = lv_area_get_width(box) * 0.46f;
    float ry = lv_area_get_height(box) * 0.48f;
    float cy = (box->y1 + box->y2) * 0.5f;
    float v = (y - cy) / ry;
    if (fabsf(v) >= 1)
        return false;
    float round = sqrtf(1 - v * v);
    float radius = rx * (soft ? round + 0.28f * (sqrtf(round) - round) : round);
    float center = (box->x1 + box->x2) * 0.5f + tilt * v;
    *left = center - radius;
    *right = center + radius;
    return true;
}

/* Краевые пиксели каждого ряда сглаживают эллипс. */
static void Gift_Oval(lv_event_t *event, lv_color_t color, int tilt, bool soft)
{
    lv_area_t box;
    lv_obj_get_coords(lv_event_get_target(event), &box);
    lv_draw_ctx_t *context = lv_event_get_draw_ctx(event);
    int start = LV_MAX(box.y1, context->clip_area->y1);
    int end = LV_MIN(box.y2, context->clip_area->y2);

    lv_draw_rect_dsc_t edge;
    lv_draw_rect_dsc_init(&edge);
    edge.bg_color = color;
    for (int y = start; y <= end; ++y) {
        float left, right;
        if (!Gift_OvalSpan(&box, y, tilt, soft, &left, &right))
            continue;
        int x1 = (int)ceilf(left), x2 = (int)floorf(right);
        if (x1 > x2)
            continue;
        lv_area_t row = {x1, y, x2, y};
        edge.bg_opa = LV_OPA_COVER;
        lv_draw_rect(context, &edge, &row);
        lv_area_t a = {x1 - 1, y, x1 - 1, y};
        lv_area_t b = {x2 + 1, y, x2 + 1, y};
        edge.bg_opa = (lv_opa_t)((x1 - left) * LV_OPA_COVER);
        lv_draw_rect(context, &edge, &a);
        edge.bg_opa = (lv_opa_t)((right - x2) * LV_OPA_COVER);
        lv_draw_rect(context, &edge, &b);
    }
}

/* У открытого глаза мягкий овал, у смеха и подмигивания короткое веко. */
static void Gift_Eye(lv_event_t *event, EyeKind_t kind, unsigned side)
{
    static const lv_point_t laugh[] = {{10,72},{20,55},{30,44},{40,37},{50,35},
        {60,37},{70,44},{80,55},{90,71}};
    static const lv_point_t wink[] = {{10,53},{21,63},{33,69},{45,71},{56,70},
        {68,65},{79,57},{90,49}};
    lv_color_t pink = face_colors[COLOR_EYES];
    if (kind == OPEN_EYE)
        Gift_Oval(event, pink, side ? 2 : -2, true);
    else if (drawn_mood == PET_WINK || drawn_mood == PET_SLEEP)
        Gift_Path(event, wink, sizeof(wink) / sizeof(*wink), side, pink, 8, false);
    else
        Gift_Path(event, laugh, sizeof(laugh) / sizeof(*laugh), side, pink, 9, false);
}

/* Брови и щеки получают независимые цвета палитры. */
static void Gift_Brow(lv_event_t *event)
{
    static const lv_point_t brow[] = {{14,61},{26,51},{38,44},{50,41},{63,42},{75,47},{86,55}};
    unsigned side = (unsigned)(uintptr_t)lv_event_get_user_data(event);
    lv_color_t color = face_colors[COLOR_BROWS];
    Gift_Path(event, brow, sizeof(brow) / sizeof(*brow), side, color, 5, false);
}

static void Gift_Cheek(lv_event_t *event)
{
    lv_color_t color = face_colors[COLOR_CHEEKS];
    Gift_Oval(event, color, 0, false);
}

/* Речь, удивление и зевок открывают рот. */
static bool Gift_OpenMouth(PetMood_t mood)
{
    return mood == PET_TALK || mood == PET_SURPRISED || mood == PET_LOUD || mood == PET_DROWSY || mood == PET_DIZZY;
}

static void Gift_Mouth(lv_event_t *event)
{
    static const lv_point_t smile[] = {{5,22},{17,32},{29,39},{43,42},{57,42},{71,39},{83,32},
        {95,22},{91,44},{82,62},{69,75},{56,82},{44,82},{31,75},{18,62},{9,44}};
    static const lv_point_t calm[] = {{10,25},{17,42},{26,53},{35,58},{43,56},{50,46},
        {57,56},{65,58},{74,53},{83,42},{90,25}};
    lv_color_t pink = face_colors[COLOR_EXPRESSION];
    if (speech_output || Gift_OpenMouth(drawn_mood))
        Gift_Oval(event, pink, 0, false);
    else if (drawn_mood == PET_GIGGLE)
        Gift_Path(event, smile, sizeof(smile) / sizeof(*smile), false, pink, 3, true);
    else
        Gift_Path(event, calm, sizeof(calm) / sizeof(*calm), false, pink, 7, false);
}

/* Выражения используют ту же позу, что и штатное лицо. */
static void Gift_PlaceEye(unsigned side, int head_x, int head_y, PetMood_t mood)
{
    int sign = side ? 1 : -1;
    int x = 180 + sign * 49 + head_x, y = 158 + head_y;
    EyeKind_t kind = EyeKind(mood, side);
    bool laughing = mood == PET_GIGGLE;
    bool startled = mood == PET_SURPRISED || mood == PET_LOUD;
    int height = 46, width = 54;
    if (kind == OPEN_EYE || speech_wish) {
        height = fmaxf(mood == PET_LOUD ? 47 : 6, fminf(startled ? 81 : 76, pose.eye * 2.60f));
        width = 53 + (int)(pose.width - 24) + (startled ? 4 : 0);
    }
    else if (mood == PET_SLEEP)
        height = 22;
    Place(&eyes[side], x, y, width, height);
    if (kind == OPEN_EYE && height >= 19) {
        int dx = LV_CLAMP(-width / 4, (int)lroundf(pose.x * 0.9f), width / 4);
        int dy = LV_CLAMP(-height / 7, (int)lroundf(pose.y * 0.85f), height / 7);
        int pupil_height = LV_MIN(startled ? 13 : 21, height / 2);
        Place(&pupils[side], x + dx, y + dy, LV_MIN(startled ? 10 : 15, pupil_height), pupil_height);
        if (lv_obj_has_flag(pupils[side].object, LV_OBJ_FLAG_HIDDEN))
            lv_obj_clear_flag(pupils[side].object, LV_OBJ_FLAG_HIDDEN);
    }
    else if (!lv_obj_has_flag(pupils[side].object, LV_OBJ_FLAG_HIDDEN))
        lv_obj_add_flag(pupils[side].object, LV_OBJ_FLAG_HIDDEN);
    Place(&cheeks[side], x + sign * 13, y + 52, laughing ? 44 : 40, laughing ? 20 : 18);
    Place(&brows[side], x - sign * 2, y - 46 + sign * pose.tilt / 5 - (startled ? 12 : 0),
        startled ? 34 : 29, startled ? 19 : 15);
}
#endif

/* Контур сердца используется на лице и во время пожелания. */
static const lv_point_t heart[] = {{50,98},{14,63},{2,43},{1,26},{9,11},{25,5},{39,9},{50,22},
    {61,9},{75,5},{91,11},{99,26},{98,43},{86,63},{50,98}};

/* Контуры занимают малую область каждого глаза, точки заданы в процентах */
static void DrawEye(lv_event_t *event)
{
    static const lv_point_t arch[] = {{0,80},{18,41},{35,20},{50,16},{65,20},{82,41},{100,80}};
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
    EyeKind_t kind = EyeKind(drawn_mood, side);
#ifdef PETBOX_FACE_GIFT
    if (kind == OPEN_EYE || kind == ARC_EYE || drawn_mood == PET_GIGGLE) {
        Gift_Eye(event, kind, side);
        return;
    }
#else
    if (kind == OPEN_EYE)
        return;
#endif

    lv_area_t box;
    lv_obj_get_coords(lv_event_get_target(event), &box);
    if (kind == HEART_EYE || kind == SPIRAL_EYE) {
        if (kind == HEART_EYE && speech_wish) {
            int height = LV_MIN(lv_area_get_height(&box), lv_area_get_width(&box) * 9 / 10);
            box.y1 += (lv_area_get_height(&box) - height) / 2;
            box.y2 = box.y1 + height - 1;
        }
        FaceCurve_Draw(lv_event_get_draw_ctx(event), &box, outlines[kind].points, outlines[kind].count,
            face_colors[COLOR_EYES], kind == SPIRAL_EYE ? 5 : 7, false, side != 0);
        return;
    }
    lv_draw_line_dsc_t pen;
    lv_draw_line_dsc_init(&pen);
    pen.width = 7;
    pen.round_start = true;
    pen.round_end = true;
    pen.color = face_colors[COLOR_EYES];
    int width = lv_area_get_width(&box) - pen.width;
    int height = lv_area_get_height(&box) - pen.width;
    lv_point_t previous = {0};
    for (unsigned vertex = 0; vertex < outlines[kind].count; ++vertex) {
        lv_point_t point = outlines[kind].points[vertex];
        int x = side ? 100 - point.x : point.x;
        int y = drawn_mood == PET_SLEEP ? 100 - point.y : point.y;
        lv_point_t next = {box.x1 + pen.width / 2 + x * width / 100,
            box.y1 + pen.width / 2 + y * height / 100};
        if (vertex)
            lv_draw_line(lv_event_get_draw_ctx(event), &pen, &previous, &next);
        previous = next;
    }
}

/* Смена выражения обновляет контуры и видимость деталей. */
static void StyleFace(PetMood_t mood)
{
    static int last_mood = -1;
    static unsigned last_wink_side;
    if (last_mood == (int)mood && last_wink_side == wink_side)
        return;
    last_mood = mood;
    last_wink_side = wink_side;
    for (unsigned side = 0; side < 2; ++side) {
#ifndef PETBOX_FACE_GIFT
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
#endif
        lv_obj_invalidate(eyes[side].object);
    }
#ifdef PETBOX_FACE_GIFT
    lv_obj_invalidate(mouth.object);
#else
    if (mood == PET_GIGGLE || mood == PET_TALK)
        lv_obj_clear_flag(tongue.object, LV_OBJ_FLAG_HIDDEN);
    else
        lv_obj_add_flag(tongue.object, LV_OBJ_FLAG_HIDDEN);
#endif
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

/* Сердце использует тот же контур, что и глаза пожелания. */
static void DrawMessageIcon(lv_event_t *event)
{
    lv_area_t box;
    lv_obj_get_coords(lv_event_get_target(event), &box);
    lv_draw_ctx_t *context = lv_event_get_draw_ctx(event);
    lv_color_t color = Ui_ThemeTone(UI_TONE_TEXT);
    int x = box.x1 + 8, y = box.y1 + 12;
    lv_area_t icon = {x, y, x + 17, y + 15};
    if (message_wish) {
        FaceCurve_Draw(context, &icon, heart, sizeof(heart) / sizeof(*heart), color, 1, true, false);
        return;
    }

    lv_draw_rect_dsc_t frame;
    lv_draw_rect_dsc_init(&frame);
    frame.bg_opa = LV_OPA_TRANSP;
    frame.border_color = color;
    frame.border_width = 1;
    frame.border_opa = LV_OPA_COVER;
    frame.radius = 3;
    lv_draw_rect(context, &frame, &icon);
    lv_draw_line_dsc_t seam;
    lv_draw_line_dsc_init(&seam);
    seam.color = color;
    seam.width = 1;
    lv_point_t points[] = {{x + 2, y + 3}, {x + 8, y + 8}, {x + 15, y + 3}}; // Левый угол, центр, правый угол
    lv_draw_line(context, &seam, &points[0], &points[1]);
    lv_draw_line(context, &seam, &points[1], &points[2]);
}

static void MessageAction(lv_event_t *event)
{
    MessageControl_t action = (MessageControl_t)(uintptr_t)lv_event_get_user_data(event);
    if (message_actions[action])
        message_actions[action]();
}

void Face_MessageControls(void (*open)(void), void (*repeat)(void), void (*stop)(void), void (*reply)(void))
{
    message_actions[MESSAGE_OPEN] = open;
    message_actions[MESSAGE_REPEAT] = repeat;
    message_actions[MESSAGE_STOP] = stop;
    message_actions[MESSAGE_REPLY] = reply;
    message_count.object = Ui_Button(face_root, 227, 54, 60, "");
    lv_obj_set_x(message_count.object, 16);
    message_controls[MESSAGE_OPEN] = lv_obj_get_parent(message_count.object);
    lv_obj_add_event_cb(message_controls[MESSAGE_OPEN], DrawMessageIcon, LV_EVENT_DRAW_MAIN_END, NULL);
    message_controls[MESSAGE_REPEAT] = lv_obj_get_parent(Ui_Button(face_root, 180, 315, 132, "Повторить"));
    message_controls[MESSAGE_STOP] = lv_obj_get_parent(Ui_Button(face_root, 180, 315, 112, "Стоп"));
    message_controls[MESSAGE_REPLY] = lv_obj_get_parent(Ui_Button(face_root, 238, 309, 106, "Ответить"));
    message_error.object = Ui_Label(face_root, 279, 196, "Звук недоступен");
    for (unsigned index = 0; index < MESSAGE_CONTROL_COUNT; ++index)
        lv_obj_add_event_cb(message_controls[index], MessageAction, LV_EVENT_CLICKED, (void *)(uintptr_t)index);
    Face_Messages(false, 0, false, false, false, false, false);
}

static void SetVisible(lv_obj_t *object, bool visible)
{
    if (visible)
        lv_obj_clear_flag(object, LV_OBJ_FLAG_HIDDEN);
    else
        lv_obj_add_flag(object, LV_OBJ_FLAG_HIDDEN);
}

void Face_Messages(bool visible, unsigned unread, bool wish, bool playing, bool repeat, bool reply, bool error)
{
    if (!message_controls[MESSAGE_OPEN])
        return;
    SetVisible(message_controls[MESSAGE_OPEN], visible && unread);
    SetVisible(message_controls[MESSAGE_REPEAT], visible && repeat && !playing);
    SetVisible(message_controls[MESSAGE_STOP], visible && playing);
    SetVisible(message_controls[MESSAGE_REPLY], visible && repeat && reply && !playing);
    if (visible && repeat && !playing) {
        lv_obj_set_x(message_controls[MESSAGE_REPEAT], reply ? 65 : 114);
        lv_obj_set_y(message_controls[MESSAGE_REPEAT], reply ? 288 : 294);
        lv_obj_set_width(message_controls[MESSAGE_REPEAT], reply ? 116 : 132);
    }
    SetVisible(message_error.object, visible && error && !playing);
    if (visible && unread) {
        Ui_Text(&message_count, "%u", unread);
        if (wish != message_wish) {
            message_wish = wish;
            lv_obj_invalidate(message_controls[MESSAGE_OPEN]);
        }
    }
}

bool Face_MessageControlAt(int x, int y)
{
    for (unsigned index = 0; index < MESSAGE_CONTROL_COUNT; ++index) {
        lv_obj_t *button = message_controls[index];
        if (button && !lv_obj_has_flag(button, LV_OBJ_FLAG_HIDDEN)) {
            lv_area_t box;
            lv_obj_get_coords(button, &box);
            if (x >= box.x1 && x <= box.x2 && y >= box.y1 && y <= box.y2)
                return true;
        }
    }
    return false;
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
    HintShape(context, hub, LV_RADIUS_CIRCLE, face_colors[COLOR_BACKGROUND]);
}

static void HintGamepad(lv_draw_ctx_t *context, lv_point_t center, lv_color_t color)
{
    int x = center.x, y = center.y;
    lv_color_t cut = face_colors[COLOR_BACKGROUND];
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
    lv_color_t background = face_colors[COLOR_BACKGROUND];
    lv_color_t color = Ui_PaletteAccent(background);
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
    if (hint_until_ms)
        for (unsigned side = 0; side < 2; ++side)
            SetVisible(menu_hints[side], !speech_active);
    Pet_t face_pet = app->pet;
    if (speech_active && face_pet.touch_expression == PET_TOUCH_NONE)
        face_pet.mood = PET_IDLE;
    Pet_Animate(&face_pet, &pose, now_ms, app->audio.level);
    PetMood_t mood = speech_wish ? PET_LOVE : face_pet.mood;
    drawn_mood = mood;
    StyleFace(mood);
    int head_x = (int)(pose.x * 0.6f);
    int head_y = (int)(pose.y * 0.6f + pose.lift);
#ifdef PETBOX_FACE_GIFT
    for (unsigned side = 0; side < 2; ++side)
        Gift_PlaceEye(side, head_x, head_y, mood);

    int mouth_w = mood == PET_GIGGLE ? 51 : 38;
    int mouth_h = mood == PET_GIGGLE ? 31 : 21;
    if (speech_output) {
        mouth_h = 6 + (int)LV_MIN(speech_output, 48) / 2;
    } else if (Gift_OpenMouth(mood)) {
        mouth_w = mood == PET_TALK ? 30 : mood == PET_SURPRISED ? 25 : 23;
        mouth_h = (mood == PET_SURPRISED ? 15 : 6) + (int)pose.mouth;
    }
    Place(&mouth, 180 + head_x, 234 + head_y, mouth_w, mouth_h);
#else
    for (unsigned side = 0; side < 2; ++side) {
        int sign = side ? 1 : -1;
        int x = 180 + sign * 64 + head_x, y = 157 + head_y;
        int height = fmaxf(3, pose.eye * 2);
        EyeKind_t kind = EyeKind(mood, side);
        if (kind == ARC_EYE)
            height = mood == PET_SLEEP ? 12 : 27;
        if (kind == SQUEEZE_EYE)
            height = 28;
        int pupil = fminf(mood == PET_SURPRISED || mood == PET_LOUD ? 14 : 32, height - 2);
        int shine = fminf(9, pupil / 3);
        int reach_x = LV_MAX(0, pose.width - pupil / 2 - 2);
        int reach_y = LV_MAX(0, (height - pupil) / 2 - 2);
        int pupil_x = x + LV_CLAMP(-reach_x, (int)pose.x / 3, reach_x);
        int pupil_y = y + LV_CLAMP(-reach_y, (int)pose.y / 3, reach_y);
        Place(&eyes[side], x, y, pose.width * 2, height);
        Place(&pupils[side], pupil_x, pupil_y, pupil, pupil);
        Place(&glints[side], pupil_x - pupil / 5, pupil_y - pupil / 5, shine, shine);
        Place(&cheeks[side], x + sign * 21, 200 + head_y, 25 + pose.blush, 5 + pose.blush / 2);
        Place(&brows[side], x, y - 43 + sign * pose.tilt, 29, 6);
    }
    bool round_mouth = mood == PET_SURPRISED || mood == PET_DIZZY || mood == PET_LOUD;
    int mouth_w = round_mouth ? 22 : 26 + pose.smile;
    int mouth_h = speech_output ? 6 + (int)LV_MIN(speech_output, 48) / 2 : 2 * pose.mouth + pose.smile;
    Place(&mouth, 180 + head_x, 213 + head_y, mouth_w, mouth_h);
    if (mood == PET_GIGGLE || mood == PET_TALK)
        Place(&tongue, 180 + head_x, 217 + head_y + pose.mouth / 2, mouth_w / 2, fmaxf(4, pose.mouth * 0.6f));
    Place(&mouth_cover, 180 + head_x, 202 + head_y, 35 + pose.smile, round_mouth || speech_output ? 0 : 2 * pose.smile);
#endif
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
#ifdef PETBOX_FACE_GIFT
        lv_obj_add_flag(pupils[side].object, LV_OBJ_FLAG_HIDDEN);
        lv_obj_set_style_bg_opa(eyes[side].object, LV_OPA_TRANSP, 0);
        lv_obj_set_style_bg_opa(cheeks[side].object, LV_OPA_TRANSP, 0);
        lv_obj_set_style_bg_opa(brows[side].object, LV_OPA_TRANSP, 0);
        lv_obj_add_event_cb(cheeks[side].object, Gift_Cheek, LV_EVENT_DRAW_MAIN_END, NULL);
        lv_obj_add_event_cb(brows[side].object, Gift_Brow, LV_EVENT_DRAW_MAIN_END, (void *)(uintptr_t)side);
#else
        InitShape(&glints[side], app->settings.colors[COLOR_EYES]);
#endif
    }
    InitShape(&mouth, app->settings.colors[COLOR_EXPRESSION]);
#ifdef PETBOX_FACE_GIFT
    lv_obj_set_style_bg_opa(mouth.object, LV_OPA_TRANSP, 0);
    lv_obj_add_event_cb(mouth.object, Gift_Mouth, LV_EVENT_DRAW_MAIN_END, NULL);
#else
    InitShape(&mouth_cover, background);
    InitShape(&tongue, app->settings.colors[COLOR_CHEEKS]);
#endif
    charge_icon = lv_obj_create(face_root);
    lv_obj_remove_style_all(charge_icon);
    lv_obj_set_pos(charge_icon, 137, CHARGE_TOP_PX + 6);
    lv_obj_set_size(charge_icon, 28, 14);
    lv_obj_set_style_radius(charge_icon, 3, 0);
    lv_obj_set_style_border_width(charge_icon, 1, 0);
    lv_obj_clear_flag(charge_icon, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    charge_fill = lv_obj_create(charge_icon);
    lv_obj_remove_style_all(charge_fill);
    lv_obj_set_pos(charge_fill, 2, 2);
    lv_obj_set_size(charge_fill, 0, 8);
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
#ifdef PETBOX_FACE_GIFT
        if (shape->w < 1 || shape->h < 1 || x < shape->x || x >= shape->x + shape->w ||
            y < shape->y || y >= shape->y + shape->h)
            continue;
        if (EyeKind(drawn_mood, side) == OPEN_EYE) {
            lv_area_t box = {shape->x, shape->y, shape->x + shape->w - 1, shape->y + shape->h - 1};
            float left, right;
            if (!Gift_OvalSpan(&box, y, side ? 2 : -2, true, &left, &right) ||
                x < floorf(left) || x > ceilf(right))
                continue;
        }
        return side ? EYE_RIGHT : EYE_LEFT;
#else
        int rx = shape->w / 2, ry = shape->h / 2;
        if (rx < 1 || ry < 1)
            continue;
        int dx = x - shape->x - rx, dy = y - shape->y - ry;
        if (abs(dx) > rx || abs(dy) > ry)
            continue;
        if (dx * dx * ry * ry + dy * dy * rx * rx <= rx * rx * ry * ry)
            return side ? EYE_RIGHT : EYE_LEFT;
#endif
    }
    return EYE_OUTSIDE;
}

void Face_Wink(bool right)
{
    wink_side = right;
}

/* Лицо и миниатюра показывают одну и ту же коррекцию контраста. */
void Face_VisibleColors(const uint32_t palette[PET_COLOR_COUNT], lv_color_t colors[PET_COLOR_COUNT])
{
    colors[COLOR_BACKGROUND] = Ui_ThemeBackground(palette[COLOR_BACKGROUND]);
    uint32_t background = lv_color_to32(colors[COLOR_BACKGROUND]) & 0xffffff;
    for (unsigned role = 0; role < PET_COLOR_COUNT; ++role) {
        if (role != COLOR_BACKGROUND)
            colors[role] = Ui_ReadableColor(palette[role], background, role == COLOR_CHEEKS ? 1.8f : 3.0f);
    }
}

lv_color_t Face_PupilColor(lv_color_t eye)
{
#ifdef PETBOX_FACE_GIFT
    const uint32_t pupil = 0x542a59;
#else
    const uint32_t pupil = INK;
#endif
    return Ui_ReadableColor(pupil, lv_color_to32(eye) & 0xffffff, 3.0f);
}

void Face_Palette(void)
{
    uint32_t palette[PET_COLOR_COUNT]; // Настроенные цвета по детали лица
    Settings_GetPalette(&app->settings, palette);
    Face_VisibleColors(palette, face_colors);
    lv_color_t background = face_colors[COLOR_BACKGROUND];
    lv_obj_set_style_bg_color(face_root, background, LV_PART_MAIN);
#ifndef PETBOX_FACE_GIFT
    lv_obj_set_style_bg_color(mouth_cover.object, background, LV_PART_MAIN);
#endif
    lv_color_t pupil = Face_PupilColor(face_colors[COLOR_EYES]);
    lv_color_t charge = Ui_PaletteAccent(background);
    lv_obj_set_style_border_color(charge_icon, charge, LV_PART_MAIN);
    lv_obj_set_style_bg_color(charge_fill, charge, LV_PART_MAIN);
    lv_obj_set_style_text_color(face_charge.object, charge, LV_PART_MAIN);
    for (unsigned side = 0; side < 2; ++side) {
        lv_obj_set_style_bg_color(pupils[side].object, pupil, 0);
#ifdef PETBOX_FACE_GIFT
        lv_obj_invalidate(eyes[side].object);
        lv_obj_invalidate(brows[side].object);
        lv_obj_invalidate(cheeks[side].object);
#else
        lv_obj_set_style_bg_color(eyes[side].object, face_colors[COLOR_EYES], 0);
        lv_obj_set_style_bg_color(glints[side].object, face_colors[COLOR_EYES], 0);
        lv_obj_set_style_bg_color(brows[side].object, face_colors[COLOR_BROWS], 0);
        lv_obj_set_style_bg_color(cheeks[side].object, face_colors[COLOR_CHEEKS], 0);
#endif
    }
#ifdef PETBOX_FACE_GIFT
    lv_obj_invalidate(mouth.object);
#else
    lv_obj_set_style_bg_color(mouth.object, face_colors[COLOR_EXPRESSION], 0);
    lv_obj_set_style_bg_color(tongue.object, Ui_ReadableColor(palette[COLOR_CHEEKS],
        lv_color_to32(face_colors[COLOR_EXPRESSION]) & 0xffffff, 1.8f), 0);
#endif
}
