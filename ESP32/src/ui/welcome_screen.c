#include "welcome_screen.h"
#include "widgets.h"
#include "edge_hint.h"
#include "media_layout.h"
#include <stdio.h>
#include <string.h>

static Label_t title, hint, network, password; // Текст текущего шага и данные точки
static Label_t actions[3]; // Подпись по WelcomeAction_t
static lv_obj_t *notice; // Пример уведомления на телефоне
static Label_t notice_network; // Имя сети в примере
static lv_obj_t *welcome_root, *wifi_dialog; // Экран и открытый QR-код
static lv_obj_t *greeting; // Приветствие поверх живого лица
static lv_obj_t *recording_dot; // Признак активной записи имени
static Label_t greeting_text, greeting_actions[3]; // Реплика и кнопки по WelcomeAction_t
static lv_obj_t *practice_root; // Подсказка на штатном экране
static Label_t practice_text, practice_skip; // Реплика и подтверждение шага
static lv_obj_t *demo_glow; // Мягкая подсказка входящего соседнего экрана
static EdgeHint_t demo_edge; // Маска текущего направления демонстрации
static lv_obj_t *demo_dot; // Прозрачная точка демонстрации касания
static WelcomeDemo_t demo_kind; // Текущий вид жеста
static int64_t demo_started_ms; // Начало повторяющейся демонстрации, мс
static int demo_path[4]; // Начальная и конечная координаты x, y, пиксели
static unsigned demo_radius, demo_alpha; // Радиус ореола, пиксели, и непрозрачность
static bool qr_manual, qr_wifi; // Выбор ручного режима и тип открытого кода
static bool phone_connected; // Подключение на предыдущем кадре
static void (*choose_action)(WelcomeAction_t action); // Команда контроллеру экрана

/* Кнопка передает действие контроллеру знакомства. */
static void Choose(lv_event_t *event)
{
    choose_action((WelcomeAction_t)(intptr_t)lv_event_get_user_data(event));
}

/* Приветствие оставляет центральную область для мимики питомца. */
void WelcomeScreen_BuildGreeting(lv_obj_t *face, void (*choose)(WelcomeAction_t action))
{
    choose_action = choose;
    greeting = lv_obj_create(face);
    lv_obj_remove_style_all(greeting);
    lv_obj_set_size(greeting, 360, 360);
    lv_obj_clear_flag(greeting, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    greeting_text.object = Ui_Label(greeting, 43, 254, "");
    lv_label_set_long_mode(greeting_text.object, LV_LABEL_LONG_WRAP);
    lv_label_set_recolor(greeting_text.object, true);
    recording_dot = MediaShape(greeting, 175, 86, 10, 10, 5, MEDIA_RECORDING);
    lv_obj_add_flag(recording_dot, LV_OBJ_FLAG_HIDDEN);
    for (unsigned index = 0; index < 3; ++index) {
        greeting_actions[index].object = Ui_Button(greeting, 180, 291, 180, "");
        lv_obj_t *button = lv_obj_get_parent(greeting_actions[index].object);
        if (index != WELCOME_SKIP)
            Ui_ThemeStyle(button, UI_TONE_ACCENT, LV_PART_MAIN);
        else
            lv_obj_set_style_bg_opa(button, LV_OPA_TRANSP, LV_PART_MAIN);
        lv_obj_add_event_cb(button, Choose, LV_EVENT_CLICKED, (void *)(intptr_t)index);
    }
    Ui_ThemeStyle(lv_obj_get_parent(greeting_actions[WELCOME_NEXT].object), UI_TONE_CARD, LV_STATE_USER_1);
    WelcomeScreen_Greeting("Привет!\nДавай меня настроим!", 0, "Настроить", NULL, NULL);
    WelcomeScreen_ShowGreeting(false);
}

/* Голосовой ввод выделяет основное действие и показывает готовность микрофона. */
void WelcomeScreen_GreetingVoice(bool primary, bool listening)
{
    lv_obj_t *manual = lv_obj_get_parent(greeting_actions[WELCOME_NEXT].object);
    if (primary)
        lv_obj_add_state(manual, LV_STATE_USER_1);
    else
        lv_obj_clear_state(manual, LV_STATE_USER_1);
    if (listening)
        lv_obj_clear_flag(recording_dot, LV_OBJ_FLAG_HIDDEN);
    else
        lv_obj_add_flag(recording_dot, LV_OBJ_FLAG_HIDDEN);
}

void WelcomeScreen_ShowGreeting(bool visible)
{
    if (lv_obj_has_flag(greeting, LV_OBJ_FLAG_HIDDEN) == !visible)
        return;
    if (visible)
        lv_obj_clear_flag(greeting, LV_OBJ_FLAG_HIDDEN);
    else
        lv_obj_add_flag(greeting, LV_OBJ_FLAG_HIDDEN);
}

/* Касания кнопок знакомства остаются у интерфейса, свободная мордочка принимает жесты. */
bool WelcomeScreen_ControlAt(lv_obj_t *screen, int x, int y)
{
    lv_point_t point = { .x = x, .y = y };
    if (greeting && lv_obj_get_parent(greeting) == screen && !lv_obj_has_flag(greeting, LV_OBJ_FLAG_HIDDEN)) {
        for (unsigned index = 0; index < 3; ++index) {
            lv_obj_t *button = lv_obj_get_parent(greeting_actions[index].object);
            if (!lv_obj_has_flag(button, LV_OBJ_FLAG_HIDDEN) && lv_obj_hit_test(button, &point))
                return true;
        }
    }
    if (practice_root && lv_obj_get_parent(practice_root) == screen && !lv_obj_has_flag(practice_root, LV_OBJ_FLAG_HIDDEN)) {
        lv_obj_t *button = lv_obj_get_parent(practice_skip.object);
        return !lv_obj_has_flag(button, LV_OBJ_FLAG_HIDDEN) && lv_obj_hit_test(button, &point);
    }
    return false;
}

/* Невидимый остаток занимает исходную ширину, поэтому буквы не сдвигаются. */
static void RevealText(Label_t *label, const char *text, unsigned symbols, lv_color_t background)
{
    char rendered[sizeof(label->text)] = ""; // Строки с невидимыми окончаниями, байты UTF-8
    size_t used = 0; // Заполненная часть результата, байты
    const char *line = text ? text : "";
    while (*line && used + 1 < sizeof(rendered)) {
        const lv_font_t *font = lv_obj_get_style_text_font(label->object, LV_PART_MAIN);
        lv_coord_t spacing = lv_obj_get_style_text_letter_space(label->object, LV_PART_MAIN);
        lv_coord_t width = lv_obj_get_content_width(label->object);
        size_t length = width > 0 ? _lv_txt_get_next_line(line, font, spacing, width, NULL, LV_TEXT_FLAG_NONE) : 0;
        if (!length) {
            const char *newline = strchr(line, '\n');
            length = newline ? (size_t)(newline - line) + 1 : strlen(line);
        }
        const char *next_line = line + length;
        bool explicit_break = next_line > line && next_line[-1] == '\n';
        const char *end = next_line - explicit_break;
        const char *visible = line;
        while (visible < end && symbols) {
            ++visible;
            while (visible < end && (*visible & 0xc0) == 0x80)
                ++visible;
            --symbols;
        }
        int written;
        if (visible == end)
            written = snprintf(rendered + used, sizeof(rendered) - used, "%.*s", (int)(end - line), line);
        else
            written = snprintf(rendered + used, sizeof(rendered) - used, "%.*s#%06lx %.*s#",
                (int)(visible - line), line, (unsigned long)(lv_color_to32(background) & 0xffffffu),
                (int)(end - visible), visible);
        if (written < 0 || (size_t)written >= sizeof(rendered) - used)
            break;
        used += (size_t)written;
        if (!*next_line || used + 1 >= sizeof(rendered))
            break;
        // LVGL начинает цветовую разметку каждой строки заново.
        rendered[used++] = '\n';
        rendered[used] = 0;
        if (explicit_break && symbols)
            --symbols;
        line = next_line;
    }
    Ui_Text(label, "%s", rendered);
}

/* Действия появляются только на соответствующем шаге знакомства. */
void WelcomeScreen_Greeting(const char *text, unsigned symbols, const char *open, const char *next, const char *skip)
{
    if (text && symbols) {
        lv_obj_clear_flag(greeting_text.object, LV_OBJ_FLAG_HIDDEN);
        RevealText(&greeting_text, text, symbols, lv_obj_get_style_bg_color(lv_obj_get_parent(greeting), LV_PART_MAIN));
    } else
        lv_obj_add_flag(greeting_text.object, LV_OBJ_FLAG_HIDDEN);
    const char *captions[3] = {open, next, skip}; // Подпись по WelcomeAction_t
    int pair_open_width = 120; // Ширина первой кнопки при общей ширине ряда 240 px
    if (open && next) {
        const lv_font_t *font = lv_obj_get_style_text_font(greeting_actions[WELCOME_OPEN].object, LV_PART_MAIN);
        int first = lv_txt_get_width(open, strlen(open), font, 0, LV_TEXT_FLAG_NONE) + 16;
        int second = lv_txt_get_width(next, strlen(next), font, 0, LV_TEXT_FLAG_NONE) + 16;
        if (first > 120 && second <= 96)
            pair_open_width = 144;
        else if (second > 120 && first <= 96)
            pair_open_width = 96;
    }
    for (unsigned index = 0; index < 3; ++index) {
        lv_obj_t *button = lv_obj_get_parent(greeting_actions[index].object);
        if (!captions[index]) {
            lv_obj_add_flag(button, LV_OBJ_FLAG_HIDDEN);
            continue;
        }
        Ui_Text(&greeting_actions[index], "%s", captions[index]);
        bool pair = open && next && index != WELCOME_SKIP;
        int width = index == WELCOME_SKIP ? 120 : pair ?
            (index == WELCOME_OPEN ? pair_open_width : 240 - pair_open_width) : 180;
        int center = index == WELCOME_SKIP && (open || next) ? 274 :
            pair ? (index == WELCOME_OPEN ? 56 + width / 2 : 304 - width / 2) : 180;
        lv_obj_set_width(button, width);
        lv_obj_set_x(button, center - width / 2);
        lv_obj_set_height(button, 43);
        lv_obj_set_y(button, index == WELCOME_SKIP && (open || next) ? 222 : 270);
        lv_obj_clear_flag(button, LV_OBJ_FLAG_HIDDEN);
    }
}

/* Подсказка оставляет рабочие жесты и кнопки доступными. */
void WelcomeScreen_Practice(lv_obj_t *screen, const char *text, unsigned symbols, const char *skip)
{
    if (!screen)
        WelcomeScreen_Demo(NULL, WELCOME_DEMO_NONE, 0, 0, 0, 0, 0);
    if ((!text && !skip) || !screen) {
        if (practice_root)
            lv_obj_add_flag(practice_root, LV_OBJ_FLAG_HIDDEN);
        return;
    }
    if (!practice_root) {
        practice_root = lv_obj_create(screen);
        lv_obj_remove_style_all(practice_root);
        lv_obj_set_size(practice_root, 360, 360);
        lv_obj_clear_flag(practice_root, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
        practice_text.object = Ui_Label(practice_root, 43, 254, "");
        lv_label_set_long_mode(practice_text.object, LV_LABEL_LONG_WRAP);
        lv_label_set_recolor(practice_text.object, true);
        Ui_ThemeStyle(practice_text.object, UI_TONE_TEXT, LV_PART_MAIN);
        practice_skip.object = Ui_Button(practice_root, 180, 300, 160, "");
        lv_obj_t *button = lv_obj_get_parent(practice_skip.object);
        lv_obj_set_height(button, 40);
        lv_obj_add_event_cb(button, Choose, LV_EVENT_CLICKED, (void *)(intptr_t)WELCOME_SKIP);
    }
    if (lv_obj_get_parent(practice_root) != screen)
        lv_obj_set_parent(practice_root, screen);
    lv_obj_clear_flag(practice_root, LV_OBJ_FLAG_HIDDEN);
    if (text && symbols) {
        lv_obj_clear_flag(practice_text.object, LV_OBJ_FLAG_HIDDEN);
        RevealText(&practice_text, text, symbols, lv_obj_get_style_bg_color(screen, LV_PART_MAIN));
    } else
        lv_obj_add_flag(practice_text.object, LV_OBJ_FLAG_HIDDEN);
    lv_obj_t *button = lv_obj_get_parent(practice_skip.object);
    if (skip) {
        Ui_Text(&practice_skip, "%s", skip);
        lv_obj_clear_flag(button, LV_OBJ_FLAG_HIDDEN);
    }
    else
        lv_obj_add_flag(button, LV_OBJ_FLAG_HIDDEN);
}

/* При сообщении реплика остается ниже мордочки и свободного конверта. */
void WelcomeScreen_PracticeTextPosition(bool bottom)
{
    if (!practice_root)
        return;
    lv_obj_set_width(practice_text.object, bottom ? 180 : 254);
    lv_obj_align(practice_text.object, LV_ALIGN_TOP_MID, 0, bottom ? 302 : 30);
}

/* Два контрастных контура остаются различимыми на любой области экрана. */
static void DrawDemo(lv_event_t *event)
{
    lv_area_t box;
    lv_obj_get_coords(lv_event_get_target(event), &box);
    int x = (box.x1 + box.x2 + 1) / 2;
    int y = (box.y1 + box.y2 + 1) / 2;
    lv_draw_rect_dsc_t circle;
    lv_draw_rect_dsc_init(&circle);
    circle.radius = LV_RADIUS_CIRCLE;
    circle.bg_opa = LV_OPA_TRANSP;
    circle.border_width = 3;
    circle.border_color = lv_color_black();
    circle.border_opa = demo_alpha * 3 / 5;
    int radius = (int)demo_radius;
    lv_area_t ring = {x - radius, y - radius, x + radius - 1, y + radius - 1};
    lv_draw_ctx_t *context = lv_event_get_draw_ctx(event);
    lv_draw_rect(context, &circle, &ring);
    lv_area_increase(&ring, -1, -1);
    circle.border_color = lv_color_white();
    circle.border_width = 2;
    circle.border_opa = demo_alpha;
    lv_draw_rect(context, &circle, &ring);
    lv_area_t center = {x - 6, y - 6, x + 5, y + 5};
    circle.bg_color = lv_color_white();
    circle.bg_opa = demo_alpha / 2;
    circle.border_color = lv_color_black();
    circle.border_opa = demo_alpha * 3 / 5;
    circle.border_width = 1;
    lv_draw_rect(context, &circle, &center);
}

/* Подсветка края остаётся за рабочими элементами в том числе между повторами жеста. */
static void DrawDemoGlow(lv_event_t *event)
{
    lv_obj_t *object = lv_event_get_target(event);
    lv_area_t box;
    lv_obj_get_coords(object, &box);
    lv_color_t background = lv_obj_get_style_bg_color(lv_obj_get_parent(object), LV_PART_MAIN);
    EdgeHint_Draw(&demo_edge, lv_event_get_draw_ctx(event), &box, 0,
        Ui_PaletteAccent(background), background, LV_OPA_COVER, false);
}

static void HideDemoGlow(void)
{
    if (demo_glow)
        lv_obj_add_flag(demo_glow, LV_OBJ_FLAG_HIDDEN);
    EdgeHint_Release(&demo_edge);
}

static void ShowDemoGlow(lv_obj_t *screen, int x1, int y1, int x2, int y2)
{
    int dx = x2 - x1, dy = y2 - y1; // Направление движения пальца, пиксели
    EdgeHintSide_t side = LV_ABS(dx) >= LV_ABS(dy) ?
        (dx > 0 ? EDGE_HINT_LEFT : EDGE_HINT_RIGHT) : (dy < 0 ? EDGE_HINT_BOTTOM : EDGE_HINT_TOP);
    if (!EdgeHint_Prepare(&demo_edge, side)) {
        HideDemoGlow();
        return;
    }
    if (!demo_glow) {
        demo_glow = lv_obj_create(screen);
        lv_obj_remove_style_all(demo_glow);
        lv_obj_clear_flag(demo_glow, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_add_event_cb(demo_glow, DrawDemoGlow, LV_EVENT_DRAW_MAIN_END, NULL);
    } else if (lv_obj_get_parent(demo_glow) != screen)
        lv_obj_set_parent(demo_glow, screen);
    bool horizontal = side == EDGE_HINT_LEFT || side == EDGE_HINT_RIGHT;
    lv_obj_set_size(demo_glow, horizontal ? EDGE_HINT_WIDTH : EDGE_HINT_LENGTH,
        horizontal ? EDGE_HINT_LENGTH : EDGE_HINT_WIDTH);
    lv_obj_set_pos(demo_glow, side == EDGE_HINT_RIGHT ? EDGE_HINT_LENGTH - EDGE_HINT_WIDTH : 0,
        side == EDGE_HINT_BOTTOM ? EDGE_HINT_LENGTH - EDGE_HINT_WIDTH : 0);
    lv_obj_move_background(demo_glow);
    lv_obj_clear_flag(demo_glow, LV_OBJ_FLAG_HIDDEN);
    lv_obj_invalidate(demo_glow);
}

/* Жест начинается точкой, проходит нужное расстояние и исчезает перед повтором. */
void WelcomeScreen_Demo(lv_obj_t *screen, WelcomeDemo_t demo, int x1, int y1, int x2, int y2, int64_t now_ms)
{
    if (!screen || demo <= WELCOME_DEMO_NONE || demo > WELCOME_DEMO_TAP) {
        if (demo_dot)
            lv_obj_add_flag(demo_dot, LV_OBJ_FLAG_HIDDEN);
        demo_kind = WELCOME_DEMO_NONE;
        HideDemoGlow();
        return;
    }
    bool changed = demo_kind != demo || demo_path[0] != x1 || demo_path[1] != y1 ||
        demo_path[2] != x2 || demo_path[3] != y2;
    if (!demo_dot) {
        demo_dot = lv_obj_create(screen);
        lv_obj_remove_style_all(demo_dot);
        lv_obj_set_size(demo_dot, 48, 48);
        lv_obj_clear_flag(demo_dot, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_add_event_cb(demo_dot, DrawDemo, LV_EVENT_DRAW_MAIN_END, NULL);
        changed = true;
    }
    if (lv_obj_get_parent(demo_dot) != screen) {
        lv_obj_set_parent(demo_dot, screen);
        changed = true;
    }
    if (changed) {
        demo_started_ms = now_ms;
        demo_kind = demo;
        demo_path[0] = x1;
        demo_path[1] = y1;
        demo_path[2] = x2;
        demo_path[3] = y2;
        if (demo == WELCOME_DEMO_SWIPE)
            ShowDemoGlow(screen, x1, y1, x2, y2);
        else
            HideDemoGlow();
        lv_obj_move_foreground(demo_dot);
    }
    static const unsigned duration[] = {0, 320, 950, 220}; // Длительность активного жеста, мс
    unsigned active = duration[demo];
    unsigned elapsed = (unsigned)((now_ms - demo_started_ms) % (active + 800));
    if (elapsed >= active + 300) {
        lv_obj_add_flag(demo_dot, LV_OBJ_FLAG_HIDDEN);
        return;
    }
    lv_obj_clear_flag(demo_dot, LV_OBJ_FLAG_HIDDEN);
    unsigned travel = elapsed <= 120 ? 0 : LV_MIN(active, elapsed - 120);
    unsigned progress = travel * 256 / active;
    unsigned radius = 15;
    if (demo == WELCOME_DEMO_HOLD || demo == WELCOME_DEMO_TAP) {
        radius = 11 + progress * 10 / 256;
        progress = 0;
    }
    int x = x1 + (x2 - x1) * (int)progress / 256;
    int y = y1 + (y2 - y1) * (int)progress / 256;
    unsigned alpha = elapsed < 120 ? 40 + elapsed * 215 / 120 :
        elapsed > active + 120 ? 255 - (elapsed - active - 120) * 255 / 180 : 255;
    if (demo_radius != radius || demo_alpha != alpha) {
        demo_radius = radius;
        demo_alpha = alpha;
        lv_obj_invalidate(demo_dot);
    }
    lv_obj_set_pos(demo_dot, x - 24, y - 24);
}

void WelcomeScreen_Build(lv_obj_t *screen, void (*choose)(WelcomeAction_t action))
{
    choose_action = choose;
    welcome_root = screen;
    title.object = Ui_Label(screen, 69, 260, "");
    hint.object = Ui_Label(screen, 104, 266, "");
    lv_label_set_long_mode(hint.object, LV_LABEL_LONG_WRAP);
    Ui_ThemeStyle(hint.object, UI_TONE_MUTED, LV_PART_MAIN);
    network.object = Ui_Label(screen, 136, 270, "");
    password.object = Ui_Label(screen, 163, 270, "");
    notice = lv_obj_create(screen);
    lv_obj_remove_style_all(notice);
    lv_obj_set_size(notice, 224, 72);
    lv_obj_set_pos(notice, 68, 139);
    lv_obj_set_style_radius(notice, 16, LV_PART_MAIN);
    lv_obj_set_style_bg_opa(notice, LV_OPA_COVER, LV_PART_MAIN);
    Ui_ThemeStyle(notice, UI_TONE_CARD, LV_PART_MAIN);
    lv_obj_clear_flag(notice, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_t *wifi = lv_label_create(notice);
    lv_label_set_text_static(wifi, LV_SYMBOL_WIFI);
    lv_obj_set_style_text_font(wifi, LV_FONT_DEFAULT, LV_PART_MAIN);
    lv_obj_set_pos(wifi, 15, 17);
    lv_obj_t *notice_title = lv_label_create(notice);
    lv_label_set_text_static(notice_title, "Войти в сеть");
    lv_obj_set_pos(notice_title, 42, 10);
    notice_network.object = lv_label_create(notice);
    Ui_ThemeStyle(notice_network.object, UI_TONE_MUTED, LV_PART_MAIN);
    lv_obj_set_pos(notice_network.object, 42, 37);
    for (unsigned index = 0; index < sizeof(actions) / sizeof(*actions); ++index) {
        actions[index].object = Ui_Button(screen, 180, index == WELCOME_SKIP ? 306 : 254, 184, "");
        lv_obj_t *button = lv_obj_get_parent(actions[index].object);
        if (index != WELCOME_SKIP)
            Ui_ThemeStyle(button, UI_TONE_ACCENT, LV_PART_MAIN);
        else
            lv_obj_set_style_bg_opa(button, LV_OPA_TRANSP, LV_PART_MAIN);
        if (index == WELCOME_OPEN)
            Ui_ThemeStyle(button, UI_TONE_CARD, LV_STATE_USER_1);
        lv_obj_add_event_cb(button, Choose, LV_EVENT_CLICKED, (void *)(intptr_t)index);
    }
}

/* Плашка появляется вместе с доступным действием. */
static void ShowChoice(WelcomeAction_t action, const char *caption)
{
    lv_obj_t *button = lv_obj_get_parent(actions[action].object);
    if (caption) {
        Ui_Text(&actions[action], "%s", caption);
        lv_obj_clear_flag(button, LV_OBJ_FLAG_HIDDEN);
    }
    else
        lv_obj_add_flag(button, LV_OBJ_FLAG_HIDDEN);
}

void WelcomeScreen_ShowNetwork(const NetworkSetupInfo_t *info, bool starting, bool home_online)
{
    bool connected = info && info->phone_connected;
    bool ready = connected && home_online;
    /* Смена этапа подключения сбрасывает предыдущий выбор ручных данных. */
    if (connected != phone_connected) {
        qr_manual = false;
        phone_connected = connected;
    }
    if (!info || (wifi_dialog && qr_wifi == connected)) {
        WelcomeScreen_CloseQr();
        if (!info)
            qr_manual = false;
    }
    if (info && !connected && !qr_manual)
        WelcomeScreen_WifiQr(info);
    const char *heading = ready ? "Wi-Fi подключён" : connected ? "Нажмите уведомление" :
        info ? "Подключите телефон" : starting ? "Подождите немного" : "Сеть недоступна";
    const char *open = connected ? "Не появилось?" : info ? "Показать QR" : starting ? NULL : "Повторить";
    if (connected && qr_manual)
        open = "Показать QR";
    bool connection = info && !connected;
    lv_obj_set_y(title.object, (connection ? 69 : ready ? 128 : 106) - 13);
    lv_obj_set_y(hint.object, (ready ? 177 : 147) - 13);
    lv_obj_set_y(network.object, (connected ? 226 : 136) - 13);
    Ui_Text(&title, "%s", heading);
    Ui_Text(&hint, "%s", ready ? "Выбери город\nна телефоне" : "");
    if (connected && qr_manual)
        Ui_Text(&network, "http://%s/setup", info->host);
    else
        Ui_Text(&network, "%s", connection ? info->ssid : "");
    Ui_Text(&password, info && !connected ? "Пароль %s" : "", info ? info->key : "");
    if (connected && !ready) {
        Ui_Text(&notice_network, "%s", info->ssid);
        lv_obj_clear_flag(notice, LV_OBJ_FLAG_HIDDEN);
    } else
        lv_obj_add_flag(notice, LV_OBJ_FLAG_HIDDEN);
    ShowChoice(WELCOME_OPEN, open);
    ShowChoice(WELCOME_NEXT, NULL);
    ShowChoice(WELCOME_SKIP, NULL);
    lv_obj_t *open_button = lv_obj_get_parent(actions[WELCOME_OPEN].object);
    lv_obj_set_y(open_button, (connected && qr_manual ? 267 : 254) - 21);
    if (connected)
        lv_obj_add_state(open_button, LV_STATE_USER_1);
    else
        lv_obj_clear_state(open_button, LV_STATE_USER_1);
    lv_obj_set_y(lv_obj_get_parent(actions[WELCOME_SKIP].object), 306 - 21);
}

/* Закрытие возвращает адрес страницы и данные сети. */
void WelcomeScreen_CloseQr(void)
{
    if (!wifi_dialog)
        return;
    lv_obj_del_async(wifi_dialog);
    wifi_dialog = NULL;
}

static void CloseQr(lv_event_t *event)
{
    (void)event;
    qr_manual = true;
    WelcomeScreen_CloseQr();
}

void WelcomeScreen_WifiQr(const NetworkSetupInfo_t *info)
{
    if (wifi_dialog)
        return;
    char payload[NETWORK_SETUP_QR_BYTES]; // Строка подключения или адрес по позиции байта
    qr_wifi = !info->phone_connected;
    int length = Network_SetupQr(info, "/setup", payload, sizeof(payload));
    if (!length)
        return;
    qr_manual = false;

    wifi_dialog = lv_obj_create(welcome_root);
    lv_obj_remove_style_all(wifi_dialog);
    lv_obj_set_size(wifi_dialog, 360, 360);
    lv_obj_clear_flag(wifi_dialog, LV_OBJ_FLAG_SCROLLABLE);
    Ui_ThemeStyle(wifi_dialog, UI_TONE_SCREEN, LV_PART_MAIN);
    lv_obj_set_style_bg_opa(wifi_dialog, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_t *label = Ui_Label(wifi_dialog, qr_wifi ? 46 : 66, 248,
        qr_wifi ? "QR для Wi-Fi" : "Откройте настройки");
    if (qr_wifi)
        Ui_Label(wifi_dialog, 70, 250, "Сканируйте камерой");
    lv_obj_t *frame = lv_obj_create(wifi_dialog);
    lv_obj_remove_style_all(frame);
    lv_obj_clear_flag(frame, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(frame, 166, 166);
    lv_obj_align(frame, LV_ALIGN_CENTER, 0, -8);
    lv_obj_set_style_bg_color(frame, lv_color_white(), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(frame, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_t *code = lv_qrcode_create(frame, 144, lv_color_black(), lv_color_white());
    if (code && lv_canvas_get_img(code)->data && lv_qrcode_update(code, payload, length) == LV_RES_OK)
        lv_obj_center(code);
    else {
        lv_obj_add_flag(frame, LV_OBJ_FLAG_HIDDEN);
        lv_label_set_text_static(label, "QR недоступен");
    }
    lv_obj_t *back = lv_obj_get_parent(Ui_Button(wifi_dialog, 180, 284, 180, qr_wifi ? "Сеть и пароль" : "Показать адрес"));
    lv_obj_add_event_cb(back, CloseQr, LV_EVENT_CLICKED, NULL);
}
