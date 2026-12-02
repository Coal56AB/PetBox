#include "network_screen.h"

#include <string.h>

#include "network.h"
#include "usb_setup.h"
#include "ui/widgets.h"

enum { FORGET_CONFIRM_MS = 8000, WIFI_MUTED = 0x42616a, WIFI_ALERT = 0xff997f };

typedef enum {
    WIFI_ON, WIFI_OFF, WIFI_CHOOSE, WIFI_SETUP, WIFI_USB_SETUP, WIFI_BACK, WIFI_CANCEL, WIFI_FORGET
} WifiAction_t;

static NetworkStatus_t network_state;
static lv_obj_t *symbol, *primary_button, *secondary_button, *tertiary_button, *boot_hint;
static Label_t state_label, ssid_label, key_label, portal_label, primary_label, secondary_label, tertiary_label;
static WifiAction_t primary_action;
static uint32_t forget_started_ms;
static bool choosing_setup, forget_armed, setup_requested, setup_started, setup_closing, cancel_pending;

/* Пиктограмма состоит из волн и точки, цвет отмечает подключение */
static void WifiSymbol(lv_draw_ctx_t *context, lv_point_t center, unsigned size, uint32_t color)
{
    lv_draw_arc_dsc_t wave;
    lv_draw_arc_dsc_init(&wave);
    wave.width = size < 30 ? 3 : 7;
    wave.rounded = true;
    wave.color = lv_color_hex(color);
    unsigned gap = (size * 16 + 25) / 51;
    for (unsigned level = 0; level < 3; ++level)
        lv_draw_arc(context, &wave, &center, size - level * gap, 229, 311);
    lv_draw_rect_dsc_t dot;
    lv_draw_rect_dsc_init(&dot);
    dot.bg_color = wave.color;
    dot.radius = LV_RADIUS_CIRCLE;
    int half = size < 30 ? 2 : 4;
    lv_area_t bounds = {center.x - half, center.y - half, center.x + half, center.y + half};
    lv_draw_rect(context, &dot, &bounds);
}

static void DrawWifi(lv_event_t *event)
{
    lv_area_t box;
    lv_obj_get_coords(lv_event_get_target(event), &box);
    lv_point_t center = {box.x1 + 60, box.y1 + 55};
    WifiSymbol(lv_event_get_draw_ctx(event), center, 51, network_state.phase == NETWORK_ONLINE ? MINT : WIFI_MUTED);
}

/* Карточка показывает назначение и направление перехода. */
static void DrawLink(lv_event_t *event)
{
    lv_area_t box;
    lv_obj_get_coords(lv_event_get_target(event), &box);
    lv_draw_ctx_t *context = lv_event_get_draw_ctx(event);
    lv_point_t center = {box.x1 + 35, box.y1 + 28};
    lv_draw_line_dsc_t line;
    lv_draw_line_dsc_init(&line);
    line.width = 2;
    line.round_start = true;
    line.round_end = true;
    if (lv_event_get_user_data(event)) {
        static const int rays[][4] = { // Начало и конец луча относительно центра, пиксели
            {-16, 0, -12, 0}, {12, 0, 16, 0}, {0, -16, 0, -12}, {0, 12, 0, 16},
            {-11, -11, -8, -8}, {8, 8, 11, 11}, {-11, 11, -8, 8}, {8, -8, 11, -11}
        };
        line.color = lv_color_hex(0xffba70);
        lv_draw_arc_dsc_t disk;
        lv_draw_arc_dsc_init(&disk);
        disk.color = line.color;
        disk.width = 2;
        lv_draw_arc(context, &disk, &center, 9, 0, 360);
        for (unsigned i = 0; i < sizeof(rays) / sizeof(*rays); ++i) {
            lv_point_t start = {center.x + rays[i][0], center.y + rays[i][1]};
            lv_point_t end = {center.x + rays[i][2], center.y + rays[i][3]};
            lv_draw_line(context, &line, &start, &end);
        }
    }
    else {
        center.y += 8;
        WifiSymbol(context, center, 20, MINT);
    }

    line.color = lv_color_hex(MINT);
    int y = box.y1 + 28;
    lv_point_t upper = {box.x2 - 25, y - 5};
    lv_point_t tip = {box.x2 - 20, y};
    lv_point_t lower = {box.x2 - 25, y + 5};
    lv_draw_line(context, &line, &upper, &tip);
    lv_draw_line(context, &line, &tip, &lower);
}

void NetworkScreen_StyleLink(lv_obj_t *label, bool weather)
{
    lv_obj_t *button = lv_obj_get_parent(label);
    lv_obj_set_height(button, 57);
    lv_obj_align(label, LV_ALIGN_LEFT_MID, 65, 0);
    lv_obj_set_style_text_color(label, lv_color_hex(WHITE), 0);
    lv_obj_add_event_cb(button, DrawLink, LV_EVENT_DRAW_MAIN_END, weather ? (void *)1 : NULL);
}

/* Стертые строки LVGL остаются пустыми при повторном входе */
static void ClearSetup(void)
{
    Ui_Text(&ssid_label, "");
    Ui_Text(&key_label, "");
    Ui_Text(&portal_label, "");
    memset(ssid_label.text, 0, sizeof(ssid_label.text));
    memset(key_label.text, 0, sizeof(key_label.text));
    memset(portal_label.text, 0, sizeof(portal_label.text));
}

void NetworkScreen_Update(void)
{
    if (cancel_pending && Network_Request(NETWORK_CANCEL_SETUP))
        cancel_pending = false;
}

static void CancelSetup(void)
{
    setup_requested = false;
    setup_started = false;
    setup_closing = true;
    ClearSetup();
    cancel_pending = true;
    NetworkScreen_Update();
}

void NetworkScreen_Leave(void)
{
    NetworkStatus_t status;
    Network_Status(&status);
    if (setup_started || status.setup_active)
        CancelSetup();
    else
        ClearSetup();
    choosing_setup = false;
    forget_armed = false;
}

/* Обычные команды выключения не зависят от подтверждения сброса сети */
static void ClickWifi(lv_event_t *event)
{
    uintptr_t button = (uintptr_t)lv_event_get_user_data(event);
    WifiAction_t action = primary_action;
    if (button == 1)
        action = choosing_setup ? WIFI_USB_SETUP : WIFI_CHOOSE;
    if (button == 2)
        action = choosing_setup ? WIFI_BACK : WIFI_FORGET;
    if (action != WIFI_FORGET)
        forget_armed = false;

    switch (action) {
    case WIFI_ON:
        Network_Request(NETWORK_ENABLE);
        break;
    case WIFI_OFF:
        Network_Request(NETWORK_DISABLE);
        break;
    case WIFI_CHOOSE:
        choosing_setup = true;
        break;
    case WIFI_SETUP:
    case WIFI_USB_SETUP: {
        NetworkCommand_t command = action == WIFI_SETUP ? NETWORK_BEGIN_SETUP : NETWORK_BEGIN_USB_SETUP;
        if (!cancel_pending && !setup_requested && Network_Request(command)) {
            choosing_setup = false;
            setup_requested = true;
            setup_started = true;
        }
        break;
    }
    case WIFI_BACK:
        choosing_setup = false;
        break;
    case WIFI_CANCEL:
        CancelSetup();
        break;
    case WIFI_FORGET:
        if (forget_armed && lv_tick_elaps(forget_started_ms) < FORGET_CONFIRM_MS)
            forget_armed = !Network_Request(NETWORK_FORGET);
        else {
            forget_started_ms = lv_tick_get();
            forget_armed = true;
        }
        break;
    }

    NetworkScreen_Refresh();
}

void NetworkScreen_Build(lv_obj_t *screen)
{
    Ui_Label(screen, 39, 170, "Wi-Fi");
    symbol = lv_obj_create(screen);
    lv_obj_remove_style_all(symbol);
    lv_obj_set_size(symbol, 120, 66);
    lv_obj_set_pos(symbol, 120, 83);
    lv_obj_clear_flag(symbol, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_event_cb(symbol, DrawWifi, LV_EVENT_DRAW_MAIN_END, NULL);
    state_label.object = Ui_Label(screen, 164, 292, "");
    ssid_label.object = Ui_Label(screen, 135, 320, "");
    key_label.object = Ui_Label(screen, 175, 320, "");
    portal_label.object = Ui_Label(screen, 215, 260, "");
    boot_hint = Ui_Label(screen, 273, 240, "Для прошивки\nЗажмите BOOT\nи нажмите RST");
    lv_obj_add_flag(boot_hint, LV_OBJ_FLAG_HIDDEN);
    lv_obj_set_style_text_color(ssid_label.object, lv_color_hex(MINT), 0);

    primary_label.object = Ui_Button(screen, 180, 206, 166, "");
    primary_button = lv_obj_get_parent(primary_label.object);
    lv_obj_add_event_cb(primary_button, ClickWifi, LV_EVENT_CLICKED, NULL);
    secondary_label.object = Ui_Button(screen, 180, 253, 166, "");
    secondary_button = lv_obj_get_parent(secondary_label.object);
    lv_obj_add_event_cb(secondary_button, ClickWifi, LV_EVENT_CLICKED, (void *)1);
    tertiary_label.object = Ui_Button(screen, 180, 300, 166, "Забыть сеть");
    tertiary_button = lv_obj_get_parent(tertiary_label.object);
    lv_obj_add_event_cb(tertiary_button, ClickWifi, LV_EVENT_CLICKED, (void *)2);
}

void NetworkScreen_Refresh(void)
{
    NetworkStatus_t next;
    Network_Status(&next);
    if (network_state.phase != next.phase)
        lv_obj_invalidate(symbol);
    if (next.setup_active || next.setup_failed || next.phase == NETWORK_ERROR)
        setup_requested = false;
    if (!next.setup_active)
        setup_closing = false;
    network_state = next;
    if (!network_state.configured || lv_tick_elaps(forget_started_ms) >= FORGET_CONFIRM_MS)
        forget_armed = false;

    bool setup = network_state.setup_active || setup_requested;
    if (setup) {
        lv_obj_add_flag(boot_hint, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(symbol, LV_OBJ_FLAG_HIDDEN);
        lv_obj_set_y(state_label.object, 89 - 13);
        lv_obj_set_y(primary_button, 278 - 21);
        Ui_Text(&primary_label, "Закрыть");
        primary_action = WIFI_CANCEL;
        lv_obj_add_flag(secondary_button, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(tertiary_button, LV_OBJ_FLAG_HIDDEN);
        NetworkSetupInfo_t info;
        if (network_state.setup_active && !setup_closing && Network_SetupInfo(&info)) {
            if (info.usb) {
                Ui_Text(&state_label, "Настройка через USB");
                Ui_Text(&ssid_label, "Подключите USB к ПК");
                Ui_Text(&key_label, "Откройте адрес в браузере");
            }
            else {
                Ui_Text(&state_label, "Настройка в браузере");
                Ui_Text(&ssid_label, "%s", info.ssid);
                Ui_Text(&key_label, "Ключ %s", info.key);
            }
            Ui_Text(&portal_label, "%s", info.host);
        }
        else {
            Ui_Text(&state_label, setup_closing ? "Закрытие" : "Подготовка");
            ClearSetup();
        }
        return;
    }

    ClearSetup();
    if (choosing_setup) {
        lv_obj_add_flag(symbol, LV_OBJ_FLAG_HIDDEN);
        lv_obj_clear_flag(boot_hint, LV_OBJ_FLAG_HIDDEN);
        lv_obj_set_y(state_label.object, 89 - 13);
        lv_obj_set_y(primary_button, (USB_SETUP_AVAILABLE ? 137 : 152) - 21);
        lv_obj_set_y(secondary_button, 184 - 21);
        lv_obj_set_y(tertiary_button, (USB_SETUP_AVAILABLE ? 231 : 208) - 21);
        Ui_Text(&state_label, "Способ настройки");
        Ui_Text(&primary_label, "Через Wi-Fi");
        Ui_Text(&secondary_label, "Через USB");
        Ui_Text(&tertiary_label, "Назад");
        primary_action = WIFI_SETUP;
        if (USB_SETUP_AVAILABLE)
            lv_obj_clear_flag(secondary_button, LV_OBJ_FLAG_HIDDEN);
        else
            lv_obj_add_flag(secondary_button, LV_OBJ_FLAG_HIDDEN);
        lv_obj_clear_flag(tertiary_button, LV_OBJ_FLAG_HIDDEN);
        lv_obj_set_style_text_color(tertiary_label.object, lv_color_hex(MINT), 0);
        return;
    }

    lv_obj_add_flag(boot_hint, LV_OBJ_FLAG_HIDDEN);
    lv_obj_clear_flag(symbol, LV_OBJ_FLAG_HIDDEN);
    lv_obj_set_y(state_label.object, 164 - 13);
    lv_obj_set_y(primary_button, (network_state.configured ? 206 : 230) - 21);
    static const char *const phases[] = { // Подпись состояния, индекс NetworkPhase_t
        [NETWORK_OFF] = "Выключен", [NETWORK_NEEDS_SETUP] = "Нет сети",
        [NETWORK_SETUP] = "Настройка",
        [NETWORK_CONNECTING] = "Подключение", [NETWORK_ONLINE] = "Подключен",
        [NETWORK_RETRY] = "Повтор подключения", [NETWORK_ERROR] = "Ошибка подключения"
    };
    if (!network_state.configured) {
        bool failed = network_state.phase == NETWORK_ERROR || network_state.setup_failed;
        Ui_Text(&state_label, "%s", failed ? phases[NETWORK_ERROR] : "Нет сети");
        Ui_Text(&primary_label, "Настройка");
        primary_action = WIFI_CHOOSE;
        lv_obj_add_flag(secondary_button, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(tertiary_button, LV_OBJ_FLAG_HIDDEN);
        return;
    }

    Ui_Text(&state_label, "%s", phases[network_state.phase]);
    Ui_Text(&primary_label, network_state.enabled ? "Выключить" : "Включить");
    primary_action = network_state.enabled ? WIFI_OFF : WIFI_ON;
    Ui_Text(&secondary_label, "Настройка");
    Ui_Text(&tertiary_label, forget_armed ? "Удалить сеть" : "Забыть сеть");
    lv_obj_set_y(secondary_button, 253 - 21);
    lv_obj_set_y(tertiary_button, 300 - 21);
    lv_obj_clear_flag(secondary_button, LV_OBJ_FLAG_HIDDEN);
    lv_obj_clear_flag(tertiary_button, LV_OBJ_FLAG_HIDDEN);
    lv_obj_set_style_text_color(tertiary_label.object, lv_color_hex(forget_armed ? WIFI_ALERT : MINT), 0);
}
