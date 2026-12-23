#include "network_screen.h"

#include <string.h>

#include "network.h"
#include "remote_settings.h"
#include "usb_setup.h"
#include "ui/widgets.h"

enum { FORGET_CONFIRM_MS = 8000 };
enum { LIGHT_DOTS = 3, LIGHT_FRAME_MS = 32, LIGHT_RADIUS = 165, LIGHT_CENTER = 180, LIGHT_HEAD_SIZE = 8 };
enum {
    SETUP_QR_SIZE = 116, // Размер матрицы в пикселях
    SETUP_QR_MARGIN = 16, // Белое поле вокруг матрицы в пикселях
    SETUP_QR_FRAME = SETUP_QR_SIZE + 2 * SETUP_QR_MARGIN
};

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

static lv_obj_t *ap_button, *usb_button, *close_button;

static lv_obj_t *portal_address, *portal_qr_frame, *portal_qr, *portal_show_address;
static Label_t setup_status, ssid_label, key_label, portal_label, portal_manual_label;
static char qr_payload[NETWORK_SETUP_QR_BYTES]; // Последнее содержимое QR по позиции байта
static bool setup_manual; // Пользователь переключился с QR на текст
static bool setup_requested, setup_started, setup_closing, cancel_pending;
static bool animation_enabled = true;
static ConnectionLight_t wifi_light, setup_light;
static lv_obj_t *remote_toggle_button, *remote_pair_button, *remote_qr_frame, *remote_qr;
static Label_t remote_heading, remote_toggle_text, remote_pair_text, remote_code_text;
static void (*remote_welcome_finish)(void); // Переход к следующему шагу знакомства
static bool remote_pair_requested; // Экран показывает результат запроса кода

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
        Ui_ThemeStyle(mark, UI_TONE_ACCENT, LV_PART_MAIN);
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
static void WifiSymbol(lv_draw_ctx_t *context, lv_point_t center, unsigned size, UiTone_t tone)
{
    lv_draw_arc_dsc_t wave;
    lv_draw_arc_dsc_init(&wave);
    wave.width = size < 30 ? 3 : 7;
    wave.rounded = true;
    wave.color = Ui_ThemeTone(tone);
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
    WifiSymbol(lv_event_get_draw_ctx(event), center, 51,
        network_state.phase == NETWORK_ONLINE ? UI_TONE_ACCENT : UI_TONE_MUTED);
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
    line.color = Ui_ThemeTone(UI_TONE_ACCENT);
    ConnectionLink_t link = (ConnectionLink_t)(uintptr_t)lv_event_get_user_data(event);
    if (link == CONNECTION_SETUP) {
        static const int handles[] = {-5, 6, -2}; // Смещение переключателя по ряду, пиксели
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
    else if (link == CONNECTION_MESSAGES) {
        lv_draw_rect_dsc_t envelope;
        lv_draw_rect_dsc_init(&envelope);
        envelope.bg_opa = LV_OPA_TRANSP;
        envelope.border_color = line.color;
        envelope.border_width = 2;
        envelope.radius = 4;
        lv_area_t bounds = {center.x - 13, center.y - 9, center.x + 13, center.y + 9};
        lv_draw_rect(context, &envelope, &bounds);
        lv_point_t left = {center.x - 10, center.y - 5};
        lv_point_t fold = {center.x, center.y + 2};
        lv_point_t right = {center.x + 10, center.y - 5};
        lv_draw_line(context, &line, &left, &fold);
        lv_draw_line(context, &line, &fold, &right);
    }
    else {
        center.y += 8;
        WifiSymbol(context, center, 20, UI_TONE_ACCENT);
    }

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
    lv_obj_add_event_cb(button, DrawLink, LV_EVENT_DRAW_MAIN_END, (void *)(uintptr_t)link);
}

/* Стертые строки LVGL остаются пустыми при повторном входе. */
static void ClearSetup(void)
{
    setup_manual = false;
    memset(qr_payload, 0, sizeof(qr_payload));
    if (portal_qr) {
        lv_qrcode_delete(portal_qr);
        portal_qr = NULL;
    }
    lv_obj_add_flag(portal_address, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(portal_qr_frame, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(portal_show_address, LV_OBJ_FLAG_HIDDEN);
    Ui_Text(&ssid_label, "");
    Ui_Text(&key_label, "");
    Ui_Text(&portal_label, "");
    memset(ssid_label.text, 0, sizeof(ssid_label.text));
    memset(key_label.text, 0, sizeof(key_label.text));
    memset(portal_label.text, 0, sizeof(portal_label.text));
}

/* Код следует за этапом и данными текущего сеанса. */
static bool UpdatePortalQr(const NetworkSetupInfo_t *info)
{
    char payload[NETWORK_SETUP_QR_BYTES]; // Строка подключения или адрес по позиции байта
    int bytes = Network_SetupQr(info, "", payload, sizeof(payload));
    if (!bytes)
        return false;
    if (portal_qr && !strcmp(qr_payload, payload))
        return true;
    if (!portal_qr) {
        portal_qr = lv_qrcode_create(portal_qr_frame, SETUP_QR_SIZE, lv_color_black(), lv_color_white());
        if (!portal_qr)
            return false;
        lv_obj_clear_flag(portal_qr, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_center(portal_qr);
    }
    memset(qr_payload, 0, sizeof(qr_payload));
    if (!lv_canvas_get_img(portal_qr)->data || lv_qrcode_update(portal_qr, payload, (uint32_t)bytes) != LV_RES_OK) {
        lv_qrcode_delete(portal_qr);
        portal_qr = NULL;
        return false;
    }
    memcpy(qr_payload, payload, (size_t)bytes + 1);
    return true;
}

static void ClickPortal(lv_event_t *event)
{
    (void)event;
    setup_manual = !setup_manual;
    NetworkSetupScreen_Refresh();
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
        NetworkScreen_Refresh();
        if (!network_state.configured)
            return;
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
    Ui_ThemeStyle(wifi_forget, UI_TONE_STATUS, LV_STATE_CHECKED);
    lv_obj_add_event_cb(wifi_forget, ClickWifi, LV_EVENT_CLICKED, NULL);
    BuildConnectionLight(&wifi_light, screen);
}

void NetworkScreen_Refresh(void)
{
    NetworkStatus_t next;
    Network_Status(&next);
    if (network_state.phase != next.phase)
        lv_obj_invalidate(wifi_symbol);
    if (!next.configured || lv_tick_elaps(forget_started_ms) >= FORGET_CONFIRM_MS ||
        memcmp(network_state.home_networks, next.home_networks, sizeof(next.home_networks)))
        forget_armed = false;
    network_state = next;
    ShowConnectionLight(&wifi_light, next.phase == NETWORK_CONNECTING);

    static const char *const phases[] = { // Состояние домашней сети по NetworkPhase_t
        [NETWORK_OFF] = "Выключен", [NETWORK_NEEDS_SETUP] = "Нет сети",
        [NETWORK_SETUP] = "Настройка", [NETWORK_CONNECTING] = "Подключение",
        [NETWORK_ONLINE] = "Подключен", [NETWORK_RETRY] = "Повтор подключения",
        [NETWORK_ERROR] = "Ошибка подключения"
    };
    Ui_Text(&wifi_status, "%s", next.configured ? phases[next.phase] : "Нет сети");
    if (next.configured) {
        unsigned saved = 0;
        for (unsigned slot = 0; slot < NETWORK_HOME_SLOTS; ++slot)
            saved += next.home_networks[slot][0] != '\0';
        const char *forget = saved > 1 ? "Забыть сети" : "Забыть сеть";
        if (forget_armed)
            forget = saved > 1 ? "Удалить все" : "Удалить сеть";
        Ui_Text(&toggle_label, next.enabled ? "Выключить" : "Включить");
        Ui_Text(&forget_label, "%s", forget);
        if (forget_armed)
            lv_obj_add_state(wifi_forget, LV_STATE_CHECKED);
        else
            lv_obj_clear_state(wifi_forget, LV_STATE_CHECKED);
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
    ssid_label.object = Ui_Label(screen, 91, 250, "");
    key_label.object = Ui_Label(screen, 116, 244, "");

    portal_label.object = Ui_Button(screen, 180, 206, 232, "");
    portal_address = lv_obj_get_parent(portal_label.object);
    lv_obj_set_size(portal_address, 232, 90);
    lv_obj_set_y(portal_address, 161);
    lv_obj_set_width(portal_label.object, 222);
    lv_obj_set_style_text_align(portal_label.object, LV_TEXT_ALIGN_CENTER, LV_PART_MAIN);
    lv_obj_align(portal_label.object, LV_ALIGN_TOP_MID, 0, 7);
    lv_obj_t *qr_hint = lv_label_create(portal_address);
    lv_label_set_text_static(qr_hint, "Показать QR");
    lv_obj_align(qr_hint, LV_ALIGN_BOTTOM_MID, 0, -6);
    lv_obj_add_event_cb(portal_address, ClickPortal, LV_EVENT_CLICKED, NULL);
    lv_obj_add_flag(portal_address, LV_OBJ_FLAG_HIDDEN);

    portal_qr_frame = lv_obj_create(screen);
    lv_obj_remove_style_all(portal_qr_frame);
    lv_obj_set_size(portal_qr_frame, SETUP_QR_FRAME, SETUP_QR_FRAME);
    lv_obj_align(portal_qr_frame, LV_ALIGN_TOP_MID, 0, 106);
    lv_obj_set_style_bg_color(portal_qr_frame, lv_color_white(), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(portal_qr_frame, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_clear_flag(portal_qr_frame, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(portal_qr_frame, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_event_cb(portal_qr_frame, ClickPortal, LV_EVENT_CLICKED, NULL);
    portal_manual_label.object = Ui_Button(screen, 180, 273, 188, "");
    portal_show_address = lv_obj_get_parent(portal_manual_label.object);
    lv_obj_set_height(portal_show_address, 30);
    lv_obj_set_y(portal_show_address, 258);
    lv_obj_add_event_cb(portal_show_address, ClickPortal, LV_EVENT_CLICKED, NULL);
    lv_obj_add_flag(portal_show_address, LV_OBJ_FLAG_HIDDEN);

    ap_button = lv_obj_get_parent(Ui_Button(screen, 180, USB_SETUP_AVAILABLE ? 137 : 166, 166, "Wi-Fi"));
    lv_obj_add_event_cb(ap_button, ClickSetup, LV_EVENT_CLICKED, NULL);
    if (USB_SETUP_AVAILABLE) {
        usb_button = lv_obj_get_parent(Ui_Button(screen, 180, 193, 166, "USB"));
        lv_obj_add_event_cb(usb_button, ClickSetup, LV_EVENT_CLICKED, NULL);
    }
    close_button = lv_obj_get_parent(Ui_Button(screen, 180, 317, 146, "Закрыть"));
    lv_obj_add_event_cb(close_button, ClickSetup, LV_EVENT_CLICKED, NULL);
    BuildConnectionLight(&setup_light, screen);
}

void NetworkSetupScreen_Refresh(void)
{
    NetworkStatus_t status;
    Network_Status(&status);
    if (status.setup_active || status.setup_failed || status.setup_conflict)
        setup_requested = false;
    if (!status.setup_active && !cancel_pending)
        setup_closing = false;
    ShowConnectionLight(&setup_light, !setup_closing && (setup_requested || status.setup_connecting));

    if (status.setup_active || setup_requested || setup_closing) {
        lv_obj_add_flag(ap_button, LV_OBJ_FLAG_HIDDEN);
        if (usb_button)
            lv_obj_add_flag(usb_button, LV_OBJ_FLAG_HIDDEN);
        if (setup_closing)
            lv_obj_add_flag(close_button, LV_OBJ_FLAG_HIDDEN);
        else
            lv_obj_clear_flag(close_button, LV_OBJ_FLAG_HIDDEN);

        NetworkSetupInfo_t info;
        if (status.setup_active && !setup_closing && Network_SetupInfo(&info)) {
            bool wifi = !info.usb && !info.phone_connected;
            if (!setup_manual && !UpdatePortalQr(&info))
                setup_manual = true;
            lv_obj_set_y(setup_status.object, 66 - 13);
            Ui_Text(&setup_status, "%s", wifi ? "Подключитесь к Wi-Fi" :
                info.usb ? "Откройте настройки" : "Нажмите уведомление\n«Войти в сеть»");
            if (!setup_manual) {
                Ui_Text(&ssid_label, "");
                Ui_Text(&key_label, "");
                Ui_Text(&portal_manual_label, "%s", wifi ? "Сеть и пароль" : "Показать адрес");
                lv_obj_add_flag(portal_address, LV_OBJ_FLAG_HIDDEN);
                lv_obj_clear_flag(portal_qr_frame, LV_OBJ_FLAG_HIDDEN);
                lv_obj_clear_flag(portal_show_address, LV_OBJ_FLAG_HIDDEN);
            } else {
                Ui_Text(&ssid_label, "%s", wifi ? info.ssid : "");
                Ui_Text(&key_label, wifi ? "Пароль %s" : "", info.key);
                lv_obj_set_height(portal_address, wifi ? 40 : 90);
                lv_obj_set_y(portal_address, wifi ? 181 : 161);
                if (wifi)
                    Ui_Text(&portal_label, "");
                else if (info.named)
                    Ui_Text(&portal_label, "%s\n%s", NETWORK_SETUP_NAME, info.host);
                else
                    Ui_Text(&portal_label, "%s", info.host);
                lv_obj_clear_flag(portal_address, LV_OBJ_FLAG_HIDDEN);
                lv_obj_add_flag(portal_qr_frame, LV_OBJ_FLAG_HIDDEN);
                lv_obj_add_flag(portal_show_address, LV_OBJ_FLAG_HIDDEN);
            }
        }
        else {
            lv_obj_set_y(setup_status.object, 89 - 13);
            Ui_Text(&setup_status, setup_closing ? "Закрытие" : "Подготовка");
            ClearSetup();
        }
        return;
    }

    ClearSetup();
    lv_obj_set_y(setup_status.object, 89 - 13);
    Ui_Text(&setup_status, status.setup_conflict ? "Повторите USB" : status.setup_failed ? "Ошибка" : "");
    lv_obj_clear_flag(ap_button, LV_OBJ_FLAG_HIDDEN);
    if (usb_button)
        lv_obj_clear_flag(usb_button, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(close_button, LV_OBJ_FLAG_HIDDEN);
}

static void RemoteToggle(lv_event_t *event)
{
    (void)event;
    if (remote_welcome_finish) {
        remote_welcome_finish();
        return;
    }
    RemoteSettings_SetEnabled(!RemoteSettings_Enabled());
    remote_pair_requested = false;
    RemoteAccessScreen_Refresh();
}

static void RemotePair(lv_event_t *event)
{
    (void)event;
    if (remote_welcome_finish && !RemoteSettings_Enabled()) {
        RemoteSettings_SetEnabled(true);
        remote_pair_requested = false;
    } else {
        RemoteSettings_RequestPair();
        remote_pair_requested = true;
    }
    RemoteAccessScreen_Refresh();
}

void RemoteAccessScreen_Build(lv_obj_t *screen)
{
    Ui_Label(screen, 54, 250, "Удалённый доступ");
    remote_heading.object = Ui_Label(screen, 113, 250, "");
    remote_code_text.object = Ui_Label(screen, 259, 248, "");
    remote_pair_text.object = Ui_Button(screen, 180, 177, 220, "Привязать");
    remote_pair_button = lv_obj_get_parent(remote_pair_text.object);
    lv_obj_add_event_cb(remote_pair_button, RemotePair, LV_EVENT_CLICKED, NULL);
    remote_toggle_text.object = Ui_Button(screen, 180, 302, 162, "");
    remote_toggle_button = lv_obj_get_parent(remote_toggle_text.object);
    lv_obj_add_event_cb(remote_toggle_button, RemoteToggle, LV_EVENT_CLICKED, NULL);
    remote_qr_frame = lv_obj_create(screen);
    lv_obj_remove_style_all(remote_qr_frame);
    lv_obj_set_size(remote_qr_frame, 150, 150);
    lv_obj_align(remote_qr_frame, LV_ALIGN_TOP_MID, 0, 89);
    lv_obj_set_style_bg_color(remote_qr_frame, lv_color_white(), 0);
    lv_obj_set_style_bg_opa(remote_qr_frame, LV_OPA_COVER, 0);
    lv_obj_clear_flag(remote_qr_frame, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(remote_qr_frame, LV_OBJ_FLAG_HIDDEN);
}

void RemoteAccessScreen_Refresh(void)
{
    char code[REMOTE_PAIR_CODE_BYTES]; // Код доступа по позиции символа
    RemotePairStatus_t status = RemoteSettings_PairStatus(code);
    bool configured = RemoteSettings_Available();
    bool enabled = configured && RemoteSettings_Enabled();
    bool ready = enabled && remote_pair_requested && status == REMOTE_PAIR_READY;
    if (ready && !remote_qr) {
        static const char welcome_query[] = "&register=1"; // Режим регистрации в браузере знакомства
        char url[REMOTE_PAIR_LINK_BYTES + sizeof(welcome_query) - 1]; // Ссылка привязки по позиции байта
        if (RemoteSettings_PairLink(url, REMOTE_PAIR_LINK_BYTES)) {
            if (remote_welcome_finish)
                strcat(url, welcome_query);
            remote_qr = lv_qrcode_create(remote_qr_frame, 120, lv_color_black(), lv_color_white());
            if (remote_qr && lv_canvas_get_img(remote_qr)->data &&
                    lv_qrcode_update(remote_qr, url, strlen(url)) == LV_RES_OK)
                lv_obj_center(remote_qr);
            else if (remote_qr) {
                lv_qrcode_delete(remote_qr);
                remote_qr = NULL;
            }
        }
    } else if (!ready && remote_qr) {
        lv_qrcode_delete(remote_qr);
        remote_qr = NULL;
    }
    if (remote_qr)
        lv_obj_clear_flag(remote_qr_frame, LV_OBJ_FLAG_HIDDEN);
    else
        lv_obj_add_flag(remote_qr_frame, LV_OBJ_FLAG_HIDDEN);
    const char *heading = !configured ? "Доступ не настроен" : !enabled ? "Доступ выключен" :
        !remote_pair_requested ? "Доступ включён" : status == REMOTE_PAIR_WAIT ? "Получение кода" :
        status == REMOTE_PAIR_FAILED ? "Ошибка подключения" :
        status == REMOTE_PAIR_BOUND ? "Доступ привязан" : ready ? "" : "Код истёк";
    Ui_Text(&remote_heading, "%s", heading);
    Ui_Text(&remote_code_text, "%s", ready ? code : "");
    if ((enabled && !ready && status != REMOTE_PAIR_WAIT) ||
        (remote_welcome_finish && configured && !enabled))
        lv_obj_clear_flag(remote_pair_button, LV_OBJ_FLAG_HIDDEN);
    else
        lv_obj_add_flag(remote_pair_button, LV_OBJ_FLAG_HIDDEN);
    Ui_Text(&remote_pair_text, "%s", !enabled ? "Включить" : status == REMOTE_PAIR_BOUND ? "Привязать снова" :
        remote_pair_requested ? "Повторить" : "Привязать");
    if (configured || remote_welcome_finish)
        lv_obj_clear_flag(remote_toggle_button, LV_OBJ_FLAG_HIDDEN);
    else
        lv_obj_add_flag(remote_toggle_button, LV_OBJ_FLAG_HIDDEN);
    Ui_Text(&remote_toggle_text, "%s", remote_welcome_finish ? "Позже" : enabled ? "Выключить" : "Включить");
}

void RemoteAccessScreen_SetWelcome(void (*finish)(void))
{
    if (remote_qr && !!remote_welcome_finish != !!finish) {
        lv_qrcode_delete(remote_qr);
        remote_qr = NULL;
    }
    remote_welcome_finish = finish;
    if (remote_toggle_button)
        RemoteAccessScreen_Refresh();
}

void RemoteAccessScreen_Leave(void)
{
    remote_pair_requested = false;
    remote_welcome_finish = NULL;
}
