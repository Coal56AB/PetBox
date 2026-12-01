#include "network_screen.h"

#include <string.h>

#include "network.h"
#include "ui/widgets.h"

enum { FORGET_CONFIRM_MS = 8000, WIFI_MUTED = 0x42616a, WIFI_ALERT = 0xff997f };

typedef enum { WIFI_ON, WIFI_OFF, WIFI_SETUP, WIFI_CANCEL, WIFI_FORGET } WifiAction_t;

static NetworkStatus_t network_state;
static lv_obj_t *symbol, *primary_button, *secondary_button;
static lv_obj_t *weather_button;
static void (*open_weather)(void);
static Label_t state_label, ssid_label, key_label, proof_label, portal_label, primary_label, secondary_label;
static WifiAction_t primary_action, secondary_action;
static uint32_t forget_started_ms;
static bool forget_armed, setup_owned, setup_started, cancel_pending;

/* Пиктограмма состоит из волн и точки, цвет отмечает подключение */
static void DrawWifi(lv_event_t *event)
{
    lv_area_t box;
    lv_obj_get_coords(lv_event_get_target(event), &box);
    lv_draw_ctx_t *context = lv_event_get_draw_ctx(event);
    lv_point_t center = {box.x1 + 60, box.y1 + 55};
    uint32_t color = network_state.phase == NETWORK_ONLINE ? MINT : WIFI_MUTED;
    lv_draw_arc_dsc_t wave;
    lv_draw_arc_dsc_init(&wave);
    wave.width = 7;
    wave.rounded = true;
    wave.color = lv_color_hex(color);
    for (unsigned radius = 19; radius <= 51; radius += 16)
        lv_draw_arc(context, &wave, &center, radius, 229, 311);
    lv_draw_rect_dsc_t dot;
    lv_draw_rect_dsc_init(&dot);
    dot.bg_color = wave.color;
    dot.radius = LV_RADIUS_CIRCLE;
    lv_area_t bounds = {center.x - 4, center.y - 4, center.x + 4, center.y + 4};
    lv_draw_rect(context, &dot, &bounds);
}

/* Стертые строки LVGL остаются пустыми при повторном входе */
static void ClearSetup(void)
{
    Ui_Text(&ssid_label, "");
    Ui_Text(&key_label, "");
    Ui_Text(&proof_label, "");
    Ui_Text(&portal_label, "");
    memset(ssid_label.text, 0, sizeof(ssid_label.text));
    memset(key_label.text, 0, sizeof(key_label.text));
    memset(proof_label.text, 0, sizeof(proof_label.text));
    memset(portal_label.text, 0, sizeof(portal_label.text));
}

void NetworkScreen_Update(void)
{
    if (cancel_pending && Network_Request(NETWORK_CANCEL_SETUP))
        cancel_pending = false;
}

static void CancelSetup(void)
{
    setup_owned = false;
    setup_started = false;
    ClearSetup();
    cancel_pending = true;
    NetworkScreen_Update();
}

void NetworkScreen_Leave(void)
{
    NetworkStatus_t status;
    Network_Status(&status);
    if (setup_started || status.phase == NETWORK_SETUP)
        CancelSetup();
    else
        ClearSetup();
    forget_armed = false;
}

/* Обычные команды выключения не зависят от подтверждения сброса сети */
static void ClickWifi(lv_event_t *event)
{
    WifiAction_t action = lv_event_get_user_data(event) ? secondary_action : primary_action;
    if (action != WIFI_FORGET)
        forget_armed = false;

    switch (action) {
    case WIFI_ON:
        Network_Request(NETWORK_ENABLE);
        break;
    case WIFI_OFF:
        Network_Request(NETWORK_DISABLE);
        break;
    case WIFI_SETUP:
        if (!cancel_pending && !setup_owned && Network_Request(NETWORK_BEGIN_SETUP)) {
            setup_owned = true;
            setup_started = true;
        }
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

static void ClickWeather(lv_event_t *event)
{
    open_weather();
}

void NetworkScreen_Build(lv_obj_t *screen, void (*weather)(void))
{
    open_weather = weather;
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
    proof_label.object = Ui_Label(screen, 211, 320, "");
    portal_label.object = Ui_Label(screen, 238, 230, "");
    lv_obj_set_style_text_color(ssid_label.object, lv_color_hex(MINT), 0);

    primary_label.object = Ui_Button(screen, 180, 218, 180, "");
    primary_button = lv_obj_get_parent(primary_label.object);
    lv_obj_add_event_cb(primary_button, ClickWifi, LV_EVENT_CLICKED, NULL);
    secondary_label.object = Ui_Button(screen, 180, 274, 180, "");
    secondary_button = lv_obj_get_parent(secondary_label.object);
    lv_obj_add_event_cb(secondary_button, ClickWifi, LV_EVENT_CLICKED, (void *)1);
    weather_button = lv_obj_get_parent(Ui_Button(screen, 180, 321, 128, "Погода"));
    lv_obj_add_event_cb(weather_button, ClickWeather, LV_EVENT_CLICKED, NULL);
}

void NetworkScreen_Refresh(void)
{
    NetworkStatus_t next;
    Network_Status(&next);
    if (network_state.phase != next.phase) {
        if (next.phase == NETWORK_ERROR || (network_state.phase == NETWORK_SETUP && next.phase != NETWORK_SETUP))
            setup_owned = false;
        lv_obj_invalidate(symbol);
    }
    network_state = next;
    if (!network_state.configured || lv_tick_elaps(forget_started_ms) >= FORGET_CONFIRM_MS)
        forget_armed = false;

    bool setup = network_state.phase == NETWORK_SETUP || setup_owned;
    if (setup) {
        lv_obj_add_flag(symbol, LV_OBJ_FLAG_HIDDEN);
        lv_obj_set_y(state_label.object, 89 - 13);
        lv_obj_set_y(primary_button, 278 - 21);
        Ui_Text(&state_label, "%s", network_state.phase == NETWORK_SETUP ? "Настройка сети" : "Подготовка");
        Ui_Text(&primary_label, "Отмена");
        primary_action = WIFI_CANCEL;
        lv_obj_add_flag(secondary_button, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(weather_button, LV_OBJ_FLAG_HIDDEN);
        NetworkSetupInfo_t info;
        if (setup_owned && network_state.phase == NETWORK_SETUP && Network_SetupInfo(&info)) {
            Ui_Text(&ssid_label, "%s", info.ssid);
            Ui_Text(&key_label, "Ключ %s", info.key);
            Ui_Text(&proof_label, "Код %s", info.proof);
            Ui_Text(&portal_label, "%s", info.host);
        }
        else
            ClearSetup();
        return;
    }

    ClearSetup();
    lv_obj_clear_flag(weather_button, LV_OBJ_FLAG_HIDDEN);
    lv_obj_clear_flag(symbol, LV_OBJ_FLAG_HIDDEN);
    lv_obj_set_y(state_label.object, 164 - 13);
    lv_obj_set_y(primary_button, 218 - 21);
    static const char *const phases[] = {
        [NETWORK_OFF] = "Выключен", [NETWORK_NEEDS_SETUP] = "Нет сети",
        [NETWORK_CONNECTING] = "Подключение", [NETWORK_ONLINE] = "Подключен",
        [NETWORK_RETRY] = "Повтор подключения", [NETWORK_ERROR] = "Ошибка подключения"
    };
    if (!network_state.configured) {
        Ui_Text(&state_label, "%s", network_state.phase == NETWORK_ERROR ? phases[NETWORK_ERROR] : "Нет сети");
        Ui_Text(&primary_label, "Настройка");
        primary_action = WIFI_SETUP;
        lv_obj_add_flag(secondary_button, LV_OBJ_FLAG_HIDDEN);
        return;
    }

    Ui_Text(&state_label, "%s", phases[network_state.phase]);
    Ui_Text(&primary_label, "%s", network_state.enabled ? "Выключить" : "Включить");
    primary_action = network_state.enabled ? WIFI_OFF : WIFI_ON;
    Ui_Text(&secondary_label, "%s", forget_armed ? "Удалить сеть" : "Забыть сеть");
    secondary_action = WIFI_FORGET;
    lv_obj_clear_flag(secondary_button, LV_OBJ_FLAG_HIDDEN);
    lv_obj_set_style_text_color(secondary_label.object, lv_color_hex(forget_armed ? WIFI_ALERT : MINT), 0);
}
