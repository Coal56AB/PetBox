#include "recordings_screen.h"

#include "ui/widgets.h"

enum { DELETE_CONFIRM_MS = 8000, DELETE_COLOR = 0x643a43, DELETE_ARMED_COLOR = 0x874c54,
    DELETE_TEXT_COLOR = 0xffb39f, CONTROL_MUTED = 0x7d969c };
typedef enum { RECORDINGS_PREVIOUS, RECORDINGS_NEXT, RECORDINGS_PLAY, RECORDINGS_DELETE } RecordingsAction_t;

static App_t *device;
static lv_obj_t *previous_button, *next_button, *delete_button;
static Label_t selection_label, duration_label, status_label, play_label, delete_label;
static TransportButton_t transport;
static bool delete_armed;
static unsigned confirmed_number;  // Номер подтверждаемого файла, ноль для RAM
static uint32_t confirmation_ms;    // Момент запроса подтверждения по шкале LVGL, мс

static bool HasSelection(const AudioStatus_t *audio)
{
    return audio->card ? audio->archive_count && audio->archive_number : audio->saved;
}

static bool CanUse(const AudioStatus_t *audio)
{
    return audio->ready && audio->mode == AUDIO_QUIET && !audio->archive_playing && !device->alarms.ringing;
}

static unsigned SelectedNumber(const AudioStatus_t *audio)
{
    return audio->card ? audio->archive_number : 0;
}

/* Подтверждение относится к номеру, который был показан при первом нажатии */
static bool Confirmed(unsigned number)
{
    return delete_armed && confirmed_number == number && lv_tick_elaps(confirmation_ms) < DELETE_CONFIRM_MS;
}

static void ClickRecordings(lv_event_t *event)
{
    const AudioStatus_t *audio = &device->audio;
    RecordingsAction_t action = (RecordingsAction_t)(uintptr_t)lv_event_get_user_data(event);
    if (action != RECORDINGS_DELETE)
        delete_armed = false;

    switch (action) {
    case RECORDINGS_PREVIOUS:
    case RECORDINGS_NEXT:
        if (CanUse(audio) && audio->card && audio->archive_count)
            App_Audio(device, action == RECORDINGS_PREVIOUS ? AUDIO_ARCHIVE_PREVIOUS : AUDIO_ARCHIVE_NEXT);
        break;
    case RECORDINGS_PLAY:
        if (audio->archive_playing)
            App_Audio(device, AUDIO_STOP);
        else if (CanUse(audio) && HasSelection(audio))
            App_Audio(device, AUDIO_ARCHIVE_PLAY);
        break;
    case RECORDINGS_DELETE:
        if (CanUse(audio) && HasSelection(audio)) {
            unsigned number = SelectedNumber(audio);
            if (Confirmed(number)) {
                delete_armed = false;
                App_DeleteRecording(device, confirmed_number);
            }
            else {
                confirmed_number = number;
                confirmation_ms = lv_tick_get();
                delete_armed = true;
            }
        }
        break;
    }

    RecordingsScreen_Refresh();
}

static lv_obj_t *Button(lv_obj_t *screen, int x, int y, int width, const char *caption, RecordingsAction_t action)
{
    lv_obj_t *label = Ui_Button(screen, x, y, width, caption);
    lv_obj_add_event_cb(lv_obj_get_parent(label), ClickRecordings, LV_EVENT_CLICKED, (void *)(uintptr_t)action);
    return label;
}

static void Show(lv_obj_t *object, bool visible)
{
    if (visible)
        lv_obj_clear_flag(object, LV_OBJ_FLAG_HIDDEN);
    else
        lv_obj_add_flag(object, LV_OBJ_FLAG_HIDDEN);
}

static void Enable(lv_obj_t *button, bool enabled)
{
    if (enabled)
        lv_obj_clear_state(button, LV_STATE_DISABLED);
    else
        lv_obj_add_state(button, LV_STATE_DISABLED);
}

static lv_obj_t *Arrow(lv_obj_t *screen, int x, const char *caption, RecordingsAction_t action)
{
    lv_obj_t *label = Button(screen, x, 120, 52, caption, action);
    lv_obj_t *button = lv_obj_get_parent(label);
    lv_obj_set_style_bg_color(button, lv_color_hex(0x1b3741), LV_STATE_DISABLED);
    lv_obj_set_style_text_color(label, lv_color_hex(CONTROL_MUTED), LV_STATE_DISABLED);
    return button;
}

void RecordingsScreen_Build(lv_obj_t *screen, App_t *app)
{
    device = app;
    Ui_Label(screen, 40, 190, "Записи");
    selection_label.object = Ui_Label(screen, 120, 198, "");
    lv_obj_set_style_text_color(selection_label.object, lv_color_hex(MINT), 0);
    duration_label.object = Ui_Label(screen, 159, 160, "");
    status_label.object = Ui_Label(screen, 190, 242, "");
    previous_button = Arrow(screen, 66, "<", RECORDINGS_PREVIOUS);
    next_button = Arrow(screen, 294, ">", RECORDINGS_NEXT);
    play_label.object = Button(screen, 180, 236, 132, "Пуск", RECORDINGS_PLAY);
    Ui_TransportAttach(&transport, play_label.object, TRANSPORT_PLAY);
    lv_obj_set_style_bg_color(transport.button, lv_color_hex(MINT), 0);
    lv_obj_set_style_bg_color(transport.button, lv_color_hex(WHITE), LV_STATE_PRESSED);
    lv_obj_set_style_bg_color(transport.button, lv_color_hex(CARD), LV_STATE_DISABLED);
    lv_obj_set_style_text_color(play_label.object, lv_color_hex(INK), 0);

    delete_label.object = Button(screen, 180, 289, 164, "Удалить", RECORDINGS_DELETE);
    delete_button = lv_obj_get_parent(delete_label.object);
    lv_obj_set_style_bg_color(delete_button, lv_color_hex(DELETE_COLOR), 0);
    lv_obj_set_style_bg_color(delete_button, lv_color_hex(DELETE_ARMED_COLOR), LV_STATE_CHECKED);
    lv_obj_set_style_text_color(delete_label.object, lv_color_hex(DELETE_TEXT_COLOR), 0);
    RecordingsScreen_Refresh();
}

void RecordingsScreen_Leave(void)
{
    delete_armed = false;
}

void RecordingsScreen_Refresh(void)
{
    const AudioStatus_t *audio = &device->audio;
    bool selected = HasSelection(audio);
    bool usable = CanUse(audio);
    unsigned number = SelectedNumber(audio);
    if (!selected || !usable || !Confirmed(number))
        delete_armed = false;

    bool can_browse = audio->card && (audio->archive_count > 1 || (audio->archive_count && !selected));
    Show(previous_button, can_browse);
    Show(next_button, can_browse);
    Enable(previous_button, usable);
    Enable(next_button, usable);
    Enable(lv_obj_get_child(previous_button, 0), usable);
    Enable(lv_obj_get_child(next_button, 0), usable);
    Show(transport.button, selected || audio->archive_playing);
    Enable(transport.button, usable || audio->archive_playing);
    lv_obj_set_style_text_color(play_label.object, lv_color_hex(usable || audio->archive_playing ? INK : CONTROL_MUTED), 0);
    Ui_TransportUpdate(&transport, audio->archive_playing ? TRANSPORT_STOP : TRANSPORT_PLAY);
    Ui_Text(&play_label, "%s", audio->archive_playing ? "Стоп" : "Пуск");
    Show(delete_button, selected && usable);
    if (delete_armed)
        lv_obj_add_state(delete_button, LV_STATE_CHECKED);
    else
        lv_obj_clear_state(delete_button, LV_STATE_CHECKED);
    Ui_Text(&delete_label, "%s", delete_armed ? "Да, удалить" : "Удалить");

    lv_obj_set_y(selection_label.object, (selected || can_browse ? 120 : 162) - 13);
    if (selected) {
        unsigned ms = audio->card ? audio->archive_ms : audio->recorded_ms;
        if (audio->card)
            Ui_Text(&selection_label, "%05u", number);
        else
            Ui_Text(&selection_label, "В памяти");
        Ui_Text(&duration_label, "%u:%02u", ms / 60000, ms / 1000 % 60);
    }
    else {
        Ui_Text(&selection_label, "%s", audio->card && audio->archive_count ? "Выберите запись" : "Нет записей");
        Ui_Text(&duration_label, "");
    }
    const char *status = !audio->ready ? "Звук недоступен" : audio->error ? "Ошибка аудио" :
        audio->archive_playing || usable ? "" : audio->mode == AUDIO_RECORD ? "Идет запись" : "Звук занят";
    Ui_Text(&status_label, "%s", status);
}
