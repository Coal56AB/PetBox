#include "welcome_screen.h"
#include "widgets.h"

static Label_t title, hint, network, password; // Текст текущего шага и данные точки
static Label_t actions[3]; // Подпись по WelcomeAction_t
static lv_obj_t *notice; // Пример уведомления на телефоне
static Label_t notice_network; // Имя сети в примере
static lv_obj_t *welcome_root, *wifi_dialog; // Экран и открытый QR-код
static lv_obj_t *greeting; // Приветствие поверх живого лица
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
    Ui_Label(greeting, 48, 204, "Привет!");
    Ui_Label(greeting, 76, 254, "Давай меня настроим!");
    lv_obj_t *button = lv_obj_get_parent(Ui_Button(greeting, 180, 291, 180, "Настроить"));
    Ui_ThemeStyle(button, UI_TONE_ACCENT, LV_PART_MAIN);
    lv_obj_set_ext_click_area(button, 3);
    lv_obj_add_event_cb(button, Choose, LV_EVENT_CLICKED, (void *)(intptr_t)WELCOME_OPEN);
    WelcomeScreen_ShowGreeting(false);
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

void WelcomeScreen_Show(WelcomeStep_t step, const NetworkSetupInfo_t *info, bool starting, bool restart)
{
    const char *heading = "", *description = "", *open = NULL, *next = NULL, *skip = NULL;
    bool connected = info && info->phone_connected;
    /* Смена этапа подключения сбрасывает предыдущий выбор ручных данных. */
    if (connected != phone_connected) {
        qr_manual = false;
        phone_connected = connected;
    }
    if (step != WELCOME_NETWORK || !info || (wifi_dialog && qr_wifi == connected)) {
        WelcomeScreen_CloseQr();
        if (step != WELCOME_NETWORK || !info)
            qr_manual = false;
    }
    if (step == WELCOME_NETWORK && info && !connected && !qr_manual)
        WelcomeScreen_WifiQr(info);
    switch (step) {
    case WELCOME_START:
        break;
    case WELCOME_NETWORK:
        heading = connected ? "Нажмите уведомление" : info ? "Подключите телефон" :
            starting ? "Подождите немного" : "Сеть недоступна";
        open = connected ? "Не появилось?" : info ? "Показать QR" : starting ? NULL : "Повторить";
        if (connected && qr_manual)
            open = "Показать QR";
        skip = "Позже";
        break;
    case WELCOME_PET:
    case WELCOME_SERVICES:
        heading = "Настройте питомца";
        open = "Настроить";
        skip = "Пропустить";
        break;
    case WELCOME_PRACTICE:
        heading = "Попробуйте жест";
        description = "Смахните вправо.\nОткроются часы.";
        skip = "Пропустить";
        break;
    case WELCOME_DONE:
        heading = "Всё готово";
        description = restart ? "Применю настройки\nи включусь снова." :
            "Удержание экрана\nоткроет настройки.";
        next = restart ? "Применить" : "Готово";
        break;
    }
    bool connection = step == WELCOME_NETWORK && info && !connected;
    bool centered = step == WELCOME_PET || step == WELCOME_SERVICES;
    lv_obj_set_y(title.object, (centered ? 132 : connection ? 69 : 106) - 13);
    lv_obj_set_y(hint.object, (info ? 104 : 147) - 13);
    lv_obj_set_y(network.object, (connected ? 226 : 136) - 13);
    Ui_Text(&title, "%s", heading);
    Ui_Text(&hint, "%s", description);
    if (connected && qr_manual)
        Ui_Text(&network, "http://%s/setup", info->host);
    else
        Ui_Text(&network, "%s", connection ? info->ssid : "");
    Ui_Text(&password, info && !connected ? "Пароль %s" : "", info ? info->key : "");
    if (connected) {
        Ui_Text(&notice_network, "%s", info->ssid);
        lv_obj_clear_flag(notice, LV_OBJ_FLAG_HIDDEN);
    }
    else
        lv_obj_add_flag(notice, LV_OBJ_FLAG_HIDDEN);
    ShowChoice(WELCOME_OPEN, open);
    ShowChoice(WELCOME_NEXT, next);
    ShowChoice(WELCOME_SKIP, skip);
    /* Приветствие и действия образуют компактную группу в центре круга. */
    lv_obj_t *open_button = lv_obj_get_parent(actions[WELCOME_OPEN].object);
    lv_obj_set_y(open_button, (centered ? 191 : connected && qr_manual ? 267 : 254) - 21);
    if (connected)
        lv_obj_add_state(open_button, LV_STATE_USER_1);
    else
        lv_obj_clear_state(open_button, LV_STATE_USER_1);
    lv_obj_set_y(lv_obj_get_parent(actions[WELCOME_SKIP].object), (centered ? 242 : 306) - 21);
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

static void SkipQr(lv_event_t *event)
{
    (void)event;
    choose_action(WELCOME_SKIP);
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
    lv_obj_t *label = Ui_Label(wifi_dialog, 66, 248,
        qr_wifi ? "Подключитесь к Wi-Fi" : "Откройте настройки");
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
    lv_obj_t *skip = lv_obj_get_parent(Ui_Button(wifi_dialog, 180, 325, 102, "Позже"));
    lv_obj_set_style_bg_opa(skip, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_add_event_cb(skip, SkipQr, LV_EVENT_CLICKED, NULL);
}
