#include "alarm_screen.h"

#include <string.h>
#include "ui/widgets.h"

LV_FONT_DECLARE(petbox_font);

typedef enum { ALARM_BANK, ALARM_PREVIOUS, ALARM_NEXT, ALARM_ENABLE, ALARM_FIELD,
    ALARM_MINUS, ALARM_PLUS, ALARM_SAVE, ALARM_FIRST_DAY } AlarmAction_t;
typedef enum { ALARM_HOUR, ALARM_MINUTE, ALARM_VOLUME, ALARM_FIELDS } AlarmField_t;
typedef enum { SCHEDULE_ALARMS, SCHEDULE_REMINDERS, SCHEDULE_BANK_COUNT } ScheduleBank_t;

static App_t *device;
static void (*close_editor)(void);
static AlarmConfig_t drafts[SCHEDULE_BANK_COUNT][ALARM_COUNT];   // Черновики по банку и номеру
static AlarmConfig_t original[SCHEDULE_BANK_COUNT][ALARM_COUNT]; // Исходные записи по банку и номеру
static lv_obj_t *day_buttons[ALARM_DAYS];     // Кнопка по номеру tm_wday
static Label_t bank_label, slot_label, enabled_label, field_label, volume_label, time_label;
static Label_t repeat_label, notice_label, reminder_label;
static lv_obj_t *notice, *reminder_notice;
static AlarmField_t field;
static ScheduleBank_t bank;
static unsigned slots[SCHEDULE_BANK_COUNT]; // Выбранный номер в каждом банке

/* Признак повторения и показания принадлежат выбранному расписанию */
static void Refresh(void)
{
    unsigned slot = slots[bank];
    const AlarmConfig_t *alarm = &drafts[bank][slot];
    static const char *const fields[ALARM_FIELDS] = {"Часы", "Минуты", "Громкость"};
    Ui_Text(&bank_label, "%s", bank == SCHEDULE_ALARMS ? "Будильники >" : "Напоминания >");
    Ui_Text(&slot_label, "%u / %u", slot + 1, (unsigned)ALARM_COUNT);
    Ui_Text(&enabled_label, "%s", alarm->enabled ? "Вкл." : "Выкл.");
    Ui_Text(&time_label, "%02u:%02u", (unsigned)alarm->hour, (unsigned)alarm->minute);
    Ui_Text(&field_label, "%s", fields[field]);
    Ui_Text(&volume_label, "Звук %u%%", (unsigned)alarm->volume);
    const uint32_t *dates = bank == SCHEDULE_ALARMS ? device->settings.alarm_dates : device->settings.reminder_dates;
    const AlarmConfig_t *saved = &original[bank][slot];
    uint32_t date = dates[slot];
    if (date && alarm->enabled && !alarm->days && alarm->hour == saved->hour && alarm->minute == saved->minute)
        Ui_Text(&repeat_label, "%02u.%02u.%04u", (unsigned)(date % 100), (unsigned)(date / 100 % 100),
            (unsigned)(date / 10000));
    else
        Ui_Text(&repeat_label, "%s", alarm->days ? "Дни повтора" : "Один раз");
    for (unsigned day = 0; day < ALARM_DAYS; ++day) {
        if (alarm->days & (1u << day))
            lv_obj_add_state(day_buttons[day], LV_STATE_CHECKED);
        else
            lv_obj_clear_state(day_buttons[day], LV_STATE_CHECKED);
    }
}

/* Часы и минуты ходят по кругу, громкость останавливается у границы */
static void Adjust(AlarmConfig_t *alarm, int step)
{
    if (field == ALARM_HOUR)
        alarm->hour = (alarm->hour + step + 24) % 24;
    else if (field == ALARM_MINUTE)
        alarm->minute = (alarm->minute + step + 60) % 60;
    else {
        int volume = alarm->volume + step * 5;
        if (volume < 0)
            volume = 0;
        if (volume > 100)
            volume = 100;
        alarm->volume = volume;
    }
}

/* Редактор передает приложению целые расписания при завершении ввода */
static void Edit(lv_event_t *event)
{
    AlarmAction_t action = (AlarmAction_t)(uintptr_t)lv_event_get_user_data(event);
    unsigned *slot = &slots[bank];
    AlarmConfig_t *alarm = &drafts[bank][*slot];
    switch (action) {
    case ALARM_BANK: bank = bank == SCHEDULE_ALARMS ? SCHEDULE_REMINDERS : SCHEDULE_ALARMS; break;
    case ALARM_PREVIOUS: *slot = (*slot + ALARM_COUNT - 1) % ALARM_COUNT; break;
    case ALARM_NEXT: *slot = (*slot + 1) % ALARM_COUNT; break;
    case ALARM_ENABLE: alarm->enabled = !alarm->enabled; break;
    case ALARM_FIELD: field = (field + 1) % ALARM_FIELDS; break;
    case ALARM_MINUS: Adjust(alarm, -1); break;
    case ALARM_PLUS: Adjust(alarm, 1); break;
    case ALARM_SAVE:
        for (unsigned group = 0; group < SCHEDULE_BANK_COUNT; ++group) {
            for (unsigned index = 0; index < ALARM_COUNT; ++index) {
                if (memcmp(&drafts[group][index], &original[group][index], sizeof(AlarmConfig_t)) != 0)
                    App_ScheduleSave(device, group == SCHEDULE_REMINDERS, index, drafts[group][index], NULL);
            }
        }
        close_editor();
        return;
    default: alarm->days ^= 1u << (action - ALARM_FIRST_DAY); break;
    }
    Refresh();
}

static lv_obj_t *EditorButton(lv_obj_t *screen, int x, int y, int width, const char *caption, AlarmAction_t action)
{
    lv_obj_t *label = Ui_Button(screen, x, y, width, caption);
    lv_obj_t *button = lv_obj_get_parent(label);
    void *argument = (void *)(uintptr_t)action;
    if (action == ALARM_MINUS || action == ALARM_PLUS) {
        lv_obj_add_event_cb(button, Edit, LV_EVENT_SHORT_CLICKED, argument);
        lv_obj_add_event_cb(button, Edit, LV_EVENT_LONG_PRESSED, argument);
        lv_obj_add_event_cb(button, Edit, LV_EVENT_LONG_PRESSED_REPEAT, argument);
    }
    else
        lv_obj_add_event_cb(button, Edit, LV_EVENT_CLICKED, argument);
    return label;
}

void AlarmScreen_Build(lv_obj_t *screen, App_t *app, void (*close)(void))
{
    device = app;
    close_editor = close;
    bank_label.object = EditorButton(screen, 180, 42, 176, "", ALARM_BANK);
    slot_label.object = Ui_Label(screen, 87, 100, "");
    EditorButton(screen, 96, 86, 62, "<", ALARM_PREVIOUS);
    EditorButton(screen, 264, 86, 62, ">", ALARM_NEXT);
    time_label.object = Ui_Label(screen, 133, 100, "");
    lv_obj_set_x(time_label.object, -53);
    volume_label.object = Ui_Label(screen, 133, 120, "");
    lv_obj_set_x(volume_label.object, 54);
    Ui_ThemeStyle(volume_label.object, UI_TONE_MUTED, LV_PART_MAIN);
    EditorButton(screen, 77, 171, 53, "-", ALARM_MINUS);
    field_label.object = EditorButton(screen, 180, 171, 133, "", ALARM_FIELD);
    EditorButton(screen, 283, 171, 53, "+", ALARM_PLUS);

    static const char *const days[ALARM_DAYS] = {"Вс", "Пн", "Вт", "Ср", "Чт", "Пт", "Сб"};
    for (unsigned index = 0; index < ALARM_DAYS; ++index) {
        unsigned day = (index + 1) % ALARM_DAYS;
        lv_obj_t *label = EditorButton(screen, 51 + 43 * index, 223, 40, days[day], ALARM_FIRST_DAY + day);
        day_buttons[day] = lv_obj_get_parent(label);
    }
    repeat_label.object = Ui_Label(screen, 262, 200, "");
    Ui_ThemeStyle(repeat_label.object, UI_TONE_MUTED, LV_PART_MAIN);
    enabled_label.object = EditorButton(screen, 125, 304, 100, "", ALARM_ENABLE);
    lv_obj_t *done = EditorButton(screen, 235, 304, 100, "Готово", ALARM_SAVE);
    Ui_ThemeStyle(lv_obj_get_parent(done), UI_TONE_ACCENT, LV_PART_MAIN);
}

void AlarmScreen_Open(void)
{
    memcpy(original[SCHEDULE_ALARMS], device->settings.alarms, sizeof(original[SCHEDULE_ALARMS]));
    memcpy(original[SCHEDULE_REMINDERS], device->settings.reminders, sizeof(original[SCHEDULE_REMINDERS]));
    memcpy(drafts, original, sizeof(drafts));
    bank = SCHEDULE_ALARMS;
    field = ALARM_HOUR;
    Refresh();
}

static void Acknowledge(lv_event_t *event)
{
    App_AlarmAcknowledge(device, (bool)(uintptr_t)lv_event_get_user_data(event));
}

void AlarmScreen_BuildNotice(lv_obj_t *face, App_t *app)
{
    device = app;
    notice = lv_obj_create(face);
    lv_obj_remove_style_all(notice);
    lv_obj_set_size(notice, 240, 84);
    lv_obj_set_pos(notice, 60, 236);
    lv_obj_set_style_radius(notice, 18, 0);
    Ui_ThemeStyle(notice, UI_TONE_SCREEN, LV_PART_MAIN);
    lv_obj_set_style_bg_opa(notice, LV_OPA_COVER, 0);
    lv_obj_clear_flag(notice, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(notice, LV_OBJ_FLAG_HIDDEN);
    notice_label.object = Ui_Label(notice, 17, 200, "");
    lv_obj_t *stop = Ui_Button(notice, 61, 55, 104, "Стоп");
    lv_obj_t *snooze = Ui_Button(notice, 179, 55, 114, "Отложить");
    lv_obj_add_event_cb(lv_obj_get_parent(stop), Acknowledge, LV_EVENT_CLICKED, NULL);
    lv_obj_add_event_cb(lv_obj_get_parent(snooze), Acknowledge, LV_EVENT_CLICKED, (void *)(uintptr_t)true);
}

void AlarmScreen_Notice(void)
{
    unsigned ringing = device->alarms.ringing;
    if (ringing) {
        Ui_Text(&notice_label, "Будильник");
        lv_obj_clear_flag(notice, LV_OBJ_FLAG_HIDDEN);
    }
    else
        lv_obj_add_flag(notice, LV_OBJ_FLAG_HIDDEN);
}

/* Плашка на верхнем слое оставляет сенсорный ввод открытому экрану */
void AlarmScreen_BuildReminder(lv_obj_t *layer)
{
    reminder_notice = lv_obj_create(layer);
    lv_obj_remove_style_all(reminder_notice);
    lv_obj_set_size(reminder_notice, 186, 43);
    lv_obj_align(reminder_notice, LV_ALIGN_TOP_MID, 0, 21);
    lv_obj_set_style_radius(reminder_notice, 17, 0);
    Ui_ThemeStyle(reminder_notice, UI_TONE_CARD, LV_PART_MAIN);
    lv_obj_set_style_bg_opa(reminder_notice, LV_OPA_COVER, 0);
    lv_obj_set_style_text_font(reminder_notice, &petbox_font, 0);
    lv_obj_clear_flag(reminder_notice, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_CLICK_FOCUSABLE | LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(reminder_notice, LV_OBJ_FLAG_HIDDEN);
    reminder_label.object = Ui_Label(reminder_notice, 21, 176, "");
}

void AlarmScreen_Reminder(unsigned mask)
{
    if (!mask) {
        lv_obj_add_flag(reminder_notice, LV_OBJ_FLAG_HIDDEN);
        return;
    }

    /* Один совпавший слот получает номер, несколько получают общую подпись */
    unsigned number = 0;
    for (unsigned slot = 0; slot < ALARM_COUNT; ++slot) {
        if (mask == (1u << slot))
            number = slot + 1;
    }
    if (number)
        Ui_Text(&reminder_label, "Напоминание %u", number);
    else
        Ui_Text(&reminder_label, "Напоминания");
    lv_obj_clear_flag(reminder_notice, LV_OBJ_FLAG_HIDDEN);
}
