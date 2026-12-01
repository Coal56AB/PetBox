#include "ui.h"
#include "gesture.h"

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
typedef enum { FACE, MENU, CLOCK, TIMER, RECORDER, PLAYER, SETTINGS, EDITOR, DIAGNOSTICS, PAGE_COUNT } Page_t;
typedef enum { GO_MENU, GO_FACE, GO_CLOCK, GO_TIMER, GO_REC, GO_PLAYER, GO_SETTINGS, GO_EDIT, GO_DIAG,
    LESS, MORE, ACTION, SECONDARY, NEXT, PERF } Action_t;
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
    WHITE = 0xf3f2db, PINK = 0xe7a49b };
static View_t pages[PAGE_COUNT];
static Shape_t tongue;
static Shape_t eyes[2], pupils[2], glints[2], cheeks[2], brows[2], mouth, mouth_cover;
static App_t *app;
static Face_t pose;
static Trace_t trace;
static Label_t face_charge;
static lv_obj_t *menu_hint;
static int64_t hint_until_ms, startup_profile_until_ms;
static lv_obj_t *charge_icon, *charge_fill;
static int visible_charge = -1;
static Page_t page, target;
static bool pressed, skip_click, profile, setting_clock;
static unsigned setting_field;
static DateField_t date_field;
static struct tm editor;
static int start_x, start_y, previous_x, previous_y, travel;
static int64_t press_ms, tap_ms, next_frame;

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

/* Навигация откладывается до выхода из обработчика LVGL */
static void Click(lv_event_t *event)
{
    if (skip_click)
        return;
    Action_t action = (Action_t)(intptr_t)lv_event_get_user_data(event);
    static const Page_t destination[] = { MENU, FACE, CLOCK, TIMER, RECORDER, PLAYER, SETTINGS, EDITOR, DIAGNOSTICS };
    if (action <= GO_DIAG) {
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
        if (action == NEXT)
            setting_field = (setting_field + 1) % SET_COUNT;
        else {
            int amount = setting_field == SET_SLEEP || setting_field == SET_SOUNDS ? 1 : 5;
            if (setting_field == SET_EMPTY_MV || setting_field == SET_FULL_MV)
                amount = 10;
            App_Adjust(app, setting_field, step * amount);
        }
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

/* Статические страницы появляются при первом входе и затем используются повторно */
static void Build(Page_t id)
{
    View_t *view = &pages[id];
    view->root = lv_obj_create(NULL);
    lv_obj_remove_style_all(view->root);
    lv_obj_set_style_bg_color(view->root, lv_color_hex(BACKGROUND), 0);
    lv_obj_set_style_bg_opa(view->root, LV_OPA_COVER, 0);
    lv_obj_set_style_text_font(view->root, &petbox_font, 0);
    lv_obj_clear_flag(view->root, LV_OBJ_FLAG_SCROLLABLE);
    if (id == FACE)
        return;
    static const char *const titles[] = { "", "Помощник", "Часы", "Таймер", "Диктофон", "Музыка",
        "Настройки", "Дата и время", "Устройство" };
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
    else {
        Button(view, 180, 197, 124, "Далее", NEXT);
        Button(view, 180, 251, 175, "Дата и время", GO_EDIT);
    }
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
typedef struct {
    EyeKind_t eye[2];       // Силуэт слева и справа
    unsigned accent;        // Цвет акцента RGB888
} Expression_t;

/* Индекс палитры и силуэтов совпадает с настроением питомца */
static const Expression_t expressions[] = {
    [PET_IDLE] = { {OPEN_EYE, OPEN_EYE}, MINT },
    [PET_HAPPY] = { {ARC_EYE, ARC_EYE}, 0xffc857 },
    [PET_SURPRISED] = { {OPEN_EYE, OPEN_EYE}, 0xffb84a },
    [PET_CURIOUS] = { {OPEN_EYE, OPEN_EYE}, 0x62dfff },
    [PET_SHY] = { {OPEN_EYE, OPEN_EYE}, 0xff82b6 },
    [PET_DROWSY] = { {OPEN_EYE, OPEN_EYE}, 0xac9fef },
    [PET_SLEEP] = { {ARC_EYE, ARC_EYE}, 0xada4ee },
    [PET_WAKE] = { {OPEN_EYE, OPEN_EYE}, 0xffcd70 },
    [PET_LISTEN] = { {OPEN_EYE, OPEN_EYE}, 0x58eccd },
    [PET_TALK] = { {OPEN_EYE, OPEN_EYE}, 0xffa285 },
    [PET_LOUD] = { {SQUEEZE_EYE, SQUEEZE_EYE}, 0xff775b },
    [PET_DANCE] = { {STAR_EYE, STAR_EYE}, 0x66efff },
    [PET_WINK] = { {ARC_EYE, OPEN_EYE}, 0xffc879 },
    [PET_LOVE] = { {HEART_EYE, HEART_EYE}, 0xff659b },
    [PET_GIGGLE] = { {SQUEEZE_EYE, SQUEEZE_EYE}, 0xffd35c },
    [PET_DIZZY] = { {SPIRAL_EYE, SPIRAL_EYE}, 0xc39bff }
};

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
    const Expression_t *expression = &expressions[app->pet.mood];
    EyeKind_t kind = expression->eye[side];
    if (kind == OPEN_EYE)
        return;

    lv_area_t box;
    lv_obj_get_coords(lv_event_get_target(event), &box);
    lv_draw_line_dsc_t pen;
    lv_draw_line_dsc_init(&pen);
    pen.width = kind == SPIRAL_EYE ? 4 : 6;
    pen.round_start = true;
    pen.round_end = true;
    pen.color = lv_color_hex(expression->accent);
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

/* Цвета и видимость обновляются один раз при смене выражения */
static void StyleFace(PetMood_t mood)
{
    static int last_mood = -1;
    if (last_mood == (int)mood)
        return;
    last_mood = mood;
    const Expression_t *style = &expressions[mood];
    for (unsigned side = 0; side < 2; ++side) {
        bool open = style->eye[side] == OPEN_EYE;
        lv_obj_set_style_bg_opa(eyes[side].object, open ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
        lv_obj_set_style_bg_color(brows[side].object, lv_color_hex(style->accent), 0);
        lv_obj_set_style_bg_color(cheeks[side].object, lv_color_hex(mood == PET_SHY || mood == PET_LOVE ? 0xff639b : PINK), 0);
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
    lv_obj_set_style_bg_color(mouth.object, lv_color_hex(style->accent), 0);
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
    for (unsigned side = 0; side < 2; ++side) {
        int sign = side ? 1 : -1;
        int x = 180 + sign * 64, y = 157 + pose.lift;
        int height = fmaxf(3, pose.eye * 2);
        EyeKind_t kind = expressions[mood].eye[side];
        if (kind == ARC_EYE)
            height = mood == PET_SLEEP ? 12 : 27;
        if (kind == SQUEEZE_EYE)
            height = mood == PET_LOUD ? 38 : 28;
        if (mood == PET_CURIOUS && side)
            height = height * 2 / 3;
        int pupil = fminf(mood == PET_SURPRISED ? 14 : 32, height - 2);
        int shine = fminf(9, pupil / 3);
        Place(&eyes[side], x, y, pose.width * 2, height);
        Place(&pupils[side], x + pose.x / 3, y + pose.y / 3, pupil, pupil);
        Place(&glints[side], x + pose.x / 3 - pupil / 5, y + pose.y / 3 - pupil / 5, shine, shine);
        Place(&cheeks[side], x + sign * 21, 200 + pose.lift, 25 + pose.blush, 5 + pose.blush / 2);
        Place(&brows[side], x, y - 43 + sign * pose.tilt, 29, 6);
    }
    int mouth_w = mood == PET_SURPRISED || mood == PET_DIZZY ? 22 : 26 + pose.smile;
    Place(&mouth, 180, 213 + pose.lift, mouth_w, 2 * pose.mouth + pose.smile);
    if (mood == PET_GIGGLE || mood == PET_TALK)
        Place(&tongue, 180, 217 + pose.lift + pose.mouth / 2, mouth_w / 2, fmaxf(4, pose.mouth * 0.6f));
    Place(&mouth_cover, 180, 202 + pose.lift, 35 + pose.smile, 2 * pose.smile);
}

/* Все остальные страницы остаются доступными через вертикальный свайп */
void Ui_Init(App_t *device)
{
    app = device;
    Build(FACE);
    for (unsigned side = 0; side < 2; ++side) {
        InitShape(&cheeks[side], PINK);
        InitShape(&brows[side], MINT);
        InitShape(&eyes[side], WHITE);
        lv_obj_add_event_cb(eyes[side].object, DrawEye, LV_EVENT_DRAW_MAIN_END, (void *)(uintptr_t)side);
        InitShape(&pupils[side], INK);
        InitShape(&glints[side], WHITE);
    }
    InitShape(&mouth, MINT);
    InitShape(&mouth_cover, BACKGROUND);
    InitShape(&tongue, 0xff7190);
    charge_icon = lv_obj_create(pages[FACE].root);
    lv_obj_remove_style_all(charge_icon);
    lv_obj_set_pos(charge_icon, 137, 55);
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
    face_charge.object = Label(pages[FACE].root, 62, 85, "");
    lv_obj_align(face_charge.object, LV_ALIGN_TOP_MID, 22, 49);
    lv_obj_add_flag(charge_icon, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(face_charge.object, LV_OBJ_FLAG_HIDDEN);

    menu_hint = Label(pages[FACE].root, 274, 242, "Свайп вверх - меню");
    hint_until_ms = App_Now() + 4000;
    startup_profile_until_ms = hint_until_ms;
    profile = true;
    Performance_Enable(profile);
    lv_scr_load(pages[FACE].root);
    DrawFace();
}

/* Вертикальный свайп отделен от поглаживания и остальных жестов */
void Ui_Touch(bool down, int x, int y)
{
    int64_t now = App_Now();
    if (down && !pressed) {
        pressed = true;
        skip_click = false;
        start_x = previous_x = x;
        start_y = previous_y = y;
        if (page != FACE) {
            if (app->pet.mood == PET_SLEEP)
                App_Contact(app, PET_WAKE, SOUND_WAKE);
            app->pet.contact_ms = now;
        }
        Trace_Begin(&trace, x, y);
        press_ms = now;
        travel = 0;
    }
    if (down) {
        travel += abs(x - previous_x) + abs(y - previous_y);
        previous_x = x;
        previous_y = y;
        if (page == FACE) {
            TraceKind_t gesture = Trace_Move(&trace, x, y);
            if (gesture == TRACE_CIRCLE)
                App_Contact(app, PET_DIZZY, SOUND_SURPRISE);
            else if (gesture == TRACE_SCRATCH)
                App_Contact(app, PET_GIGGLE, SOUND_JOY);
            app->pet.tracking = true;
            app->pet.gaze_x = (x - 180) / 9;
            app->pet.gaze_y = (y - 180) / 10;
            app->pet.contact_ms = now;
        }
        return;
    }
    if (!pressed)
        return;
    pressed = false;
    app->pet.tracking = false;
    if (trace.kind != TRACE_NONE) {
        tap_ms = 0;
        return;
    }
    int dy = y - start_y;
    if (abs(dy) > 65 && abs(dy) > 2 * abs(x - start_x) && travel < abs(dy) * 2) {
        skip_click = true;
        target = page == FACE ? MENU : FACE;
        tap_ms = 0;
    }
    else if (page == FACE) {
        if (travel > 45)
            App_Contact(app, PET_LOVE, SOUND_STROKE);
        else if (now - press_ms >= 550)
            App_Contact(app, PET_SHY, SOUND_STROKE);
        else if (tap_ms && now - tap_ms < 350)
            App_Contact(app, PET_SURPRISED, SOUND_SURPRISE);
        else if (abs(abs(x - 180) - 64) < 32 && abs(y - 157) < 34)
            App_Contact(app, PET_WINK, SOUND_JOY);
        else
            App_Contact(app, PET_CURIOUS, SOUND_JOY);
        tap_ms = now;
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
        [SET_EMPTY_MV] = "Батарея 0%", [SET_FULL_MV] = "Батарея 100%" };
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
        Text(&view->value, "%s", settings[setting_field]);
        if (setting_field == SET_EMPTY_MV || setting_field == SET_FULL_MV) {
            unsigned mv = app->settings.values[setting_field];
            if (app->sensors.battery_mv >= 0)
                Text(&view->detail, "%u,%02u В   BAT %.2f В", mv / 1000, mv % 1000 / 10,
                    app->sensors.battery_mv / 1000.0);
            else
                Text(&view->detail, "%u,%02u В", mv / 1000, mv % 1000 / 10);
        }
        else if (setting_field == SET_SOUNDS)
            Text(&view->detail, "%s", app->settings.values[SET_SOUNDS] ? "Включены" : "Выключены");
        else
            Text(&view->detail, "%u %s", app->settings.values[setting_field], setting_field == SET_SLEEP ? "мин" : "%");
        if (app->sensors.storage_error)
            Text(&view->detail, "Ошибка памяти NVS");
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
        page = target;
        if (!pages[page].root)
            Build(page);
        if (page == EDITOR) {
            editor = app->sensors.clock_valid ? app->sensors.date :
                (struct tm){ .tm_year = 126, .tm_mon = 0, .tm_mday = 1 };
            date_field = DATE_YEAR;
        }
        lv_scr_load_anim(pages[page].root, LV_SCR_LOAD_ANIM_FADE_ON, 170, 0, false);
        next_frame = 0;
    }
    if (now < next_frame)
        return;
    if (page == FACE)
        DrawFace();
    else
        Refresh(&pages[page]);
    next_frame = now + (page == FACE ? 16 : 80);
}
