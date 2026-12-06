#include "music_login_screen.h"

#include <string.h>
#include "hosted_music.h"
#include "ui/media_layout.h"
#include "ui/widgets.h"
#include "ui/player_source_art.inc"

static lv_obj_t *chooser, *details, *brand, *provider_name, *frame, *code, *retry;
static Label_t message, instruction, retry_label;
static MusicOrigin_t provider;
static HostedMusicLoginStatus_t rendered;
static bool rendered_once;
static char rendered_url[HOSTED_MUSIC_LOGIN_URL_BYTES]; // Последняя ссылка визуализированного QR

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

/* Выбор сервиса передает запрос сетевой задаче. */
static void Begin(lv_event_t *event)
{
    if (lv_event_get_current_target(event) == retry && rendered == HOSTED_LOGIN_CONNECTED) {
        MusicLoginScreen_Back();
        return;
    }
    if (lv_event_get_current_target(event) != retry)
        provider = (MusicOrigin_t)(uintptr_t)lv_event_get_user_data(event);
    lv_img_set_src(brand, ProviderIcon(provider));
    lv_label_set_text_static(provider_name, ProviderName(provider));
    Show(chooser, false);
    Show(details, true);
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

void MusicLoginScreen_Build(lv_obj_t *screen)
{
    chooser = MediaShape(screen, 0, 0, 360, 360, 0, MEDIA_BACKGROUND);
    MediaLabel(Ui_Label(chooser, 70, 258, "Сервисы"), &petbox_ui_title_font, MEDIA_TEXT);
    Service(chooser, 127, MUSIC_ORIGIN_YANDEX);
    Service(chooser, 191, MUSIC_ORIGIN_VK);

    details = MediaShape(screen, 0, 0, 360, 360, 0, MEDIA_BACKGROUND);
    lv_obj_t *header = MediaShape(details, 48, 52, 264, 28, 0, MEDIA_BACKGROUND);
    Brand(header, MUSIC_ORIGIN_YANDEX, &brand, &provider_name);
    frame = lv_obj_create(details);
    lv_obj_remove_style_all(frame);
    lv_obj_set_size(frame, 160, 160);
    lv_obj_set_pos(frame, 100, 91);
    lv_obj_set_style_bg_color(frame, lv_color_white(), 0);
    lv_obj_set_style_bg_opa(frame, LV_OPA_COVER, 0);
    lv_obj_clear_flag(frame, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    message.object = Ui_Label(details, 160, 270, "");
    instruction.object = Ui_Label(details, 191, 270, "");
    MediaLabel(message.object, &petbox_ui_font, MEDIA_TEXT);
    MediaLabel(instruction.object, &petbox_ui_font, MEDIA_MUTED);
    retry_label.object = Ui_Button(details, 180, 246, 176, "");
    retry = lv_obj_get_parent(retry_label.object);
    lv_obj_add_event_cb(retry, Begin, LV_EVENT_CLICKED, NULL);
    Show(details, false);
}

static bool RenderQr(const char *url)
{
    strcpy(rendered_url, url);
    if (!code) {
        code = lv_qrcode_create(frame, 132, lv_color_black(), lv_color_white());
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
    if (!details || lv_obj_has_flag(details, LV_OBJ_FLAG_HIDDEN))
        return;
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
    Show(frame, waiting);
    lv_obj_set_y(message.object, (waiting ? 269 : 160) - 13);
    lv_obj_set_y(instruction.object, (waiting ? 299 : 191) - 13);
    const char *caption = "Готовлю QR", *hint = "", *action = NULL;
    switch (status) {
    case HOSTED_LOGIN_IDLE:
        caption = "Сервисы недоступны";
        hint = "Проверьте подключение";
        action = "Повторить";
        break;
    case HOSTED_LOGIN_WAITING:
        caption = "Войдите на телефоне";
        hint = "Жду подтверждения";
        break;
    case HOSTED_LOGIN_CONNECTED:
        caption = "Аккаунт подключён";
        action = "Готово";
        break;
    case HOSTED_LOGIN_EXPIRED:
        caption = "Вход не завершён";
        hint = "Срок действия QR истёк";
        action = "Новый QR";
        break;
    case HOSTED_LOGIN_UNAVAILABLE:
        caption = "Вход по QR недоступен";
        break;
    case HOSTED_LOGIN_FAILED:
        caption = "Не удалось подключиться";
        action = "Повторить";
        break;
    default:
        break;
    }
    Ui_Text(&message, "%s", caption);
    if (waiting && *user_code)
        Ui_Text(&instruction, "Код %s", user_code);
    else
        Ui_Text(&instruction, "%s", hint);
    Show(retry, action != NULL);
    if (action)
        Ui_Text(&retry_label, "%s", action);
}

bool MusicLoginScreen_Back(void)
{
    if (!details || lv_obj_has_flag(details, LV_OBJ_FLAG_HIDDEN))
        return false;
    MusicLoginScreen_Leave();
    return true;
}

void MusicLoginScreen_Leave(void)
{
    HostedMusic_LoginCancel();
    Show(details, false);
    Show(chooser, true);
    if (code) {
        lv_qrcode_delete(code);
        code = NULL;
    }
}
