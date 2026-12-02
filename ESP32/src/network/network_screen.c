#include "network_screen.h"

#include <string.h>

#include "network.h"
#include "usb_setup.h"
#include "ui/widgets.h"

enum { FORGET_CONFIRM_MS = 8000, WIFI_MUTED = 0x42616a, WIFI_ALERT = 0xff997f };
enum { LIGHT_DOTS = 3, LIGHT_FRAME_MS = 32, LIGHT_RADIUS = 165, LIGHT_CENTER = 180, LIGHT_HEAD_SIZE = 8 };

typedef struct {
    lv_obj_t *dots[LIGHT_DOTS]; // Точки от ведущей до последней
    lv_timer_t *timer;         // Таймер работает только при подключении
    uint32_t started_ms;       // Метка начала движения, мс
} ConnectionLight_t;

static NetworkStatus_t network_state;
static lv_obj_t *wifi_symbol, *wifi_toggle, *wifi_forget;
static Label_t wifi_status, toggle_label, forget_label;
static uint32_t forget_started_ms;
static bool forget_armed;

static lv_obj_t *ap_button, *usb_button, *close_button, *boot_hint;
static Label_t setup_status, ssid_label, key_label, portal_label;
static bool setup_requested, setup_started, setup_closing, cancel_pending;
static bool animation_enabled = true;
static ConnectionLight_t wifi_light, setup_light;

/* Положение точек меняется по окружности. LVGL обновляет их старые и новые области. */
static void MoveConnectionLight(lv_timer_t *timer)
{
    ConnectionLight_t *light = timer->user_data;
    int step = lv_tick_elaps(light->started_ms) / LIGHT_FRAME_MS % 180;
    for (unsigned dot = 0; dot < LIGHT_DOTS; ++dot) {
        int angle = step * 2 - 90 - (int)dot * 3;
        int half = LIGHT_HEAD_SIZE / 2 - (int)dot;
        int x = LIGHT_CENTER + lv_trigo_cos(angle) * LIGHT_RADIUS / LV_TRIGO_SIN_MAX;
        int y = LIGHT_CENTER + lv_trigo_sin(angle) * LIGHT_RADIUS / LV_TRIGO_SIN_MAX;
        lv_obj_set_pos(light->dots[dot], x - half, y - half);
    }
}

static void BuildConnectionLight(ConnectionLight_t *light, lv_obj_t *screen)
{
    static const lv_opa_t opacity[LIGHT_DOTS] = {LV_OPA_COVER, LV_OPA_70, LV_OPA_40}; // По индексу точки
    for (unsigned dot = 0; dot < LIGHT_DOTS; ++dot) {
        lv_obj_t *mark = lv_obj_create(screen);
        lv_obj_remove_style_all(mark);
        lv_obj_set_size(mark, LIGHT_HEAD_SIZE - 2 * dot, LIGHT_HEAD_SIZE - 2 * dot);
        lv_obj_set_style_radius(mark, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_color(mark, lv_color_hex(MINT), 0);
        lv_obj_set_style_bg_opa(mark, opacity[dot], 0);
        lv_obj_clear_flag(mark, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_add_flag(mark, LV_OBJ_FLAG_HIDDEN);
        light->dots[dot] = mark;
    }

    light->timer = lv_timer_create(MoveConnectionLight, LIGHT_FRAME_MS, light);
    if (light->timer)
        lv_timer_pause(light->timer);
}

static void ShowConnectionLight(ConnectionLight_t *light, bool visible)
{
    if (!light->timer)
        return;
    visible = visible && animation_enabled;
    bool was_visible = !lv_obj_has_flag(light->dots[0], LV_OBJ_FLAG_HIDDEN);
    if (visible == was_visible)
        return;
    if (visible) {
        light->started_ms = lv_tick_get();
        MoveConnectionLight(light->timer);
        lv_timer_reset(light->timer);
        lv_timer_resume(light->timer);
        for (unsigned dot = 0; dot < LIGHT_DOTS; ++dot)
            lv_obj_clear_flag(light->dots[dot], LV_OBJ_FLAG_HIDDEN);
    }
    else {
        lv_timer_pause(light->timer);
        for (unsigned dot = 0; dot < LIGHT_DOTS; ++dot)
            lv_obj_add_flag(light->dots[dot], LV_OBJ_FLAG_HIDDEN);
    }
}

void NetworkScreen_AnimationEnabled(bool enabled)
{
    animation_enabled = enabled;
}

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
    ConnectionLink_t link = (ConnectionLink_t)(uintptr_t)lv_event_get_user_data(event);
    if (link == CONNECTION_WEATHER) {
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
    else if (link == CONNECTION_SETUP) {
        static const int handles[] = {-5, 6, -2}; // Смещение переключателя по ряду, пиксели
        line.color = lv_color_hex(MINT);
        lv_draw_rect_dsc_t handle;
        lv_draw_rect_dsc_init(&handle);
        handle.bg_color = line.color;
        handle.radius = LV_RADIUS_CIRCLE;
        for (unsigned row = 0; row < sizeof(handles) / sizeof(*handles); ++row) {
            int y = center.y - 10 + (int)row * 10;
            int x = center.x + handles[row];
            lv_point_t start = {center.x - 13, y}, end = {center.x + 13, y};
            lv_draw_line(context, &line, &start, &end);
            lv_area_t bounds = {x - 3, y - 3, x + 3, y + 3};
            lv_draw_rect(context, &handle, &bounds);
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

void NetworkScreen_StyleLink(lv_obj_t *label, ConnectionLink_t link)
{
    lv_obj_t *button = lv_obj_get_parent(label);
    lv_obj_set_height(button, 57);
    lv_obj_align(label, LV_ALIGN_LEFT_MID, 65, 0);
    lv_obj_set_style_text_color(label, lv_color_hex(WHITE), 0);
    lv_obj_add_event_cb(button, DrawLink, LV_EVENT_DRAW_MAIN_END, (void *)(uintptr_t)link);
}

/* Стертые строки LVGL остаются пустыми при повторном входе. */
static void ClearSetup(void)
{
    Ui_Text(&ssid_label, "");
    Ui_Text(&key_label, "");
    Ui_Text(&portal_label, "");
    memset(ssid_label.text, 0, sizeof(ssid_label.text));
    memset(key_label.text, 0, sizeof(key_label.text));
    memset(portal_label.text, 0, sizeof(portal_label.text));
}

void NetworkSetupScreen_Update(void)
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
    NetworkSetupScreen_Update();
}

void NetworkScreen_Leave(void)
{
    forget_armed = false;
    ShowConnectionLight(&wifi_light, false);
}

void NetworkSetupScreen_Leave(void)
{
    ShowConnectionLight(&setup_light, false);
    NetworkStatus_t status;
    Network_Status(&status);
    if (!setup_closing && (setup_started || status.setup_active))
        CancelSetup();
    else
        ClearSetup();
}

static void ClickWifi(lv_event_t *event)
{
    if (lv_event_get_target(event) == wifi_forget) {
        if (forget_armed && lv_tick_elaps(forget_started_ms) < FORGET_CONFIRM_MS)
            forget_armed = !Network_Request(NETWORK_FORGET);
        else {
            forget_started_ms = lv_tick_get();
            forget_armed = true;
        }
    }
    else {
        forget_armed = false;
        Network_Request(network_state.enabled ? NETWORK_DISABLE : NETWORK_ENABLE);
    }

    NetworkScreen_Refresh();
}

static void ClickSetup(lv_event_t *event)
{
    lv_obj_t *button = lv_event_get_target(event);
    if (button == close_button)
        CancelSetup();
    else if (!cancel_pending && !setup_closing && !setup_requested) {
        NetworkCommand_t command = button == usb_button ? NETWORK_BEGIN_USB_SETUP : NETWORK_BEGIN_SETUP;
        setup_requested = Network_Request(command);
        if (setup_requested)
            setup_started = true;
    }

    NetworkSetupScreen_Refresh();
}

void NetworkScreen_Build(lv_obj_t *screen)
{
    Ui_Label(screen, 39, 170, "Wi-Fi");
    wifi_symbol = lv_obj_create(screen);
    lv_obj_remove_style_all(wifi_symbol);
    lv_obj_set_size(wifi_symbol, 120, 66);
    lv_obj_set_pos(wifi_symbol, 120, 83);
    lv_obj_clear_flag(wifi_symbol, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_event_cb(wifi_symbol, DrawWifi, LV_EVENT_DRAW_MAIN_END, NULL);
    wifi_status.object = Ui_Label(screen, 164, 292, "");

    toggle_label.object = Ui_Button(screen, 180, 218, 166, "");
    wifi_toggle = lv_obj_get_parent(toggle_label.object);
    lv_obj_add_event_cb(wifi_toggle, ClickWifi, LV_EVENT_CLICKED, NULL);
    forget_label.object = Ui_Button(screen, 180, 274, 166, "");
    wifi_forget = lv_obj_get_parent(forget_label.object);
    lv_obj_add_event_cb(wifi_forget, ClickWifi, LV_EVENT_CLICKED, NULL);
    BuildConnectionLight(&wifi_light, screen);
}

void NetworkScreen_Refresh(void)
{
    NetworkStatus_t next;
    Network_Status(&next);
    if (network_state.phase != next.phase)
        lv_obj_invalidate(wifi_symbol);
    network_state = next;
    ShowConnectionLight(&wifi_light, next.phase == NETWORK_CONNECTING);
    if (!next.configured || lv_tick_elaps(forget_started_ms) >= FORGET_CONFIRM_MS)
        forget_armed = false;

    static const char *const phases[] = { // Состояние домашней сети по NetworkPhase_t
        [NETWORK_OFF] = "Выключен", [NETWORK_NEEDS_SETUP] = "Нет сети",
        [NETWORK_SETUP] = "Настройка", [NETWORK_CONNECTING] = "Подключение",
        [NETWORK_ONLINE] = "Подключен", [NETWORK_RETRY] = "Повтор подключения",
        [NETWORK_ERROR] = "Ошибка подключения"
    };
    Ui_Text(&wifi_status, "%s", next.configured ? phases[next.phase] : "Нет сети");
    if (next.configured) {
        Ui_Text(&toggle_label, next.enabled ? "Выключить" : "Включить");
        Ui_Text(&forget_label, forget_armed ? "Удалить сеть" : "Забыть сеть");
        lv_obj_set_style_text_color(forget_label.object, lv_color_hex(forget_armed ? WIFI_ALERT : MINT), 0);
        lv_obj_clear_flag(wifi_toggle, LV_OBJ_FLAG_HIDDEN);
        lv_obj_clear_flag(wifi_forget, LV_OBJ_FLAG_HIDDEN);
    }
    else {
        lv_obj_add_flag(wifi_toggle, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(wifi_forget, LV_OBJ_FLAG_HIDDEN);
    }
}

void NetworkSetupScreen_Build(lv_obj_t *screen)
{
    Ui_Label(screen, 39, 230, "Подключение");
    setup_status.object = Ui_Label(screen, 89, 260, "");
    ssid_label.object = Ui_Label(screen, 135, 320, "");
    key_label.object = Ui_Label(screen, 175, 320, "");
    portal_label.object = Ui_Label(screen, 215, 260, "");
    lv_obj_set_style_text_color(portal_label.object, lv_color_hex(MINT), 0);

    ap_button = lv_obj_get_parent(Ui_Button(screen, 180, USB_SETUP_AVAILABLE ? 137 : 166, 166, "Wi-Fi"));
    lv_obj_add_event_cb(ap_button, ClickSetup, LV_EVENT_CLICKED, NULL);
    if (USB_SETUP_AVAILABLE) {
        usb_button = lv_obj_get_parent(Ui_Button(screen, 180, 193, 166, "USB"));
        lv_obj_add_event_cb(usb_button, ClickSetup, LV_EVENT_CLICKED, NULL);
    }
    close_button = lv_obj_get_parent(Ui_Button(screen, 180, 278, 166, "Закрыть"));
    lv_obj_add_event_cb(close_button, ClickSetup, LV_EVENT_CLICKED, NULL);
    boot_hint = Ui_Label(screen, 265, 240, "Прошивка\nBOOT + RST");
    BuildConnectionLight(&setup_light, screen);
}

void NetworkSetupScreen_Refresh(void)
{
    NetworkStatus_t status;
    Network_Status(&status);
    if (status.setup_active || status.setup_failed)
        setup_requested = false;
    if (!status.setup_active && !cancel_pending)
        setup_closing = false;
    ShowConnectionLight(&setup_light, !setup_closing && (setup_requested || status.setup_connecting));

    if (status.setup_active || setup_requested || setup_closing) {
        lv_obj_add_flag(ap_button, LV_OBJ_FLAG_HIDDEN);
        if (usb_button)
            lv_obj_add_flag(usb_button, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(boot_hint, LV_OBJ_FLAG_HIDDEN);
        if (setup_closing)
            lv_obj_add_flag(close_button, LV_OBJ_FLAG_HIDDEN);
        else
            lv_obj_clear_flag(close_button, LV_OBJ_FLAG_HIDDEN);

        NetworkSetupInfo_t info;
        if (status.setup_active && !setup_closing && Network_SetupInfo(&info)) {
            Ui_Text(&setup_status, info.usb ? "USB" : "Wi-Fi");
            Ui_Text(&ssid_label, "%s", info.usb ? "" : info.ssid);
            if (info.usb)
                Ui_Text(&key_label, "");
            else
                Ui_Text(&key_label, "Ключ %s", info.key);
            lv_obj_set_y(portal_label.object, (info.usb ? 175 : 215) - 13);
            Ui_Text(&portal_label, "%s", info.host);
        }
        else {
            Ui_Text(&setup_status, setup_closing ? "Закрытие" : "Подготовка");
            ClearSetup();
        }
        return;
    }

    ClearSetup();
    Ui_Text(&setup_status, status.setup_failed ? "Ошибка" : "");
    lv_obj_clear_flag(ap_button, LV_OBJ_FLAG_HIDDEN);
    if (usb_button)
        lv_obj_clear_flag(usb_button, LV_OBJ_FLAG_HIDDEN);
    lv_obj_clear_flag(boot_hint, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(close_button, LV_OBJ_FLAG_HIDDEN);
}
