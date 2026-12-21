#include "face.h"
#include "face_curve.h"
#include "ui/widgets.h"
#include "ui/motion.h"
#include "src/draw/sw/lv_draw_sw_blend.h"
#include "esp_heap_caps.h"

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
static bool startup_active, startup_waking;
static bool greeting_active; // Лицо во время первого знакомства
static Face_t startup_ready_pose; // Положение деталей в момент начала радостной реакции
static float startup_scale = 1.0f, startup_stretch = 1.0f; // Масштаб и вертикальное растяжение, доли
static float startup_ready_scale, startup_ready_stretch; // Масштаб в начале радостной реакции, доли
static float startup_ready_open; // Раскрытие век в начале радостной реакции, доля
static float startup_open[2]; // Степень раскрытия каждого века, 0..1
static float startup_joy; // Доля радостной улыбки, 0..1
static float startup_curiosity; // Выраженность любопытства при выходе, 0..1
static unsigned wink_side;
static PetMood_t drawn_mood; // Выражение в текущем кадре лица
static bool drawn_notice; // Поза ожидания под конвертом
static bool speech_active, speech_wish; // Временная поза речи
static unsigned speech_output; // Уровень отданного в I2S PCM, 0..100
typedef enum { MESSAGE_OPEN, MESSAGE_STOP, MESSAGE_CONTROL_COUNT } MessageControl_t;
static lv_obj_t *message_controls[MESSAGE_CONTROL_COUNT]; // Кнопки по назначению действия
static void (*message_actions[MESSAGE_CONTROL_COUNT])(void); // Обработчики по назначению действия
static lv_obj_t *message_unread; // Метка непрослушанного над конвертом
static Label_t message_error; // Сообщение об ошибке локального воспроизведения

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
static lv_obj_t *menu_hints[2]; // Утилиты слева, сообщения справа
static lv_opa_t hint_opacity;
static int hint_inset;
enum { CHARGE_TOP_PX = 10, HINT_LIFETIME_MS = 3400, HINT_ENTER_MS = UI_MOTION_FEEDBACK_MS, HINT_FADE_MS = UI_MOTION_FEEDBACK_MS,
    HINT_INITIAL_OPACITY = LV_OPA_TRANSP, HINT_INITIAL_INSET = 18, HINT_FINAL_INSET = 30,
    HINT_WIDTH = 112, HINT_HEIGHT = 360, HINT_CENTER_Y = 180, HINT_GLOW_OPACITY = 76,
    HINT_GLOW_CENTER_X = 12, HINT_GLOW_SIGMA_X = 34, HINT_GLOW_SIGMA_Y = 80, HINT_GLOW_SCALE = 1024,
    HINT_GLOW_WIDTH = HINT_WIDTH + HINT_FINAL_INSET - HINT_INITIAL_INSET,
    HINT_GLOW_PIXELS = HINT_GLOW_WIDTH * HINT_HEIGHT };
static lv_opa_t *hint_glows; // Маски двух сторон, строка и столбец, в PSRAM до окончания подсказок
static lv_color_t hint_tones[HINT_GLOW_OPACITY + 1]; // Цвет пикселя по покрытию маски
static lv_opa_t hint_tones_opacity; // Непрозрачность сохранённой таблицы цветов
static lv_color_t hint_tones_color, hint_tones_background; // Цвета сохранённой таблицы
static bool hint_tones_valid;
static lv_obj_t *charge_icon, *charge_fill;
static int visible_charge = -1;
static lv_opa_t charge_opacity = LV_OPA_COVER; // Непрозрачность штатного индикатора после пробуждения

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
    if (startup_active) {
        cx = 180 + (int)lroundf((cx - 180) * startup_scale);
        cy = 180 + (int)lroundf((cy - 180) * startup_scale * startup_stretch);
        w = (int)lroundf(w * startup_scale);
        h = (int)lroundf(h * startup_scale * startup_stretch);
    }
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
    int percent = !startup_active && app->sensors.battery.mode == BAT_CONNECTED ? app->sensors.battery.percent : -1;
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
    if (startup_active)
        return startup_open[side] <= 0.06f ? ARC_EYE : OPEN_EYE;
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
static void Gift_Oval(lv_event_t *event, lv_color_t color, int tilt, bool soft, lv_opa_t opacity)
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
        edge.bg_opa = opacity;
        lv_draw_rect(context, &edge, &row);
        lv_area_t a = {x1 - 1, y, x1 - 1, y};
        lv_area_t b = {x2 + 1, y, x2 + 1, y};
        edge.bg_opa = (lv_opa_t)((x1 - left) * opacity);
        lv_draw_rect(context, &edge, &a);
        edge.bg_opa = (lv_opa_t)((right - x2) * opacity);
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
        Gift_Oval(event, pink, side ? 2 : -2, true, LV_OPA_COVER);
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
    Gift_Oval(event, color, 0, false, LV_OPA_COVER);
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
    if (startup_active && startup_joy > 0) {
        lv_color_t background = face_colors[COLOR_BACKGROUND];
        lv_opa_t progress = (lv_opa_t)lroundf(startup_joy * LV_OPA_COVER);
        if (progress < LV_OPA_COVER)
            Gift_Path(event, calm, sizeof(calm) / sizeof(*calm), false,
                lv_color_mix(background, pink, progress), 7, false);
        Gift_Path(event, smile, sizeof(smile) / sizeof(*smile), false,
            lv_color_mix(pink, background, progress), 3, true);
    }
    else if (drawn_notice || speech_output || Gift_OpenMouth(drawn_mood))
        Gift_Oval(event, pink, 0, false, LV_OPA_COVER);
    else if (drawn_mood == PET_GIGGLE)
        Gift_Path(event, smile, sizeof(smile) / sizeof(*smile), false, pink, 3, true);
    else
        Gift_Path(event, calm, sizeof(calm) / sizeof(*calm), false, pink, 7, false);
}

/* Выражения используют ту же позу, что и штатное лицо. */
static void Gift_PlaceEye(unsigned side, int head_x, int head_y, PetMood_t mood)
{
    int sign = side ? 1 : -1;
    int x = 180 + sign * 49 + head_x, y = 158 + head_y + (int)lroundf(sign * pose.dance_lean);
    EyeKind_t kind = EyeKind(mood, side);
    bool laughing = mood == PET_GIGGLE;
    bool startled = mood == PET_SURPRISED || mood == PET_LOUD;
    int height = 46, width = 54;
    if (kind == OPEN_EYE || speech_wish) {
        height = fmaxf(mood == PET_LOUD ? 47 : 6, fminf(startled ? 81 : 76, pose.eye * 2.60f));
        width = 53 + (int)(pose.width - 24) + (startled ? 4 : 0);
    }
    else if (mood == PET_SLEEP || startup_active)
        height = 22;
    if (startup_active) {
        if (kind == OPEN_EYE)
            height = 12 + (int)lroundf((height - 12) * startup_open[side]);
        else if (startup_open[side] > 0.0f)
            height = 22 - (int)lroundf(10 * startup_open[side] / 0.06f);
    }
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
    float brow_tilt = startup_active ? pose.tilt * 0.65f : pose.tilt / 5;
    Place(&brows[side], x - sign * 2, y - 46 + sign * brow_tilt - (startled ? 12 : 0) -
        5 * startup_curiosity,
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
    static unsigned last_wink_side, last_open_mask;
    static bool last_startup;
    unsigned open_mask = (EyeKind(mood, 0) == OPEN_EYE) | ((EyeKind(mood, 1) == OPEN_EYE) << 1);
    if (last_mood == (int)mood && last_wink_side == wink_side &&
        last_startup == startup_active && last_open_mask == open_mask)
        return;
    last_mood = mood;
    last_wink_side = wink_side;
    last_startup = startup_active;
    last_open_mask = open_mask;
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

static void DrawEnvelope(lv_draw_ctx_t *context, lv_area_t icon, lv_color_t color)
{
    lv_draw_rect_dsc_t frame;
    lv_draw_rect_dsc_init(&frame);
    frame.bg_opa = LV_OPA_TRANSP;
    frame.border_color = color;
    frame.border_width = 2;
    frame.border_opa = LV_OPA_COVER;
    frame.radius = 3;
    lv_draw_rect(context, &frame, &icon);
    lv_draw_line_dsc_t seam;
    lv_draw_line_dsc_init(&seam);
    seam.color = color;
    seam.width = 2;
    seam.round_start = seam.round_end = true;
    lv_point_t points[] = {{icon.x1 + 3, icon.y1 + 3},
        {(icon.x1 + icon.x2) / 2, (icon.y1 + icon.y2) / 2 + 1},
        {icon.x2 - 3, icon.y1 + 3}}; // Углы и середина клапана
    lv_draw_line(context, &seam, &points[0], &points[1]);
    lv_draw_line(context, &seam, &points[1], &points[2]);
}

static void DrawMessageIcon(lv_event_t *event)
{
    lv_area_t box;
    lv_obj_get_coords(lv_event_get_target(event), &box);
    lv_area_t icon = {box.x1 + 13, box.y1 + 17, box.x1 + 35, box.y1 + 31};
    DrawEnvelope(lv_event_get_draw_ctx(event), icon, Ui_ThemeTone(UI_TONE_TEXT));
}

static void MessageAction(lv_event_t *event)
{
    MessageControl_t action = (MessageControl_t)(uintptr_t)lv_event_get_user_data(event);
    if (message_actions[action])
        message_actions[action]();
}

void Face_MessageControls(void (*open)(void), void (*stop)(void))
{
    message_actions[MESSAGE_OPEN] = open;
    message_actions[MESSAGE_STOP] = stop;
    lv_obj_t *open_button = lv_obj_get_parent(Ui_Button(face_root, 180, 55, 48, ""));
    lv_obj_set_size(open_button, 48, 48);
    lv_obj_set_y(open_button, 45);
    lv_obj_set_style_radius(open_button, LV_RADIUS_CIRCLE, LV_PART_MAIN);
    message_controls[MESSAGE_OPEN] = open_button;
    lv_obj_add_event_cb(open_button, DrawMessageIcon, LV_EVENT_DRAW_MAIN_END, NULL);

    message_unread = lv_obj_create(open_button);
    lv_obj_remove_style_all(message_unread);
    lv_obj_clear_flag(message_unread, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(message_unread, 9, 9);
    lv_obj_set_pos(message_unread, 35, 4);
    lv_obj_set_style_radius(message_unread, LV_RADIUS_CIRCLE, LV_PART_MAIN);
    lv_obj_set_style_bg_opa(message_unread, LV_OPA_COVER, LV_PART_MAIN);
    Ui_ThemeStyle(message_unread, UI_TONE_ACCENT, LV_PART_MAIN);
    message_controls[MESSAGE_STOP] = lv_obj_get_parent(Ui_Button(face_root, 180, 315, 112, "Стоп"));
    message_error.object = Ui_Label(face_root, 271, 228, "");
    lv_label_set_long_mode(message_error.object, LV_LABEL_LONG_WRAP);
    for (unsigned index = 0; index < MESSAGE_CONTROL_COUNT; ++index)
        lv_obj_add_event_cb(message_controls[index], MessageAction, LV_EVENT_CLICKED, (void *)(uintptr_t)index);
    Face_Messages(false, 0, false, NULL);
}

static void SetVisible(lv_obj_t *object, bool visible)
{
    if (visible == !lv_obj_has_flag(object, LV_OBJ_FLAG_HIDDEN))
        return;
    if (visible)
        lv_obj_clear_flag(object, LV_OBJ_FLAG_HIDDEN);
    else
        lv_obj_add_flag(object, LV_OBJ_FLAG_HIDDEN);
}

void Face_Messages(bool visible, unsigned unread, bool playing, const char *error)
{
    if (!message_controls[MESSAGE_OPEN])
        return;
    SetVisible(message_controls[MESSAGE_OPEN], visible && unread);
    SetVisible(message_unread, visible && unread);
    SetVisible(message_controls[MESSAGE_STOP], visible && playing);
    Ui_Text(&message_error, "%s", error ? error : "");
    SetVisible(message_error.object, visible && error && !playing);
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

static void HintClock(lv_draw_ctx_t *context, lv_point_t center, lv_color_t color)
{
    lv_area_t box = {center.x - 14, center.y - 14, center.x + 14, center.y + 14};
    lv_draw_rect_dsc_t dial;
    lv_draw_rect_dsc_init(&dial);
    dial.bg_opa = LV_OPA_TRANSP;
    dial.border_opa = LV_OPA_COVER;
    dial.border_color = color;
    dial.border_width = 2;
    dial.radius = LV_RADIUS_CIRCLE;
    lv_draw_rect(context, &dial, &box);
    lv_draw_line_dsc_t hands;
    lv_draw_line_dsc_init(&hands);
    hands.width = 2;
    hands.color = color;
    hands.round_start = true;
    hands.round_end = true;
    lv_point_t hour = {center.x, center.y - 8};
    lv_point_t minute = {center.x + 6, center.y + 3};
    lv_draw_line(context, &hands, &hour, &center);
    lv_draw_line(context, &hands, &center, &minute);
}

/* Раздельные гауссовы веса создают вытянутый ореол без очерченной границы. */
static void PrepareHintGlow(void)
{
    if (hint_glows)
        return;
    hint_glows = heap_caps_malloc(2 * HINT_GLOW_PIXELS, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!hint_glows)
        return;
    hint_tones_valid = false;
    uint16_t horizontal[HINT_GLOW_WIDTH]; // Вес столбца от края, 0..1024
    for (unsigned x = 0; x < HINT_GLOW_WIDTH; ++x) {
        float distance = ((float)x - HINT_GLOW_CENTER_X) / HINT_GLOW_SIGMA_X;
        horizontal[x] = (uint16_t)lroundf(HINT_GLOW_SCALE * expf(-0.5f * distance * distance));
    }
    static const uint8_t dither[4][4] = {{0, 8, 2, 10}, {12, 4, 14, 6},
        {3, 11, 1, 9}, {15, 7, 13, 5}}; // Пространственные пороги RGB565 по строке и столбцу
    for (unsigned y = 0; y < HINT_HEIGHT; ++y) {
        float distance = ((float)y - HINT_HEIGHT / 2) / HINT_GLOW_SIGMA_Y;
        unsigned vertical = lroundf(HINT_GLOW_SCALE * expf(-0.5f * distance * distance)) * HINT_GLOW_OPACITY;
        lv_opa_t *left = hint_glows + y * HINT_GLOW_WIDTH;
        lv_opa_t *right = left + HINT_GLOW_PIXELS;
        for (unsigned x = 0; x < HINT_GLOW_WIDTH; ++x) {
            int alpha = vertical * horizontal[x] / (HINT_GLOW_SCALE * HINT_GLOW_SCALE);
            // Слабое упорядоченное рассеивание уменьшает видимые полосы на RGB565.
            int noise = ((int)dither[y & 3][x & 3] - 8) / 2;
            left[x] = right[HINT_GLOW_WIDTH - 1 - x] = (lv_opa_t)LV_CLAMP(0,
                alpha + noise * LV_MIN(alpha, 4) / 4, HINT_GLOW_OPACITY);
        }
    }
}

/* Таблица готовых цветов обновляется только при изменении палитры или непрозрачности. */
static void PrepareHintTones(lv_color_t background, lv_color_t color)
{
    if (hint_tones_valid && hint_tones_opacity == hint_opacity &&
        hint_tones_color.full == color.full && hint_tones_background.full == background.full)
        return;
    for (unsigned alpha = 0; alpha <= HINT_GLOW_OPACITY; ++alpha) {
        unsigned opacity = hint_opacity == LV_OPA_COVER ? alpha : alpha * hint_opacity >> 8;
        hint_tones[alpha] = lv_color_mix(color, background, opacity);
    }
    hint_tones_opacity = hint_opacity;
    hint_tones_color = color;
    hint_tones_background = background;
    hint_tones_valid = true;
}

static void DrawHintGlow(lv_draw_ctx_t *context, const lv_area_t *box, bool right, lv_color_t color)
{
    lv_area_t clip;
    if (!hint_glows || !_lv_area_intersect(&clip, context->clip_area, box))
        return;
    int shift = HINT_FINAL_INSET - hint_inset;
    int start = right ? box->x2 + shift - HINT_GLOW_WIDTH + 1 : box->x1 - shift;
    lv_area_t mask = {start, box->y1, start + HINT_GLOW_WIDTH - 1, box->y2};
    unsigned offset = right ? HINT_GLOW_PIXELS : 0;
    lv_color_t background = face_colors[COLOR_BACKGROUND];
    if (lv_obj_get_style_bg_opa(face_root, LV_PART_MAIN) == LV_OPA_COVER &&
        lv_obj_get_style_bg_color(face_root, LV_PART_MAIN).full == background.full) {
        if (!_lv_area_intersect(&clip, &clip, context->buf_area))
            return;
        PrepareHintTones(background, color);
        if (context->wait_for_finish)
            context->wait_for_finish(context);
        // На ровном фоне готовые цвета сразу попадают в видимую полосу кадрового буфера.
        int stride = lv_area_get_width(context->buf_area);
        int width = lv_area_get_width(&clip);
        lv_color_t *pixels = (lv_color_t *)context->buf +
            (clip.y1 - context->buf_area->y1) * stride + clip.x1 - context->buf_area->x1;
        const lv_opa_t *row = hint_glows + offset +
            (clip.y1 - mask.y1) * HINT_GLOW_WIDTH + clip.x1 - mask.x1;
        for (int y = clip.y1; y <= clip.y2; ++y) {
            for (int x = 0; x < width; ++x)
                pixels[x] = hint_tones[row[x]];
            pixels += stride;
            row += HINT_GLOW_WIDTH;
        }
        return;
    }
    // При смешении фонов на свайпе маска сохраняет текущий цвет под ореолом.
    // LVGL смешивает подготовленную маску сразу по всей видимой области.
    lv_draw_sw_blend_dsc_t blend = {.blend_area = &clip, .mask_area = &mask,
        .mask_buf = hint_glows + offset, .mask_res = LV_DRAW_MASK_RES_CHANGED,
        .color = color, .opa = hint_opacity};
    lv_draw_sw_blend(context, &blend);
}

/* Значки показывают соседние экраны, мягкая заливка растворяется внутри лица. */
static void DrawMenuHint(lv_event_t *event)
{
    lv_area_t box;
    lv_obj_get_coords(lv_event_get_target(event), &box);
    lv_draw_ctx_t *context = lv_event_get_draw_ctx(event);
    bool right = lv_event_get_user_data(event) != NULL;
    int edge = right ? box.x2 : box.x1, direction = right ? -1 : 1;
    int center_y = box.y1 + HINT_HEIGHT / 2;
    lv_color_t background = face_colors[COLOR_BACKGROUND];
    lv_color_t color = Ui_PaletteAccent(background);
    DrawHintGlow(context, &box, right, color);
    lv_point_t center = {edge + direction * hint_inset, center_y};
    /* Один цвет заливки исключает швы на стыках деталей при затухании. */
    color = lv_color_mix(color, background, hint_opacity);
    if (right) {
        lv_area_t icon = {center.x - 14, center.y - 10, center.x + 14, center.y + 10};
        DrawEnvelope(context, icon, color);
    }
    else
        HintClock(context, center, color);
}

static void FadeMenuHints(int64_t now_ms)
{
    if (!hint_until_ms)
        return;
    int64_t remaining = hint_until_ms - now_ms;
    lv_opa_t opacity = LV_OPA_COVER;
    int inset = HINT_FINAL_INSET;
    if (remaining > HINT_LIFETIME_MS - HINT_ENTER_MS) {
        unsigned elapsed = (unsigned)LV_MAX(0, HINT_LIFETIME_MS - remaining);
        inset = UiMotion_Value(HINT_INITIAL_INSET, HINT_FINAL_INSET, elapsed, HINT_ENTER_MS);
        opacity = UiMotion_Value(HINT_INITIAL_OPACITY, LV_OPA_COVER, elapsed, HINT_ENTER_MS);
    }
    else if (remaining < HINT_FADE_MS)
        opacity = UiMotion_Value(LV_OPA_COVER, LV_OPA_TRANSP,
            (unsigned)LV_CLAMP(0, HINT_FADE_MS - remaining, HINT_FADE_MS), HINT_FADE_MS);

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
    if (!opacity) {
        hint_until_ms = 0;
        heap_caps_free(hint_glows);
        hint_glows = NULL;
        hint_tones_valid = false;
    }
}

void Face_Startup(bool active)
{
    startup_active = active;
    startup_waking = false;
    startup_scale = 1.0f;
    startup_stretch = 1.0f;
    startup_open[0] = startup_open[1] = 1.0f;
    startup_joy = 0.0f;
    startup_curiosity = 0.0f;
    if (!active && !greeting_active && !hint_glows)
        PrepareHintGlow();
    hint_until_ms = active || greeting_active ? 0 : App_Now() + HINT_LIFETIME_MS;
    hint_opacity = HINT_INITIAL_OPACITY;
    hint_inset = HINT_INITIAL_INSET;
    for (unsigned side = 0; side < 2; ++side) {
        SetVisible(menu_hints[side], !active && !greeting_active);
        lv_obj_invalidate(menu_hints[side]);
    }
}

void Face_Greeting(bool active)
{
    if (greeting_active == active)
        return;
    greeting_active = active;
    if (active) {
        hint_until_ms = 0;
        for (unsigned side = 0; side < 2; ++side)
            SetVisible(menu_hints[side], false);
        heap_caps_free(hint_glows);
        hint_glows = NULL;
        hint_tones_valid = false;
    }
}

/* Согласованная поза управляет геометрией глаз, бликов, щек и рта */
static void DrawFacePose(PetMood_t mood, bool notice)
{
    int64_t now_ms = App_Now();
    ChargeIndicator();
    FadeMenuHints(now_ms);
    if (visible_charge >= 0) {
        lv_opa_t opacity = hint_until_ms - now_ms > HINT_LIFETIME_MS - HINT_ENTER_MS ?
            hint_opacity : LV_OPA_COVER;
        if (opacity != charge_opacity) {
            charge_opacity = opacity;
            lv_obj_set_style_opa(charge_icon, opacity, LV_PART_MAIN);
            lv_obj_set_style_opa(face_charge.object, opacity, LV_PART_MAIN);
        }
    }
    if (hint_until_ms)
        for (unsigned side = 0; side < 2; ++side)
            SetVisible(menu_hints[side], !speech_active);
    if (drawn_notice != notice)
        lv_obj_invalidate(mouth.object);
    drawn_notice = notice;
    drawn_mood = mood;
    StyleFace(mood);
    /* Сердца подняты и сдвинуты к конверту, остальные детали сохраняют устойчивую позу. */
    if (notice) {
        for (unsigned side = 0; side < 2; ++side) {
            int sign = side ? 1 : -1;
            Place(&eyes[side], 180 + sign * 57, 151, 47, 42);
            Place(&brows[side], 180 + sign * 64, 113, 28, 6);
            Place(&cheeks[side], 180 + sign * 85, 198, 26, 6);
            SetVisible(pupils[side].object, false);
        }
        Place(&mouth, 180, 211, 34, 28);
#ifndef PETBOX_FACE_GIFT
        Place(&mouth_cover, 180, 202, 35, 0);
#endif
        return;
    }
    int head_x = (int)lroundf(pose.x * 0.6f + pose.sway);
    int head_y = (int)lroundf(pose.y * 0.6f + pose.lift + pose.dance_lift);
#ifdef PETBOX_FACE_GIFT
    for (unsigned side = 0; side < 2; ++side)
        Gift_PlaceEye(side, head_x, head_y, mood);

    int mouth_w = mood == PET_GIGGLE ? 51 : 38;
    int mouth_h = mood == PET_GIGGLE ? 31 : 21;
    if (startup_active) {
        mouth_w += (int)lroundf(13 * startup_joy - 12 * startup_curiosity);
        mouth_h += (int)lroundf(10 * startup_joy + 2 * startup_curiosity);
        lv_obj_invalidate(mouth.object);
    }
    else if (speech_output) {
        mouth_h = 6 + (int)LV_MIN(speech_output, 48) / 2;
    } else if (Gift_OpenMouth(mood)) {
        mouth_w = mood == PET_TALK ? 30 : mood == PET_SURPRISED ? 25 : 23;
        mouth_h = (mood == PET_SURPRISED ? 15 : 6) + (int)pose.mouth;
    }
    Place(&mouth, 180 + head_x, 234 + head_y, mouth_w, mouth_h);
#else
    for (unsigned side = 0; side < 2; ++side) {
        int sign = side ? 1 : -1;
        int lean = (int)lroundf(sign * pose.dance_lean);
        int x = 180 + sign * 64 + head_x, y = 157 + head_y + lean;
        int height = fmaxf(3, pose.eye * 2);
        EyeKind_t kind = EyeKind(mood, side);
        if (kind == ARC_EYE)
            height = startup_active || mood == PET_SLEEP ? 12 : 27;
        if (kind == SQUEEZE_EYE)
            height = 28;
        if (startup_active && kind == OPEN_EYE)
            height = 9 + (int)lroundf((height - 9) * startup_open[side]);
        if (startup_active && kind == ARC_EYE)
            height -= (int)lroundf(3 * startup_open[side] / 0.06f);
        int pupil = fminf(mood == PET_SURPRISED || mood == PET_LOUD ? 14 : 32 - 6 * startup_curiosity, height - 2);
        int shine = fminf(9, pupil / 3);
        int reach_x = LV_MAX(0, pose.width - pupil / 2 - 2);
        int reach_y = LV_MAX(0, (height - pupil) / 2 - 2);
        int pupil_x = x + LV_CLAMP(-reach_x, (int)pose.x / 3, reach_x);
        int pupil_y = y + LV_CLAMP(-reach_y, (int)pose.y / 3, reach_y);
        Place(&eyes[side], x, y, pose.width * 2, height);
        Place(&pupils[side], pupil_x, pupil_y, pupil, pupil);
        Place(&glints[side], pupil_x - pupil / 5, pupil_y - pupil / 5, shine, shine);
        int cheek_offset = mood == PET_DANCE ? 16 : 21;
        Place(&cheeks[side], x + sign * cheek_offset, 200 + head_y + lean, 25 + pose.blush, 5 + pose.blush / 2);
        Place(&brows[side], x, y - 43 + sign * pose.tilt - 5 * startup_curiosity, 29, 6);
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

/* Штатная мимика продолжает последнюю позу после радостной реакции. */
void Face_Draw(void)
{
    if (startup_active)
        return;
    int64_t now_ms = App_Now();
    Pet_t face_pet = app->pet;
    enum { DANCE_DISPLAY_LEAD_MS = 17 }; // Упреждение для подготовки кадра и передачи на дисплей, мс
    face_pet.music_beat_ms = app->audio.music_beat_ms ? app->audio.music_beat_ms - DANCE_DISPLAY_LEAD_MS : 0;
    face_pet.music_period_ms = app->audio.music_period_ms;
    if (speech_active && face_pet.touch_expression == PET_TOUCH_NONE)
        face_pet.mood = PET_IDLE;
    Pet_Animate(&face_pet, &pose, now_ms);
    bool notice = message_controls[MESSAGE_OPEN] &&
        !lv_obj_has_flag(message_controls[MESSAGE_OPEN], LV_OBJ_FLAG_HIDDEN) &&
        !speech_active && !face_pet.tracking &&
        face_pet.touch_expression == PET_TOUCH_NONE && face_pet.mood != PET_SLEEP;
    PetMood_t mood = notice || speech_wish ? PET_LOVE : face_pet.mood;
    DrawFacePose(mood, notice);
}

/* Косинус обеспечивает нулевую скорость в начале и конце каждого движения. */
static float Ease(float value)
{
    return (1.0f - cosf(3.14159265f * LV_CLAMP(0.0f, value, 1.0f))) * 0.5f;
}

static float Move(uint32_t time, unsigned start, unsigned end)
{
    return Ease(((float)time - start) / (end - start));
}

unsigned Face_StartupBreath(uint32_t elapsed_ms)
{
    unsigned phase = elapsed_ms % 3000;
    float breath = phase < 1300 ? Ease(phase / 1300.0f) : 1.0f - Ease((phase - 1300) / 1700.0f);
    return (unsigned)lroundf(breath * 1000.0f);
}

/* Питомец выглядывает через нижнюю границу, затем следит за загрузкой. */
void Face_StartupFrame(uint32_t elapsed_ms, uint32_t wake_ms, bool waking, unsigned ring_head_deg)
{
    if (!startup_active)
        return;
    int64_t now_ms = App_Now();
    if (!startup_waking) {
        float approach = Move(elapsed_ms, 350, 1100);
        float peek = Move(elapsed_ms, 2100, 2750);
        float prepare = Move(elapsed_ms, 3650, 3850) - Move(elapsed_ms, 3850, 4000);
        float rise = Move(elapsed_ms, 4000, 4850);
        float settle = Move(elapsed_ms, 4850, 5400);
        float breath = Face_StartupBreath(elapsed_ms) / 1000.0f;
        float breathing = Move(elapsed_ms, 4900, 5600);
        float tracking = Move(elapsed_ms, 6000, 6600);
        float angle = (ring_head_deg % 360) * (3.14159265f / 180.0f);
        /* Общий подъем сохраняет пропорции лица. Небольшой наклон постепенно выравнивается. */
        float lift = 245 - 88 * approach - 27 * peek - 138 * rise + 8 * settle + 6 * prepare;
        float lean = 9 * (1.0f - Move(elapsed_ms, 2350, 3100));
        /* В коротких остановках взгляд осматривается, затем питомец подтягивается вверх. */
        float peek_gaze = Move(elapsed_ms, 1100, 1450) - 2 * Move(elapsed_ms, 1600, 2000) +
            Move(elapsed_ms, 2150, 2500) + Move(elapsed_ms, 2800, 3200) - Move(elapsed_ms, 3500, 3900);
        startup_curiosity = Move(elapsed_ms, 850, 1200) - Move(elapsed_ms, 4750, 5350);
        startup_scale = 1.0f + 0.04f * (rise - settle) + breathing * (0.08f * breath - 0.04f);
        startup_stretch = 1.0f - 0.035f * prepare + 0.04f * (rise - settle) + breathing * (0.04f * breath - 0.02f);
        pose = (Face_t){.eye = 27 + 4 * startup_curiosity, .width = 24 + startup_curiosity,
            .mouth = 7 - startup_curiosity, .smile = 8 - 5 * startup_curiosity,
            .blush = 2, .tilt = 2 * lean / 9 + 7 * peek_gaze, .dance_lean = lean,
            .lift = lift + breathing * (1.6f - 3.2f * breath), .last_ms = now_ms,
            .x = 26 * peek_gaze + 15 * cosf(angle) * tracking,
            .y = -10 * startup_curiosity - 5 * peek_gaze + 13 * sinf(angle) * tracking};
        /* Редкое моргание сохраняет живой взгляд во время ожидания. */
        uint32_t blink_phase = elapsed_ms % 4100;
        float blink = Move(blink_phase, 3200, 3270) - Move(blink_phase, 3300, 3420);
        float peek_blink = Move(elapsed_ms, 2280, 2350) - Move(elapsed_ms, 2390, 2500);
        startup_open[0] = startup_open[1] = 1.0f - LV_MAX(peek_blink, blink * breathing);
        if (waking) {
            startup_waking = true;
            startup_ready_pose = pose;
            startup_ready_scale = startup_scale;
            startup_ready_stretch = startup_stretch;
            startup_ready_open = startup_open[0];
        }
    }
    if (startup_waking) {
        /* Радостный скачок, широкая улыбка и короткое моргание постепенно сменяются штатной позой. */
        startup_curiosity = 0.0f;
        float jump = Move(wake_ms, 0, 300) - Move(wake_ms, 370, 850);
        startup_joy = Move(wake_ms, 70, 400) - Move(wake_ms, 1000, 1680);
        float blink = Move(wake_ms, 710, 820) - Move(wake_ms, 890, 1070);
        float settle = Move(wake_ms, 0, 2000);
        float face_open = startup_ready_open + (1.0f - startup_ready_open) * Move(wake_ms, 0, 180);
        startup_open[0] = startup_open[1] = face_open * (1.0f - 0.50f * startup_joy) * (1.0f - blink);
        startup_scale = startup_ready_scale + (1.0f - startup_ready_scale) * settle + 0.03f * jump;
        startup_stretch = startup_ready_stretch + (1.0f - startup_ready_stretch) * settle + 0.05f * jump;
        pose = startup_ready_pose;
        pose.last_ms = now_ms;
        float idle_lift = 2.5f * sinf((now_ms % 60000) * 0.001f * 1.8f);
        pose.lift = startup_ready_pose.lift * (1.0f - settle) - 13 * jump + settle * idle_lift;
        pose.dance_lean = startup_ready_pose.dance_lean * (1.0f - settle);
        pose.x *= 1.0f - Move(wake_ms, 0, 1000);
        pose.y *= 1.0f - Move(wake_ms, 0, 1000);
        pose.mouth = 7 + 11 * startup_joy;
        pose.smile = 8 + 22 * startup_joy;
        pose.blush = 2 + 13 * startup_joy;
        pose.tilt = startup_ready_pose.tilt * (1.0f - settle);
    }
    DrawFacePose(PET_IDLE, false);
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

    PrepareHintGlow();
    for (unsigned side = 0; side < 2; ++side) {
        lv_obj_t *hint = lv_obj_create(face_root);
        lv_obj_remove_style_all(hint);
        lv_obj_set_size(hint, HINT_WIDTH, HINT_HEIGHT);
        lv_obj_set_pos(hint, side ? 360 - HINT_WIDTH : 0, HINT_CENTER_Y - HINT_HEIGHT / 2);
        lv_obj_clear_flag(hint, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_add_event_cb(hint, DrawMenuHint, LV_EVENT_DRAW_MAIN_END, (void *)(uintptr_t)side);
        lv_obj_move_background(hint);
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
