#include "music_login_screen.h"

#include <string.h>
#include "hosted_music.h"
#include "ui/media_layout.h"
#include "ui/widgets.h"
#include "ui/player_source_art.inc"

static lv_obj_t *chooser, *details, *brand, *provider_name, *frame, *code, *retry, *disconnect;
static lv_obj_t *chooser_title, *welcome_skip, *welcome_next; // Заголовок и выход из выбора сервисов
static void (*finish_welcome)(void); // Переход к практике из знакомства
static lv_obj_t *keypad, *keypad_caption;
static lv_obj_t *checking_spinner; // Индикатор появляется только при проверке кода
static lv_obj_t *waiting_dots; // Индикатор активного ожидания на экране QR
static Label_t message, instruction, retry_label;
static MusicOrigin_t provider;
static HostedMusicLoginStatus_t rendered;
static bool rendered_once;
static bool confirming, disconnecting; // Подтверждение и выполнение отключения
static bool closing; // Экран входа затухает перед возвратом к сервисам
static lv_opa_t fade_progress; // Положение перехода между сервисами и входом
static char rendered_url[HOSTED_MUSIC_LOGIN_URL_BYTES]; // Последняя ссылка визуализированного QR
enum {
    LOGIN_QR_FRAME = 220, LOGIN_QR_SIZE = 196, // Белая область и QR, пикс.
    LOGIN_FADE_MS = 180, // Длительность перехода, мс
    WAIT_DOT_MS = 500, WAIT_DOT_STEPS = 3, // Время фазы, мс, и количество фаз
    LOGIN_DIGITS = 6, // Длина кода VK, цифр
    KEY_DELETE = 10, KEY_SEND, KEY_COUNT,
};
static lv_obj_t *keys[KEY_COUNT]; // Клавиши по цифре или действию
static lv_obj_t *slots[LOGIN_DIGITS]; // Цифры кода слева направо
static char digits[LOGIN_DIGITS + 1]; // Код по позиции цифры
static unsigned digit_count; // Число введённых цифр

static const char *ProviderName(MusicOrigin_t origin)
{
    return origin == MUSIC_ORIGIN_YANDEX ? "Яндекс Музыка" : "VK Музыка";
}

static const lv_img_dsc_t *ProviderIcon(MusicOrigin_t origin)
{
    return origin == MUSIC_ORIGIN_YANDEX ? &player_yandex : &player_vk;
}

static void Show(lv_obj_t *object, bool visible)
{
    if (visible)
        lv_obj_clear_flag(object, LV_OBJ_FLAG_HIDDEN);
    else
        lv_obj_add_flag(object, LV_OBJ_FLAG_HIDDEN);
}

static void ClearDigits(void)
{
    memset(digits, 0, sizeof(digits));
    digit_count = 0;
}

static void SetKeyEnabled(lv_obj_t *key, bool enabled)
{
    lv_obj_t *label = lv_obj_get_child(key, 0);
    if (enabled) {
        lv_obj_clear_state(key, LV_STATE_DISABLED);
        lv_obj_clear_state(label, LV_STATE_DISABLED);
    } else {
        lv_obj_add_state(key, LV_STATE_DISABLED);
        lv_obj_add_state(label, LV_STATE_DISABLED);
    }
}

static void DrawDigits(bool editing)
{
    for (unsigned index = 0; index < LOGIN_DIGITS; ++index) {
        char value[] = { index < digit_count ? digits[index] : '-', 0 };
        lv_label_set_text(slots[index], value);
    }
    for (unsigned digit = 0; digit < 10; ++digit)
        SetKeyEnabled(keys[digit], editing && digit_count < LOGIN_DIGITS);
    SetKeyEnabled(keys[KEY_DELETE], editing && digit_count != 0);
    SetKeyEnabled(keys[KEY_SEND], editing && digit_count == LOGIN_DIGITS);
}

/* Цифры хранятся на экране до отправки или ухода с него. */
static void KeyPressed(lv_event_t *event)
{
    if (closing || (rendered != HOSTED_LOGIN_CODE_REQUIRED && rendered != HOSTED_LOGIN_CODE_WRONG) ||
        lv_obj_has_state(lv_event_get_current_target(event), LV_STATE_DISABLED))
        return;
    unsigned key = (uintptr_t)lv_event_get_user_data(event);
    if (key == KEY_SEND) {
        if (digit_count == LOGIN_DIGITS && HostedMusic_LoginSubmitCode(digits)) {
            ClearDigits();
            DrawDigits(false);
            MusicLoginScreen_Refresh();
        }
        return;
    }
    if (key == KEY_DELETE) {
        if (digit_count)
            digits[--digit_count] = 0;
    } else if (digit_count < LOGIN_DIGITS) {
        digits[digit_count++] = '0' + key;
    }
    DrawDigits(true);
}

/* Три столбца клавиш помещаются в нижней части круглого дисплея. */
static void BuildKeypad(void)
{
    keypad = MediaShape(details, 0, 60, 360, 272, 0, MEDIA_BACKGROUND);
    lv_obj_set_style_bg_opa(keypad, LV_OPA_TRANSP, 0);
    keypad_caption = Ui_Label(keypad, 11, 272, "");
    MediaLabel(keypad_caption, &petbox_ui_font, MEDIA_TEXT);
    for (unsigned index = 0; index < LOGIN_DIGITS; ++index) {
        slots[index] = lv_label_create(keypad);
        MediaLabel(slots[index], &petbox_ui_title_font, MEDIA_TEXT);
        lv_obj_set_style_text_align(slots[index], LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_set_width(slots[index], 24);
        lv_obj_set_pos(slots[index], 88 + 32 * index, 25);
    }
    static const uint8_t layout[KEY_COUNT] = {
        1, 2, 3, 4, 5, 6, 7, 8, 9, KEY_DELETE, 0, KEY_SEND
    }; // Клавиша по позиции на клавиатуре
    static const char *const labels[KEY_COUNT] = {
        "0", "1", "2", "3", "4", "5", "6", "7", "8", "9", LV_SYMBOL_BACKSPACE, LV_SYMBOL_OK
    }; // Подпись по цифре или действию
    for (unsigned index = 0; index < KEY_COUNT; ++index) {
        unsigned key = layout[index];
        bool primary = key == KEY_SEND;
        lv_obj_t *button = MediaShape(keypad, 86 + 69 * (index % 3), 59 + 54 * (index / 3), 50, 50, 25,
            primary ? MEDIA_ACCENT : MEDIA_SELECTED);
        keys[key] = button;
        lv_obj_add_flag(button, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_style_bg_opa(button, LV_OPA_80, LV_STATE_PRESSED);
        MediaStyle(button, MEDIA_SURFACE, LV_STYLE_BG_COLOR, LV_STATE_DISABLED);
        lv_obj_add_event_cb(button, KeyPressed, LV_EVENT_CLICKED, (void *)(uintptr_t)key);
        lv_obj_t *label = lv_label_create(button);
        MediaLabel(label, key < 10 ? &petbox_ui_title_font : LV_FONT_DEFAULT,
            primary ? MEDIA_ON_ACCENT : MEDIA_TEXT);
        MediaStyle(label, MEDIA_MUTED, LV_STYLE_TEXT_COLOR, LV_STATE_DISABLED);
        lv_label_set_text_static(label, labels[key]);
        lv_obj_center(label);
    }
}

static void SetFadeProgress(void *object, int32_t progress)
{
    (void)object;
    fade_progress = progress;
    lv_obj_set_style_opa(chooser, LV_MAX(0, LV_OPA_COVER - 2 * progress), 0);
    lv_obj_set_style_opa(details, LV_MAX(0, 2 * progress - LV_OPA_COVER), 0);
}

static void SetChecking(bool visible)
{
    if (visible && !checking_spinner) {
        checking_spinner = lv_spinner_create(details, 900, 85);
        lv_obj_set_size(checking_spinner, 46, 46);
        lv_obj_align(checking_spinner, LV_ALIGN_CENTER, 0, -22);
        lv_obj_set_style_arc_width(checking_spinner, 4, LV_PART_MAIN);
        lv_obj_set_style_arc_width(checking_spinner, 4, LV_PART_INDICATOR);
        MediaStyle(checking_spinner, MEDIA_SELECTED, LV_STYLE_ARC_COLOR, LV_PART_MAIN);
        MediaStyle(checking_spinner, MEDIA_ACCENT, LV_STYLE_ARC_COLOR, LV_PART_INDICATOR);
        lv_obj_clear_flag(checking_spinner, LV_OBJ_FLAG_CLICKABLE);
    } else if (!visible && checking_spinner) {
        lv_obj_del(checking_spinner);
        checking_spinner = NULL;
    }
}

static void SetDots(void *object, int32_t step)
{
    static const char *const dots[WAIT_DOT_STEPS] = { ".", "..", "..." }; // Точки по фазе ожидания
    lv_label_set_text_static(object, dots[step / WAIT_DOT_MS]);
}

static void SetQrWaiting(bool visible)
{
    if (visible && lv_obj_has_flag(waiting_dots, LV_OBJ_FLAG_HIDDEN)) {
        lv_anim_t animation;
        lv_anim_init(&animation);
        lv_anim_set_var(&animation, waiting_dots);
        lv_anim_set_exec_cb(&animation, SetDots);
        lv_anim_set_values(&animation, 0, WAIT_DOT_STEPS * WAIT_DOT_MS - 1);
        lv_anim_set_time(&animation, WAIT_DOT_STEPS * WAIT_DOT_MS);
        lv_anim_set_repeat_count(&animation, LV_ANIM_REPEAT_INFINITE);
        lv_anim_start(&animation);
    } else if (!visible) {
        lv_anim_del(waiting_dots, SetDots);
    }
    Show(waiting_dots, visible);
}

static void HideDetails(void)
{
    SetChecking(false);
    SetQrWaiting(false);
    ClearDigits();
    if (keypad) {
        DrawDigits(false);
        Show(keypad, false);
    }
    Show(details, false);
    if (code) {
        lv_qrcode_delete(code);
        code = NULL;
    }
    closing = false;
}

/* Общий фон остается видимым между затуханием и появлением содержимого. */
static void FadeReady(lv_anim_t *animation)
{
    (void)animation;
    if (closing)
        HideDetails();
    else
        Show(chooser, false);
}

static void FadeDetails(lv_opa_t from, lv_opa_t to)
{
    lv_anim_t animation;
    lv_anim_init(&animation);
    lv_anim_set_var(&animation, details);
    lv_anim_set_exec_cb(&animation, SetFadeProgress);
    lv_anim_set_values(&animation, from, to);
    lv_anim_set_time(&animation, LOGIN_FADE_MS);
    lv_anim_set_path_cb(&animation, lv_anim_path_ease_in_out);
    lv_anim_set_ready_cb(&animation, FadeReady);
    lv_anim_start(&animation);
}

static void Disconnect(lv_event_t *event)
{
    (void)event;
    if (closing)
        return;
    if (confirming || disconnecting) {
        confirming = false;
        disconnecting = HostedMusic_Disconnect(provider);
    } else {
        confirming = true;
    }
    rendered_once = false;
    MusicLoginScreen_Refresh();
}

/* Выбор сервиса передает запрос сетевой задаче. */
static void Begin(lv_event_t *event)
{
    if (closing)
        return;
    if (lv_event_get_current_target(event) == retry) {
        if (confirming || rendered == HOSTED_LOGIN_CONNECTED ||
            (finish_welcome && (rendered == HOSTED_LOGIN_UNAVAILABLE ||
                (rendered == HOSTED_LOGIN_IDLE && !HostedMusic_Configured())))) {
            MusicLoginScreen_Back();
            return;
        }
        if (disconnecting) {
            Disconnect(event);
            return;
        }
    } else {
        if (!lv_obj_has_flag(details, LV_OBJ_FLAG_HIDDEN))
            return;
        provider = (MusicOrigin_t)(uintptr_t)lv_event_get_user_data(event);
        lv_img_set_src(brand, ProviderIcon(provider));
        lv_label_set_text_static(provider_name, ProviderName(provider));
        Show(details, true);
        FadeDetails(LV_OPA_TRANSP, LV_OPA_COVER);
    }
    HostedMusic_LoginStart(provider);
    rendered_once = false;
    rendered_url[0] = 0;
    MusicLoginScreen_Refresh();
}

static void Brand(lv_obj_t *parent, MusicOrigin_t origin, lv_obj_t **image, lv_obj_t **name)
{
    lv_obj_t *row = lv_obj_create(parent);
    lv_obj_remove_style_all(row);
    lv_obj_set_size(row, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(row, 10, 0);
    lv_obj_center(row);
    lv_obj_clear_flag(row, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    *image = lv_img_create(row);
    lv_img_set_src(*image, ProviderIcon(origin));
    *name = lv_label_create(row);
    MediaLabel(*name, &petbox_ui_font, MEDIA_TEXT);
    lv_label_set_text_static(*name, ProviderName(origin));
}

static void Service(lv_obj_t *parent, int y, MusicOrigin_t origin)
{
    lv_obj_t *button = MediaShape(parent, 57, y, 246, 48, 22, MEDIA_SELECTED);
    lv_obj_t *image, *name;
    Brand(button, origin, &image, &name);
    lv_obj_add_flag(button, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(button, Begin, LV_EVENT_CLICKED, (void *)(uintptr_t)origin);
}

static void ContinueWelcome(lv_event_t *event)
{
    (void)event;
    if (finish_welcome && lv_obj_has_flag(details, LV_OBJ_FLAG_HIDDEN))
        finish_welcome();
}

void MusicLoginScreen_Build(lv_obj_t *screen)
{
    chooser = MediaShape(screen, 0, 0, 360, 360, 0, MEDIA_BACKGROUND);
    chooser_title = Ui_Label(chooser, 70, 276, "Сервисы");
    MediaLabel(chooser_title, &petbox_ui_title_font, MEDIA_TEXT);
    Service(chooser, 127, MUSIC_ORIGIN_YANDEX);
    Service(chooser, 191, MUSIC_ORIGIN_VK);
    lv_obj_t *skip_label = Ui_Button(chooser, 180, 287, 146, "Пропустить");
    welcome_skip = lv_obj_get_parent(skip_label);
    lv_obj_set_style_bg_opa(welcome_skip, LV_OPA_TRANSP, LV_PART_MAIN);
    MediaLabel(skip_label, &petbox_ui_font, MEDIA_TEXT);
    lv_obj_add_event_cb(welcome_skip, ContinueWelcome, LV_EVENT_CLICKED, NULL);
    welcome_next = MediaWelcomeNext(chooser);
    lv_obj_add_event_cb(welcome_next, ContinueWelcome, LV_EVENT_CLICKED, NULL);
    Show(welcome_skip, false);
    Show(welcome_next, false);

    details = MediaShape(screen, 0, 0, 360, 360, 0, MEDIA_BACKGROUND);
    lv_obj_add_flag(details, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_t *header = MediaShape(details, 48, 30, 264, 28, 0, MEDIA_BACKGROUND);
    Brand(header, MUSIC_ORIGIN_YANDEX, &brand, &provider_name);
    frame = lv_obj_create(details);
    lv_obj_remove_style_all(frame);
    lv_obj_set_size(frame, LOGIN_QR_FRAME, LOGIN_QR_FRAME);
    lv_obj_align(frame, LV_ALIGN_TOP_MID, 0, 64);
    lv_obj_set_style_bg_color(frame, lv_color_white(), 0);
    lv_obj_set_style_bg_opa(frame, LV_OPA_COVER, 0);
    lv_obj_clear_flag(frame, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    message.object = Ui_Label(details, 160, 270, "");
    instruction.object = Ui_Label(details, 191, 270, "");
    waiting_dots = Ui_Label(details, 335, 72, ".");
    MediaLabel(message.object, &petbox_ui_font, MEDIA_TEXT);
    MediaLabel(instruction.object, &petbox_ui_font, MEDIA_MUTED);
    MediaLabel(waiting_dots, &petbox_ui_title_font, MEDIA_MUTED);
    Show(waiting_dots, false);
    retry_label.object = Ui_Button(details, 180, 246, 176, "");
    retry = lv_obj_get_parent(retry_label.object);
    lv_obj_add_event_cb(retry, Begin, LV_EVENT_CLICKED, NULL);
    disconnect = lv_obj_get_parent(Ui_Button(details, 180, 297, 176, "Отключить"));
    lv_obj_add_event_cb(disconnect, Disconnect, LV_EVENT_CLICKED, NULL);
    Show(disconnect, false);
    Show(details, false);
}

void MusicLoginScreen_SetWelcome(void (*finish)(void))
{
    finish_welcome = finish;
    lv_label_set_text_static(chooser_title, finish ? "Настройте сервисы" : "Сервисы");
    if (!finish) {
        Show(welcome_skip, false);
        Show(welcome_next, false);
    }
    MusicLoginScreen_Refresh();
}

static bool RenderQr(const char *url)
{
    strcpy(rendered_url, url);
    if (!code) {
        code = lv_qrcode_create(frame, LOGIN_QR_SIZE, lv_color_black(), lv_color_white());
        if (!code)
            return false;
        lv_obj_center(code);
    }
    if (!lv_canvas_get_img(code)->data || lv_qrcode_update(code, url, strlen(url)) != LV_RES_OK)
        return false;
    return true;
}

void MusicLoginScreen_Refresh(void)
{
    if (!details || closing)
        return;
    if (lv_obj_has_flag(details, LV_OBJ_FLAG_HIDDEN)) {
        if (finish_welcome) {
            bool yandex = false, vk = false;
            HostedMusic_Account(MUSIC_ORIGIN_YANDEX, &yandex);
            HostedMusic_Account(MUSIC_ORIGIN_VK, &vk);
            Show(welcome_skip, !yandex && !vk);
            Show(welcome_next, yandex || vk);
        }
        return;
    }
    char url[HOSTED_MUSIC_LOGIN_URL_BYTES]; // Ссылка по позиции байта
    char user_code[HOSTED_MUSIC_LOGIN_CODE_BYTES]; // Код входа по позиции символа
    HostedMusicLoginStatus_t status = HostedMusic_LoginCopy(url, sizeof(url), user_code, sizeof(user_code));
    if (rendered_once && status == rendered &&
            (status != HOSTED_LOGIN_WAITING || !strcmp(rendered_url, url)))
        return;
    rendered_once = true;
    rendered = status;
    if (status == HOSTED_LOGIN_WAITING && !RenderQr(url))
        status = HOSTED_LOGIN_FAILED;
    bool waiting = status == HOSTED_LOGIN_WAITING;
    bool editing = status == HOSTED_LOGIN_CODE_REQUIRED || status == HOSTED_LOGIN_CODE_WRONG;
    bool checking = status == HOSTED_LOGIN_CODE_SUBMITTING;
    SetChecking(checking);
    SetQrWaiting(waiting);
    Show(frame, waiting);
    Show(message.object, !editing);
    Show(instruction.object, !editing && !checking);
    if (editing) {
        if (!keypad)
            BuildKeypad();
        ClearDigits();
        DrawDigits(true);
        lv_label_set_text_static(keypad_caption, status == HOSTED_LOGIN_CODE_WRONG ?
            "Неверный код" : "Введите код с телефона");
        Show(keypad, true);
        Show(retry, false);
        Show(disconnect, false);
        return;
    }
    if (keypad && !lv_obj_has_flag(keypad, LV_OBJ_FLAG_HIDDEN)) {
        ClearDigits();
        DrawDigits(false);
        Show(keypad, false);
    }
    lv_obj_set_y(message.object, (waiting ? 300 : checking ? 208 : 160) - 13);
    lv_obj_set_y(instruction.object, (waiting ? 323 : 191) - 13);
    const char *caption = "Готовлю QR", *hint = "", *action = NULL;
    switch (status) {
    case HOSTED_LOGIN_CODE_SUBMITTING:
        caption = "Проверяю код";
        break;
    case HOSTED_LOGIN_IDLE:
        caption = "Сервисы недоступны";
        hint = "Проверьте подключение";
        action = "Повторить";
        if (finish_welcome && !HostedMusic_Configured()) {
            caption = "Нужен музыкальный сервер";
            hint = "В локальной настройке";
            action = "К сервисам";
        }
        break;
    case HOSTED_LOGIN_WAITING:
        caption = "Сканируйте и подождите";
        hint = "Жду подтверждения";
        break;
    case HOSTED_LOGIN_CONNECTED:
        caption = confirming ? "Отключить аккаунт?" : "Аккаунт подключён";
        action = confirming ? "Отмена" : "Готово";
        break;
    case HOSTED_LOGIN_DISCONNECTED:
        caption = "Аккаунт отключён";
        action = "Подключить";
        disconnecting = false;
        break;
    case HOSTED_LOGIN_EXPIRED:
        caption = "Вход не завершён";
        hint = "Срок действия QR истёк";
        action = "Новый QR";
        break;
    case HOSTED_LOGIN_UNAVAILABLE:
        caption = "Вход по QR недоступен";
        if (provider == MUSIC_ORIGIN_YANDEX)
            hint = "Вход через веб-портал";
        if (finish_welcome)
            action = "К сервисам";
        break;
    case HOSTED_LOGIN_FAILED:
        caption = "Не удалось подключиться";
        action = "Повторить";
        break;
    default:
        break;
    }
    if (disconnecting) {
        caption = status == HOSTED_LOGIN_LOADING ? "Отключаю аккаунт" : "Не удалось отключить";
        hint = "";
        action = status == HOSTED_LOGIN_LOADING ? NULL : "Повторить";
    }
    Ui_Text(&message, "%s", caption);
    if (waiting && *user_code)
        Ui_Text(&instruction, "Код %s", user_code);
    else
        Ui_Text(&instruction, "%s", hint);
    Show(retry, action != NULL);
    Show(disconnect, status == HOSTED_LOGIN_CONNECTED && !disconnecting);
    if (action)
        Ui_Text(&retry_label, "%s", action);
}

bool MusicLoginScreen_Back(void)
{
    if (!details || lv_obj_has_flag(details, LV_OBJ_FLAG_HIDDEN))
        return false;
    if (closing || (disconnecting && rendered == HOSTED_LOGIN_LOADING))
        return true;
    if (confirming) {
        confirming = false;
        rendered_once = false;
        MusicLoginScreen_Refresh();
        return true;
    }
    HostedMusic_LoginCancel();
    disconnecting = false;
    closing = true;
    Show(chooser, true);
    FadeDetails(fade_progress, LV_OPA_TRANSP);
    return true;
}

void MusicLoginScreen_Leave(void)
{
    if (!closing && (!disconnecting || rendered != HOSTED_LOGIN_LOADING))
        HostedMusic_LoginCancel();
    confirming = disconnecting = false;
    lv_anim_del(details, SetFadeProgress);
    SetFadeProgress(details, LV_OPA_TRANSP);
    HideDetails();
    Show(chooser, true);
}
