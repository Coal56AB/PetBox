#include "welcome_screen.h"
#include "widgets.h"

#include <string.h>

typedef struct {
    const char *title; // Название шага
    const char *help;  // Действие или порядок подключения
    const char *ready; // Подтверждение готовности
    const char *open;  // Подпись перехода к настройке
} WelcomeCopy_t;

static const WelcomeCopy_t steps[] = { // Содержание по WelcomeStep_t
    [WELCOME_START] = {"Привет!", "Дадим мне имя\nи подключим Wi-Fi,\nголос и музыку.", NULL, NULL},
    [WELCOME_NAME] = {"Имя колонки", "Как меня назвать?", "Имя сохранено.", "Ввести имя"},
    [WELCOME_WIFI] = {"Wi-Fi", "Выберите сеть\nс телефона. Для возврата\nсмахните вправо.", "Сеть сохранена.", "Подключить"},
    [WELCOME_CLOCK] = {"Дата и время", "Проверьте время\nи часовой пояс.", "Время задано.", "Настроить"},
    [WELCOME_VOICE] = {"Голос", "Адрес и ключ шлюза\nсохраните в файлах карты\nVOICE.URL и VOICE.KEY.\nВключите колонку снова.", "Голос отвечает.\nДля вызова скажите\nПривет ESP.", "Проверить"},
    [WELCOME_MUSIC] = {"Музыка", "Адрес и ключ веб-плеера\nсохраните в файлах карты\nMUSIC.URL и MUSIC.KEY.\nВключите колонку снова.", "Трек получен.", "Показать QR"},
    [WELCOME_MESSAGES] = {"Сообщения", "Возьмите файл PAIR.JSON\nу владельца сервера.\nНа карте нужна папка\nPETBOX/MESSAGES.\nВключите колонку снова.", "Пара подключена.", "Открыть пару"},
    [WELCOME_DONE] = {"Настройка завершена", "Смахните вправо, чтобы\nоткрыть часы и музыку.", NULL, NULL},
};

static lv_obj_t *title_label, *help_label, *step_label; // Текст шага
static lv_obj_t *choices[3]; // Подпись кнопки по WelcomeAction_t
static lv_obj_t *welcome_root, *music_dialog; // Экран и открытый QR-код
static void (*choose_action)(WelcomeAction_t action); // Команда контроллеру экрана

/* Передает только действие на активной кнопке. */
static void Choose(lv_event_t *event)
{
    choose_action((WelcomeAction_t)(intptr_t)lv_event_get_user_data(event));
}

void WelcomeScreen_Build(lv_obj_t *screen, void (*choose)(WelcomeAction_t action))
{
    choose_action = choose;
    welcome_root = screen;
    step_label = Ui_Label(screen, 69, 150, "");
    Ui_ThemeStyle(step_label, UI_TONE_MUTED, LV_PART_MAIN);
    title_label = Ui_Label(screen, 109, 240, "");
    Ui_ThemeStyle(title_label, UI_TONE_TEXT, LV_PART_MAIN);
    help_label = Ui_Label(screen, 140, 284, "");
    lv_label_set_long_mode(help_label, LV_LABEL_LONG_WRAP);
    Ui_ThemeStyle(help_label, UI_TONE_TEXT, LV_PART_MAIN);
    for (unsigned index = 0; index < sizeof(choices) / sizeof(*choices); ++index) {
        choices[index] = Ui_Button(screen, 180, index == WELCOME_SKIP ? 302 : 251, 164, "");
        lv_obj_t *button = lv_obj_get_parent(choices[index]);
        if (index != WELCOME_SKIP)
            Ui_ThemeStyle(button, UI_TONE_ACCENT, LV_PART_MAIN);
        lv_obj_add_event_cb(button, Choose, LV_EVENT_CLICKED, (void *)(intptr_t)index);
    }
}

/* Плашка меняет свое действие вместе с доступным способом перехода. */
static void ShowChoice(WelcomeAction_t action, const char *caption)
{
    lv_obj_t *button = lv_obj_get_parent(choices[action]);
    if (caption) {
        lv_label_set_text_static(choices[action], caption);
        lv_obj_clear_flag(button, LV_OBJ_FLAG_HIDDEN);
    }
    else
        lv_obj_add_flag(button, LV_OBJ_FLAG_HIDDEN);
}

void WelcomeScreen_Show(WelcomeStep_t step, bool ready, bool can_open)
{
    static int displayed_step = -1; // Шаг последней отрисовки или -1 до первого вызова
    static bool displayed_ready; // Готовность при последней отрисовке
    static bool displayed_open; // Доступность настройки при последней отрисовке
    if (displayed_step == (int)step && displayed_ready == ready && displayed_open == can_open)
        return;
    displayed_step = step;
    displayed_ready = ready;
    displayed_open = can_open;
    const WelcomeCopy_t *copy = &steps[step];
    bool setup = step > WELCOME_START && step < WELCOME_DONE;
    if (setup) {
        lv_label_set_text_fmt(step_label, "%u / %u", (unsigned)step, WELCOME_DONE - 1);
        lv_obj_clear_flag(step_label, LV_OBJ_FLAG_HIDDEN);
    }
    else
        lv_obj_add_flag(step_label, LV_OBJ_FLAG_HIDDEN);
    lv_label_set_text_static(title_label, copy->title);
    const char *help = ready && copy->ready ? copy->ready : copy->help;
    if (!ready && can_open && step == WELCOME_VOICE)
        help = "Запишите вопрос и отправьте.\nНазад смахните вправо.";
    if (!ready && can_open && step == WELCOME_MUSIC)
        help = "Войдите в плеер с телефона\nи выберите трек.";
    if (!ready && can_open && step == WELCOME_MESSAGES)
        help = "Свяжите обе колонки.\nНазад смахните вправо.";
    lv_label_set_text_static(help_label, help);
    ShowChoice(WELCOME_OPEN, setup && !ready && can_open ? copy->open : NULL);
    ShowChoice(WELCOME_NEXT, ready ? "Дальше" : step == WELCOME_START ? "Начать" :
        step == WELCOME_DONE ? "Готово" : NULL);
    ShowChoice(WELCOME_SKIP, setup && !ready ? "Пропустить" : NULL);
}

/* Закрытие возвращает к текущему шагу, где появляется результат проверки. */
static void CloseMusicQr(lv_event_t *event)
{
    (void)event;
    lv_obj_del_async(music_dialog);
    music_dialog = NULL;
}

void WelcomeScreen_MusicQr(const char *url)
{
    if (music_dialog)
        return;
    music_dialog = lv_obj_create(welcome_root);
    lv_obj_remove_style_all(music_dialog);
    lv_obj_set_size(music_dialog, 360, 360);
    lv_obj_clear_flag(music_dialog, LV_OBJ_FLAG_SCROLLABLE);
    Ui_ThemeStyle(music_dialog, UI_TONE_SCREEN, LV_PART_MAIN);
    lv_obj_set_style_bg_opa(music_dialog, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_t *title = Ui_Label(music_dialog, 68, 240, "Откройте камерой");
    Ui_ThemeStyle(title, UI_TONE_TEXT, LV_PART_MAIN);
    lv_obj_t *frame = lv_obj_create(music_dialog);
    lv_obj_remove_style_all(frame);
    lv_obj_clear_flag(frame, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(frame, 174, 174);
    lv_obj_center(frame);
    lv_obj_set_style_bg_color(frame, lv_color_white(), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(frame, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_t *code = lv_qrcode_create(frame, 144, lv_color_black(), lv_color_white());
    if (code && lv_canvas_get_img(code)->data && lv_qrcode_update(code, url, (uint32_t)strlen(url)) == LV_RES_OK)
        lv_obj_center(code);
    else {
        lv_obj_add_flag(frame, LV_OBJ_FLAG_HIDDEN);
        lv_label_set_text_static(title, "QR недоступен");
    }
    lv_obj_t *back = lv_obj_get_parent(Ui_Button(music_dialog, 180, 307, 132, "Назад"));
    lv_obj_add_event_cb(back, CloseMusicQr, LV_EVENT_CLICKED, NULL);
}
