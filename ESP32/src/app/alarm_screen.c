#include "alarm_screen.h"

#include <stdio.h>
#include "ui/carousel_digits.h"
#include "ui/media_layout.h"
#include "ui/value_wheel.h"
#include "audio/audio.h"
#include "ui/widgets.h"


#include "alarm_art.inc"

enum { LIST_Y = 98, LIST_HEIGHT = 175, ROW_STEP = 61, ROW_HEIGHT = 52, VISIBLE_ROWS = 4, EDIT_VOLUME_Y = 269 };
enum { SCROLL_X = 305, SCROLL_Y = 111 };
enum { WHEEL_X = 137, WHEEL_DX = 86, WHEEL_Y = 69, WHEEL_WIDTH = VALUE_WHEEL_WIDTH, WHEEL_HEIGHT = VALUE_WHEEL_HEIGHT };
enum { DAYS_WEEKDAYS = 0x3e, DAYS_WEEKEND = 0x41 };

typedef struct {
    lv_obj_t *glyph[5]; // Ячейка рисунка по позиции в числе
} AlarmDigits_t;

static const lv_img_dsc_t *const small_digits[] = { // Цифры, затем двоеточие
    &alarm_list_0, &alarm_list_1, &alarm_list_2, &alarm_list_3, &alarm_list_4, &alarm_list_5,
    &alarm_list_6, &alarm_list_7, &alarm_list_8, &alarm_list_9, &alarm_list_10
};
static const lv_img_dsc_t *const level_digits[] = { // Цифры, затем знак процента
    &alarm_level_digit_0, &alarm_level_digit_1, &alarm_level_digit_2, &alarm_level_digit_3,
    &alarm_level_digit_4, &alarm_level_digit_5, &alarm_level_digit_6, &alarm_level_digit_7,
    &alarm_level_digit_8, &alarm_level_digit_9, &alarm_level_digit_10
};

typedef struct {
    unsigned slot; // Номер будильника, показанного в строке
    lv_obj_t *panel; // Плашка расписания
    AlarmDigits_t time; // Местное время
    Label_t repeat;     // Произвольные дни или дата
    lv_obj_t *preset;   // Маска частых вариантов повтора
    lv_obj_t *state; // Переключатель расписания
} ScheduleRow_t;

static App_t *device;
static bool (*click_allowed)(void);
static lv_obj_t *schedule_list, *schedule_editor;
static Label_t repeat_label;
static lv_obj_t *repeat_caption, *list_scroll, *list_spacer, *add_button, *delete_button;
static lv_obj_t *scroll_thumb;
static AlarmDigits_t volume_value, notice_value;
static ScheduleRow_t rows[VISIBLE_ROWS]; // Переиспользуемые строки в видимой области
static unsigned visible_slots[ALARM_COUNT]; // Номера занятых слотов в порядке списка
static unsigned visible_count, first_visible;
static lv_obj_t *day_buttons[ALARM_DAYS];   // Кнопки по номеру tm_wday
static lv_obj_t *wheels[2];                // Часы, затем минуты
static lv_obj_t *volume_slider;
static bool volume_preview; // Редактор запросил мелодию для проверки громкости
static AlarmConfig_t draft, original;
static unsigned slot;
static bool adding; // Новый будильник ещё не сохранён
static lv_obj_t *notice, *reminder_notice;
static Label_t reminder_label;

static bool EditorVisible(void)
{
    return schedule_editor && !lv_obj_has_flag(schedule_editor, LV_OBJ_FLAG_HIDDEN);
}

/* Полноэкранный слой задает координаты дочерних элементов. */
static lv_obj_t *Panel(lv_obj_t *parent, int x, int y, int width, int height, int radius)
{
    lv_obj_t *panel = lv_obj_create(parent);
    lv_obj_remove_style_all(panel);
    lv_obj_set_size(panel, width, height);
    lv_obj_set_pos(panel, x, y);
    lv_obj_set_style_radius(panel, radius, 0);
    lv_obj_clear_flag(panel, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    return panel;
}

static lv_obj_t *Mask(lv_obj_t *parent, int x, int y, const lv_img_dsc_t *data, uint32_t color)
{
    lv_obj_t *image = lv_img_create(parent);
    lv_obj_clear_flag(image, LV_OBJ_FLAG_CLICKABLE);
    MediaStyle(image, color, LV_STYLE_IMG_RECOLOR, LV_PART_MAIN);
    lv_obj_set_style_img_recolor_opa(image, LV_OPA_COVER, 0);
    if (data) {
        lv_img_set_src(image, data);
        lv_obj_set_pos(image, x - data->header.w / 2, y - data->header.h / 2);
    }
    return image;
}

static void Show(lv_obj_t *object, bool visible)
{
    if (visible)
        lv_obj_clear_flag(object, LV_OBJ_FLAG_HIDDEN);
    else
        lv_obj_add_flag(object, LV_OBJ_FLAG_HIDDEN);
}

static void Check(lv_obj_t *object, bool checked)
{
    if (checked)
        lv_obj_add_state(object, LV_STATE_CHECKED);
    else
        lv_obj_clear_state(object, LV_STATE_CHECKED);
}

static void InitDigits(AlarmDigits_t *digits, lv_obj_t *parent, unsigned cells)
{
    for (unsigned index = 0; index < cells; ++index)
        digits->glyph[index] = Mask(parent, 0, 0, NULL, MEDIA_TEXT);
}

static unsigned DigitAdvance(const lv_img_dsc_t *const *glyphs, unsigned index)
{
    unsigned width = glyphs[index]->header.w;
    /* В малых масках есть дополнительный прозрачный пиксель для упаковки A4. */
    return width - (glyphs == small_digits || (glyphs == level_digits && index == 10));
}

/* Число меняется без создания новых объектов и сохраняет положение в центре. */
static void SetDigits(AlarmDigits_t *digits, int x, int y, const char *text, unsigned cells,
                      const lv_img_dsc_t *const *glyphs)
{
    unsigned width = 0;
    for (const char *symbol = text; *symbol; ++symbol)
        width += DigitAdvance(glyphs, *symbol >= '0' && *symbol <= '9' ? *symbol - '0' : 10);
    int left = x - (int)width / 2;
    unsigned index = 0;
    for (; index < cells && text[index]; ++index) {
        char symbol = text[index];
        unsigned digit = symbol >= '0' && symbol <= '9' ? symbol - '0' : 10;
        const lv_img_dsc_t *glyph = glyphs[digit];
        lv_img_set_src(digits->glyph[index], glyph);
        lv_obj_set_pos(digits->glyph[index], left, y - glyph->header.h / 2);
        Show(digits->glyph[index], true);
        left += DigitAdvance(glyphs, digit);
    }
    for (; index < cells; ++index)
        Show(digits->glyph[index], false);
}

static void SetTime(AlarmDigits_t *digits, int x, int y, const AlarmConfig_t *alarm,
                    const lv_img_dsc_t *const *glyphs)
{
    char time[8]; // Часы, двоеточие и минуты
    snprintf(time, sizeof(time), "%02u:%02u", (unsigned)alarm->hour, (unsigned)alarm->minute);
    SetDigits(digits, x, y, time, 5, glyphs);
}

static void SetVolume(void)
{
    char value[4]; // Уровень громкости от 0 до 10
    snprintf(value, sizeof(value), "%u", Setting_VolumeLevel(draft.volume));
    SetDigits(&volume_value, 259, 249, value, 2, level_digits);
}

/* Для произвольной маски компактные сокращения идут с понедельника. */
static void RepeatText(Label_t *label, unsigned days, uint32_t date)
{
    static const char *const short_days[ALARM_DAYS] = {"Вс", "Пн", "Вт", "Ср", "Чт", "Пт", "Сб"};
    if (!days) {
        if (date)
            Ui_Text(label, "%02u.%02u", (unsigned)(date % 100), (unsigned)(date / 100 % 100));
        else
            Ui_Text(label, "Разово");
    }
    else if (days == ALARM_ALL_DAYS)
        Ui_Text(label, "Каждый день");
    else if (days == DAYS_WEEKDAYS)
        Ui_Text(label, "Будни");
    else if (days == DAYS_WEEKEND)
        Ui_Text(label, "Сб, Вс");
    else {
        char text[3 * ALARM_DAYS * 2] = {0}; // Сокращения UTF-8 по порядку недели
        size_t used = 0;
        for (unsigned index = 0; index < ALARM_DAYS; ++index) {
            unsigned day = (index + 1) % ALARM_DAYS;
            if (days & (1u << day))
                used += snprintf(text + used, sizeof(text) - used, "%s%s", used ? " " : "", short_days[day]);
        }
        Ui_Text(label, "%s", text);
    }
}

static bool SlotExists(unsigned index)
{
    return (device->settings.alarm_slots & (1u << index)) != 0;
}

/* Четыре строки покрывают три полных карточки и соседнюю во время прокрутки. */
static void RefreshRows(void)
{
    int scroll = LV_MAX(0, lv_obj_get_scroll_y(list_scroll));
    first_visible = (unsigned)scroll / ROW_STEP;
    for (unsigned index = 0; index < VISIBLE_ROWS; ++index) {
        ScheduleRow_t *row = &rows[index];
        unsigned position = first_visible + index;
        Show(row->panel, position < visible_count);
        if (position >= visible_count)
            continue;
        row->slot = visible_slots[position];
        lv_obj_set_y(row->panel, ROW_STEP * position);
        const AlarmConfig_t *alarm = &device->settings.alarms[row->slot];
        SetTime(&row->time, 53, 25, alarm, small_digits);
        unsigned days = alarm->days;
        uint32_t date = device->settings.alarm_dates[row->slot];
        const lv_img_dsc_t *preset = days == DAYS_WEEKDAYS ? &alarm_week :
            days == DAYS_WEEKEND ? &alarm_weekend : !days && !date ? &alarm_once : NULL;
        Show(row->preset, preset != NULL);
        Show(row->repeat.object, preset == NULL);
        if (preset) {
            lv_img_set_src(row->preset, preset);
            lv_obj_set_pos(row->preset, 130 - preset->header.w / 2, 26 - preset->header.h / 2);
        } else {
            RepeatText(&row->repeat, days, date);
        }
        Check(row->state, alarm->enabled != 0);
    }
}

static int ListContentHeight(void)
{
    return visible_count ? ROW_STEP * (visible_count - 1) + ROW_HEIGHT : 1;
}

/* Бегунок показывает долю видимых карточек и положение внутри списка. */
static void RefreshScrollIndicator(void)
{
    int scroll = LV_MAX(0, lv_obj_get_scroll_y(list_scroll));
    MediaScrollPosition(scroll_thumb, scroll, LIST_HEIGHT, ListContentHeight());
}

static void RefreshList(void)
{
    visible_count = 0;
    for (unsigned index = 0; index < ALARM_COUNT; ++index) {
        if (SlotExists(index))
            visible_slots[visible_count++] = index;
    }
    int height = ListContentHeight();
    lv_obj_set_height(list_spacer, height);
    lv_obj_update_layout(list_scroll);
    int end = LV_MAX(0, height - LIST_HEIGHT);
    if (lv_obj_get_scroll_y(list_scroll) > end)
        lv_obj_scroll_to_y(list_scroll, end, LV_ANIM_OFF);
    RefreshRows();
    Show(add_button, visible_count < ALARM_COUNT);
    RefreshScrollIndicator();
}

static void ScrollRows(lv_event_t *event)
{
    (void)event;
    int scroll = LV_MAX(0, lv_obj_get_scroll_y(list_scroll));
    if ((unsigned)scroll / ROW_STEP != first_visible)
        RefreshRows();
    RefreshScrollIndicator();
}

static void StopVolumePreview(void)
{
    if (!volume_preview)
        return;
    volume_preview = false;
    Audio_AlarmPreview(0);
}

static void ListVisible(void)
{
    StopVolumePreview();
    RefreshList();
    lv_obj_add_flag(schedule_editor, LV_OBJ_FLAG_HIDDEN);
    lv_obj_clear_flag(schedule_list, LV_OBJ_FLAG_HIDDEN);
}

static void RefreshRepeat(void)
{
    uint32_t date = adding ? 0 : device->settings.alarm_dates[slot];
    Show(repeat_caption, draft.days != 0);
    Show(repeat_label.object, draft.days == 0);
    if (!draft.days && date && draft.hour == original.hour && draft.minute == original.minute)
        Ui_Text(&repeat_label, "%02u.%02u.%04u", (unsigned)(date % 100), (unsigned)(date / 100 % 100),
            (unsigned)(date / 10000));
    else if (!draft.days)
        Ui_Text(&repeat_label, "Один раз");
}

static void WheelChanged(lv_event_t *event)
{
    unsigned field = (unsigned)(uintptr_t)lv_event_get_user_data(event);
    unsigned value = lv_roller_get_selected(wheels[field]);
    if (field == 0)
        draft.hour = value;
    else
        draft.minute = value;
    RefreshRepeat();
}

static void VolumeChanged(lv_event_t *event)
{
    draft.volume = lv_slider_get_value(lv_event_get_target(event)) * VOLUME_LEVEL_STEP;
    SetVolume();
    volume_preview = draft.volume != 0;
    Audio_AlarmPreview(draft.volume);
}

static void CheckDay(unsigned day)
{
    bool selected = (draft.days & (1u << day)) != 0;
    Check(day_buttons[day], selected);
    lv_obj_t *caption = lv_obj_get_child(day_buttons[day], 0);
    Check(caption, selected);
}

static void DayChanged(lv_event_t *event)
{
    if (!click_allowed())
        return;
    unsigned day = (unsigned)(uintptr_t)lv_event_get_user_data(event);
    draft.days ^= 1u << day;
    CheckDay(day);
    RefreshRepeat();
}

/* Список сохраняет включение отдельно, редактор применяет измененные поля. */
static void EnabledChanged(lv_event_t *event)
{
    ScheduleRow_t *row = lv_event_get_user_data(event);
    AlarmConfig_t value = device->settings.alarms[row->slot];
    if (!click_allowed()) {
        Check(row->state, value.enabled);
        return;
    }
    value.enabled = lv_obj_has_state(row->state, LV_STATE_CHECKED);
    App_ScheduleSave(device, false, row->slot, value, NULL);
    RefreshRows();
}

static void ShowEditor(void)
{
    Show(delete_button, !adding);
    lv_roller_set_selected(wheels[0], draft.hour, LV_ANIM_OFF);
    lv_roller_set_selected(wheels[1], draft.minute, LV_ANIM_OFF);
    lv_slider_set_value(volume_slider, Setting_VolumeLevel(draft.volume), LV_ANIM_OFF);
    SetVolume();
    for (unsigned day = 0; day < ALARM_DAYS; ++day)
        CheckDay(day);
    RefreshRepeat();
    lv_obj_add_flag(schedule_list, LV_OBJ_FLAG_HIDDEN);
    lv_obj_clear_flag(schedule_editor, LV_OBJ_FLAG_HIDDEN);
}

static void OpenEditor(lv_event_t *event)
{
    if (!click_allowed())
        return;
    ScheduleRow_t *row = lv_event_get_user_data(event);
    slot = row->slot;
    adding = false;
    draft = original = device->settings.alarms[slot];
    ShowEditor();
}

static unsigned FreeSlot(void)
{
    for (unsigned index = 0; index < ALARM_COUNT; ++index) {
        if (!SlotExists(index))
            return index;
    }
    return ALARM_COUNT;
}

static void AddAlarm(lv_event_t *event)
{
    (void)event;
    if (!click_allowed())
        return;
    slot = FreeSlot();
    if (slot == ALARM_COUNT)
        return;
    adding = true;
    draft = original = (AlarmConfig_t){ .hour = 7, .volume = 70, .enabled = true };
    ShowEditor();
}

static void DeleteAlarm(lv_event_t *event)
{
    (void)event;
    if (!click_allowed())
        return;
    if (!SlotExists(slot) || App_AlarmDelete(device, slot))
        ListVisible();
}

static void SaveEditor(lv_event_t *event)
{
    (void)event;
    if (!click_allowed())
        return;
    /* Свободное место могло занять расписание, добавленное с телефона. */
    if (adding && SlotExists(slot))
        slot = FreeSlot();
    if (slot == ALARM_COUNT || (!adding && !SlotExists(slot))) {
        ListVisible();
        return;
    }
    AlarmConfig_t saved = adding ? draft : device->settings.alarms[slot];
    if (draft.hour != original.hour)
        saved.hour = draft.hour;
    if (draft.minute != original.minute)
        saved.minute = draft.minute;
    if (draft.days != original.days)
        saved.days = draft.days;
    if (draft.volume != original.volume)
        saved.volume = draft.volume;
    if (App_ScheduleSave(device, false, slot, saved, NULL))
        ListVisible();
}

static void BuildList(lv_obj_t *screen)
{
    schedule_list = Panel(screen, 0, 0, 360, 360, 0);
    MediaColor(schedule_list, MEDIA_BACKGROUND);
    Mask(schedule_list, 180, 53, &alarms_title, MEDIA_TEXT);
    list_scroll = Panel(schedule_list, 64, LIST_Y, 232, LIST_HEIGHT, 0);
    lv_obj_add_flag(list_scroll, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_SCROLL_MOMENTUM);
    lv_obj_clear_flag(list_scroll, LV_OBJ_FLAG_SCROLL_ELASTIC);
    lv_obj_set_scroll_dir(list_scroll, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(list_scroll, LV_SCROLLBAR_MODE_OFF);
    lv_obj_add_event_cb(list_scroll, ScrollRows, LV_EVENT_SCROLL, NULL);
    list_spacer = Panel(list_scroll, 0, 0, 1, 1, 0);
    for (unsigned index = 0; index < VISIBLE_ROWS; ++index) {
        ScheduleRow_t *row = &rows[index];
        row->panel = Panel(list_scroll, 0, ROW_STEP * index, 232, ROW_HEIGHT, 18);
        MediaColor(row->panel, MEDIA_SURFACE);
        lv_obj_add_flag(row->panel, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_event_cb(row->panel, OpenEditor, LV_EVENT_CLICKED, row);
        lv_obj_t *time = Panel(row->panel, 0, 0, 100, 52, 0);
        InitDigits(&row->time, time, 5);
        row->repeat.object = Ui_Label(row->panel, 26, 72, "");
        lv_obj_set_x(row->repeat.object, 14);
        lv_obj_set_style_text_font(row->repeat.object, &petbox_ui_font, 0);
        MediaStyle(row->repeat.object, MEDIA_MUTED, LV_STYLE_TEXT_COLOR, 0);
        lv_label_set_long_mode(row->repeat.object, LV_LABEL_LONG_SCROLL_CIRCULAR);
        row->state = lv_switch_create(row->panel);
        lv_obj_set_size(row->state, 46, 26);
        lv_obj_set_pos(row->state, 179, 13);
        MediaStyle(row->state, MEDIA_TRACK, LV_STYLE_BG_COLOR, LV_PART_MAIN);
        MediaStyle(row->state, MEDIA_ACCENT, LV_STYLE_BG_COLOR, LV_PART_MAIN | LV_STATE_CHECKED);
        lv_obj_set_style_bg_opa(row->state, LV_OPA_COVER, LV_PART_MAIN);
        MediaStyle(row->state, MEDIA_ACCENT, LV_STYLE_BG_COLOR, LV_PART_INDICATOR | LV_STATE_CHECKED);
        lv_obj_set_style_bg_opa(row->state, LV_OPA_COVER, LV_PART_INDICATOR | LV_STATE_CHECKED);
        MediaStyle(row->state, MEDIA_TEXT, LV_STYLE_BG_COLOR, LV_PART_KNOB);
        MediaStyle(row->state, MEDIA_ON_ACCENT, LV_STYLE_BG_COLOR, LV_PART_KNOB | LV_STATE_CHECKED);
        lv_obj_set_ext_click_area(row->state, 8);
        lv_obj_add_event_cb(row->state, EnabledChanged, LV_EVENT_VALUE_CHANGED, row);
        row->preset = Mask(row->panel, 130, 26, &alarm_week, MEDIA_MUTED);
    }
    add_button = Panel(schedule_list, 101, 284, 158, 46, 0);
    lv_obj_add_flag(add_button, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(add_button, AddAlarm, LV_EVENT_CLICKED, NULL);
    lv_obj_t *button = Panel(add_button, 0, 5, 158, 36, 18);
    MediaColor(button, MEDIA_SELECTED);
    lv_obj_t *label = Ui_Label(button, 18, 152, "+  Добавить");
    MediaLabel(label, &petbox_ui_font, MEDIA_TEXT);

    scroll_thumb = MediaScrollIndicator(schedule_list, SCROLL_X, SCROLL_Y);
}

static void BuildWheel(unsigned field, unsigned count)
{
    int x = WHEEL_X + field * WHEEL_DX;
    lv_obj_t *wheel = wheels[field] = ValueWheel_Create(schedule_editor, 0, count, x, WHEEL_Y + WHEEL_HEIGHT / 2, false);
    lv_obj_add_event_cb(wheel, WheelChanged, LV_EVENT_VALUE_CHANGED, (void *)(uintptr_t)field);
}

/* Значок мусорной корзины использует контуры LVGL и цвет активной палитры. */
static void DrawDeleteIcon(lv_event_t *event)
{
    lv_obj_t *button = lv_event_get_current_target(event);
    lv_draw_ctx_t *draw = lv_event_get_draw_ctx(event);
    lv_draw_line_dsc_t line;
    lv_draw_line_dsc_init(&line);
    line.color = MediaTone(MEDIA_TEXT);
    line.width = 2;
    line.round_start = 1;
    line.round_end = 1;
    static const lv_point_t segments[][2] = { // Начало и конец штриха относительно кнопки
        {{12, 14}, {28, 14}}, {{17, 11}, {23, 11}},
        {{15, 17}, {16, 28}}, {{16, 28}, {24, 28}}, {{24, 28}, {25, 17}},
        {{19, 18}, {19, 24}}, {{22, 18}, {22, 24}}
    };
    for (unsigned index = 0; index < sizeof(segments) / sizeof(segments[0]); ++index) {
        lv_point_t start = {button->coords.x1 + segments[index][0].x, button->coords.y1 + segments[index][0].y};
        lv_point_t end = {button->coords.x1 + segments[index][1].x, button->coords.y1 + segments[index][1].y};
        lv_draw_line(draw, &line, &start, &end);
    }
}

static void BuildEditor(lv_obj_t *screen)
{
    schedule_editor = Panel(screen, 0, 0, 360, 360, 0);
    MediaColor(schedule_editor, MEDIA_BACKGROUND);
    Mask(schedule_editor, 180, 53, &alarm_editor_title, MEDIA_TEXT);
    delete_button = Panel(schedule_editor, 257, 33, 40, 40, 20);
    MediaColor(delete_button, MEDIA_SELECTED);
    lv_obj_add_flag(delete_button, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(delete_button, DeleteAlarm, LV_EVENT_CLICKED, NULL);
    lv_obj_add_event_cb(delete_button, DrawDeleteIcon, LV_EVENT_DRAW_MAIN_END, NULL);
    lv_obj_t *band = Panel(schedule_editor, 96, 104, 168, 46, 22);
    MediaColor(band, MEDIA_SELECTED);
    BuildWheel(0, 24);
    BuildWheel(1, 60);
    Mask(schedule_editor, 180, 125, &alarm_colon, MEDIA_TEXT);
    repeat_caption = Mask(schedule_editor, 180, 184, &alarm_repeat, MEDIA_MUTED);
    repeat_label.object = Ui_Label(schedule_editor, 184, 170, "");
    lv_obj_set_style_text_font(repeat_label.object, &petbox_ui_font, 0);
    MediaStyle(repeat_label.object, MEDIA_MUTED, LV_STYLE_TEXT_COLOR, 0);

    static const lv_img_dsc_t *const days[ALARM_DAYS] = { // Маски дней по номеру tm_wday
        &day_sun, &day_mon, &day_tue, &day_wed, &day_thu, &day_fri, &day_sat
    };
    for (unsigned index = 0; index < ALARM_DAYS; ++index) {
        unsigned day = (index + 1) % ALARM_DAYS;
        lv_obj_t *target = Panel(schedule_editor, 47 + 38 * index, 193, 38, 44, 0);
        lv_obj_add_flag(target, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_event_cb(target, DayChanged, LV_EVENT_CLICKED, (void *)(uintptr_t)day);
        lv_obj_t *pill = day_buttons[day] = Panel(target, 2, 4, 34, 36, 17);
        MediaColor(pill, MEDIA_SELECTED);
        MediaStyle(pill, MEDIA_ACCENT, LV_STYLE_BG_COLOR, LV_STATE_CHECKED);
        lv_obj_t *caption = Mask(pill, 17, 18, days[day], MEDIA_TEXT);
        MediaStyle(caption, MEDIA_ON_ACCENT, LV_STYLE_IMG_RECOLOR, LV_STATE_CHECKED);
    }
    Mask(schedule_editor, 126, 249, &alarm_level, MEDIA_MUTED);
    InitDigits(&volume_value, schedule_editor, 2);
    volume_slider = lv_slider_create(schedule_editor);
    /* Шкала использует нижнюю хорду с запасом для ручки. */
    lv_obj_set_size(volume_slider, 250, 8);
    lv_slider_set_range(volume_slider, 0, VOLUME_LEVEL_MAX);
    lv_obj_set_pos(volume_slider, 55, EDIT_VOLUME_Y);
    MediaStyle(volume_slider, MEDIA_TRACK, LV_STYLE_BG_COLOR, LV_PART_MAIN);
    lv_obj_set_style_bg_opa(volume_slider, LV_OPA_COVER, LV_PART_MAIN);
    MediaStyle(volume_slider, MEDIA_ACCENT, LV_STYLE_BG_COLOR, LV_PART_INDICATOR);
    MediaStyle(volume_slider, MEDIA_ACCENT, LV_STYLE_BG_COLOR, LV_PART_KNOB);
    lv_obj_set_style_pad_all(volume_slider, 8, LV_PART_KNOB);
    lv_obj_set_ext_click_area(volume_slider, 17);
    lv_obj_add_event_cb(volume_slider, VolumeChanged, LV_EVENT_VALUE_CHANGED, NULL);
    lv_obj_t *done = Panel(schedule_editor, 114, 299, 132, 43, 22);
    MediaColor(done, MEDIA_ACCENT);
    lv_obj_add_flag(done, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(done, SaveEditor, LV_EVENT_CLICKED, NULL);
    Mask(done, 66, 21, &alarm_done, MEDIA_ON_ACCENT);
}

void AlarmScreen_Build(lv_obj_t *screen, App_t *app, bool (*allow_click)(void))
{
    click_allowed = allow_click;
    device = app;
    BuildList(screen);
    BuildEditor(screen);
    lv_obj_add_flag(schedule_editor, LV_OBJ_FLAG_HIDDEN);
}

void AlarmScreen_Open(void)
{
    lv_obj_scroll_to_y(list_scroll, 0, LV_ANIM_OFF);
    ListVisible();
}

bool AlarmScreen_Back(void)
{
    if (!EditorVisible())
        return false;
    ListVisible();
    return true;
}

static bool VolumeSliderAt(int x, int y)
{
    lv_point_t point = {x, y}; // Координаты касания на дисплее
    return lv_obj_hit_test(volume_slider, &point);
}

void AlarmScreen_PointerDown(int x, int y)
{
    if (!EditorVisible() || !VolumeSliderAt(x, y))
        StopVolumePreview();
}

bool AlarmScreen_DragAt(int x, int y, bool horizontal)
{
    if (!EditorVisible())
        return !horizontal && x >= 64 && x < 296 && y >= LIST_Y && y < LIST_Y + LIST_HEIGHT;
    if (horizontal)
        return VolumeSliderAt(x, y);
    return x >= WHEEL_X - WHEEL_WIDTH / 2 && x < WHEEL_X + WHEEL_DX + WHEEL_WIDTH / 2 &&
        y >= WHEEL_Y && y < WHEEL_Y + WHEEL_HEIGHT;
}

static void Acknowledge(lv_event_t *event)
{
    if (device->alarms.ringing)
        App_AlarmAcknowledge(device, (bool)(uintptr_t)lv_event_get_user_data(event));
}

void AlarmScreen_BuildNotice(lv_obj_t *face, App_t *app)
{
    device = app;
    notice = Panel(face, 0, 0, 360, 360, 0);
    MediaColor(notice, MEDIA_BACKGROUND);
    lv_obj_add_flag(notice, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_event_cb(notice, Acknowledge, LV_EVENT_CLICKED, (void *)(uintptr_t)true);
    Mask(notice, 180, 53, &alarm_editor_title, MEDIA_TEXT);
    lv_obj_t *badge = Panel(notice, 154, 82, 52, 52, 26);
    MediaColor(badge, MEDIA_SELECTED);
    Mask(badge, 26, 26, &alarm_icon, MEDIA_ACCENT);
    InitDigits(&notice_value, notice, 5);
    Mask(notice, 180, 222, &alarm_snooze_hint, MEDIA_MUTED);
    Mask(notice, 180, 242, &alarm_snooze_delay, MEDIA_MUTED);
    lv_obj_t *stop = Panel(notice, 109, 266, 142, 52, 26);
    MediaColor(stop, MEDIA_ACCENT);
    lv_obj_add_flag(stop, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(stop, Acknowledge, LV_EVENT_CLICKED, NULL);
    Mask(stop, 71, 26, &alarm_stop, MEDIA_ON_ACCENT);
}

void AlarmScreen_Notice(void)
{
    unsigned ringing = device->alarms.ringing;
    if (!ringing) {
        lv_obj_add_flag(notice, LV_OBJ_FLAG_HIDDEN);
        return;
    }
    unsigned index = 0;
    while (index < ALARM_COUNT - 1 && !(ringing & (1u << index)))
        ++index;
    const AlarmConfig_t *alarm = &device->settings.alarms[index];
    SetTime(&notice_value, 180, 172, alarm, petbox_carousel_digits);
    lv_obj_move_foreground(notice);
    lv_obj_clear_flag(notice, LV_OBJ_FLAG_HIDDEN);
}

/* Плашка на верхнем слое оставляет сенсорный ввод открытому экрану */
void AlarmScreen_BuildReminder(lv_obj_t *layer)
{
    reminder_notice = lv_obj_create(layer);
    lv_obj_remove_style_all(reminder_notice);
    lv_obj_set_size(reminder_notice, 186, 43);
    lv_obj_align(reminder_notice, LV_ALIGN_TOP_MID, 0, 21);
    lv_obj_set_style_radius(reminder_notice, 17, 0);
    MediaColor(reminder_notice, MEDIA_SELECTED);
    lv_obj_clear_flag(reminder_notice, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_CLICK_FOCUSABLE | LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(reminder_notice, LV_OBJ_FLAG_HIDDEN);
    reminder_label.object = Ui_Label(reminder_notice, 21, 176, "");
    MediaLabel(reminder_label.object, &petbox_ui_font, MEDIA_TEXT);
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
