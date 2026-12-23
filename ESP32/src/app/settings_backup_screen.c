#include "settings_backup_screen.h"

#include "ui/widgets.h"

static Label_t caption, restart_label, restore_label;
static lv_obj_t *save_button, *restore_button, *reset_button, *cancel_button;
static SettingsBackupStatus_t shown;
static SettingsBackupStatus_t last_operation; // Последняя выполнявшаяся операция копии
static bool (*allowed)(void);
static void (*save_action)(void), (*load_action)(void), (*apply_action)(void), (*prepare_reset_action)(void),
    (*cancel_action)(void);

/* Карта обозначает место хранения копии. */
static void DrawCard(lv_event_t *event)
{
    lv_area_t box;
    lv_obj_get_coords(lv_event_get_target(event), &box);
    lv_draw_ctx_t *context = lv_event_get_draw_ctx(event);
    lv_draw_rect_dsc_t shape;
    lv_draw_rect_dsc_init(&shape);
    shape.radius = 9;
    shape.bg_color = Ui_ThemeTone(UI_TONE_CARD);
    lv_draw_rect(context, &shape, &box);
    shape.radius = 2;
    shape.bg_color = Ui_ThemeTone(UI_TONE_ACCENT);
    for (unsigned index = 0; index < 3; ++index) {
        int x = box.x1 + 11 + 12 * (int)index;
        lv_area_t pin = {x, box.y1 + 12, x + 5, box.y1 + 30};
        lv_draw_rect(context, &shape, &pin);
    }
}

static void Save(lv_event_t *event)
{
    (void)event;
    if (allowed())
        save_action();
}

static void Restore(lv_event_t *event)
{
    (void)event;
    if (!allowed())
        return;
    if (shown == BACKUP_FOUND || shown == BACKUP_BROWSER_FOUND || shown == BACKUP_RESET_READY)
        apply_action();
    else
        load_action();
}

static void PrepareReset(lv_event_t *event)
{
    (void)event;
    if (allowed())
        prepare_reset_action();
}

static void Cancel(lv_event_t *event)
{
    (void)event;
    if (allowed())
        cancel_action();
}

void SettingsBackupScreen_Build(lv_obj_t *root, bool (*input_allowed)(void),
    void (*save)(void), void (*load)(void), void (*apply)(void), void (*prepare_reset)(void), void (*cancel)(void))
{
    allowed = input_allowed;
    save_action = save;
    load_action = load;
    apply_action = apply;
    prepare_reset_action = prepare_reset;
    cancel_action = cancel;

    Ui_Label(root, 42, 225, "Копия настроек");
    lv_obj_t *card = lv_obj_create(root);
    lv_obj_remove_style_all(card);
    lv_obj_clear_flag(card, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(card, 52, 62);
    lv_obj_align(card, LV_ALIGN_TOP_MID, 0, 94);
    lv_obj_add_event_cb(card, DrawCard, LV_EVENT_DRAW_MAIN, NULL);
    caption.object = Ui_Label(root, 193, 230, "");
    restart_label.object = Ui_Label(root, 207, 220, "С перезапуском");
    save_button = lv_obj_get_parent(Ui_Button(root, 180, 226, 170, "Сохранить"));
    lv_obj_add_event_cb(save_button, Save, LV_EVENT_CLICKED, NULL);
    restore_label.object = Ui_Button(root, 180, 274, 184, "");
    restore_button = lv_obj_get_parent(restore_label.object);
    lv_obj_add_event_cb(restore_button, Restore, LV_EVENT_CLICKED, NULL);
    reset_button = lv_obj_get_parent(Ui_Button(root, 180, 321, 120, "Сброс"));
    lv_obj_set_height(reset_button, 36);
    lv_obj_add_event_cb(reset_button, PrepareReset, LV_EVENT_CLICKED, NULL);
    cancel_button = lv_obj_get_parent(Ui_Button(root, 180, 298, 144, "Отмена"));
    lv_obj_add_event_cb(cancel_button, Cancel, LV_EVENT_CLICKED, NULL);
    SettingsBackupScreen_Show(BACKUP_IDLE, false);
}

/* Готовая копия требует отдельного действия перед изменением памяти. */
void SettingsBackupScreen_Show(SettingsBackupStatus_t status, bool card)
{
    if (status == BACKUP_SAVING || status == BACKUP_READING || status == BACKUP_APPLYING)
        last_operation = status;
    bool saving_failed = status == BACKUP_ERROR && last_operation == BACKUP_SAVING;
    shown = status == BACKUP_IDLE && !card ? BACKUP_NO_CARD : status;
    static const char *const labels[] = { // Подпись по этапу операции
        [BACKUP_IDLE] = "", [BACKUP_SAVING] = "Сохранение", [BACKUP_READING] = "Загрузка...",
        [BACKUP_SAVED] = "Копия сохранена", [BACKUP_FOUND] = "С перезапуском",
        [BACKUP_APPLYING] = "Восстановление", [BACKUP_BUSY] = "Устройство занято",
        [BACKUP_NO_CARD] = "Нет карты памяти", [BACKUP_MISSING] = "Копия не найдена",
        [BACKUP_INVALID] = "Копия повреждена", [BACKUP_ERROR] = "Не удалось выполнить",
        [BACKUP_BROWSER_FOUND] = "Из браузера", [BACKUP_RESET_READY] = "Исходные настройки"
    };
    Ui_Text(&caption, "%s", status == BACKUP_ERROR ?
        (saving_failed ? "Не сохранено" : last_operation == BACKUP_APPLYING ?
            "Не восстановлено" : "Копия недоступна") : labels[shown]);
    bool reset_ready = shown == BACKUP_RESET_READY;
    bool two_lines = shown == BACKUP_BROWSER_FOUND || reset_ready;
    lv_obj_set_y(caption.object, (shown == BACKUP_FOUND ? 193 : 180) - 13);
    if (two_lines)
        lv_obj_clear_flag(restart_label.object, LV_OBJ_FLAG_HIDDEN);
    else
        lv_obj_add_flag(restart_label.object, LV_OBJ_FLAG_HIDDEN);

    bool found = status == BACKUP_FOUND || two_lines;
    bool busy = status == BACKUP_SAVING || status == BACKUP_READING || status == BACKUP_APPLYING;
    if (card && !busy && !found)
        lv_obj_clear_flag(save_button, LV_OBJ_FLAG_HIDDEN);
    else
        lv_obj_add_flag(save_button, LV_OBJ_FLAG_HIDDEN);
    if (!busy && (card || found)) {
        Ui_Text(&restore_label, "%s", reset_ready ? "Сброс" : found ? "Применить" : "Восстановить");
        lv_obj_set_y(restore_button, (found ? 246 : 274) - 21);
        lv_obj_clear_flag(restore_button, LV_OBJ_FLAG_HIDDEN);
    }
    else
        lv_obj_add_flag(restore_button, LV_OBJ_FLAG_HIDDEN);
    if (!busy && !found && status != BACKUP_BUSY) {
        lv_obj_set_y(reset_button, (card ? 321 : 246) - 18);
        lv_obj_clear_flag(reset_button, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(reset_button, LV_OBJ_FLAG_HIDDEN);
    }
    if (reset_ready)
        lv_obj_clear_flag(cancel_button, LV_OBJ_FLAG_HIDDEN);
    else
        lv_obj_add_flag(cancel_button, LV_OBJ_FLAG_HIDDEN);
}
