#include "ui.h"
#include "input/gesture.h"
#include "games/game_screen.h"
#include "pet/face.h"
#include "pet/name_screen.h"
#include "pet/night_screen.h"
#include "pet/personal_screen.h"
#include "palette_picker.h"
#include "widgets.h"
#include "clock_face.h"
#include "utility_art.h"
#include "welcome_screen.h"
#include "app/alarm_screen.h"
#include "app/settings_backup_screen.h"
#include "audio/recordings_screen.h"
#include "audio/speech_screen.h"
#include "message_history.h"
#include "network/message_service.h"
#include "network/setup_portal.h"
#include "audio/tracks_screen.h"
#include "network/network.h"
#include "network/hosted_music.h"
#include "network/network_screen.h"
#include "network/weather_screen.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "esp_app_desc.h"
#include "esp_heap_caps.h"
#include "lvgl.h"
#include "diagnostics/performance.h"

LV_FONT_DECLARE(petbox_font);
LV_FONT_DECLARE(lv_font_montserrat_48);
/* Основные утилиты идут подряд в порядке вертикального листания */
typedef enum { FACE, CLOCK, TIMER, RECORDER, PLAYER, SETTINGS, CONNECTIONS, DIAGNOSTICS, EDITOR, ALARMS, PALETTE,
    SOUND_LOCATOR, PACE_METER, GAME_LIST, GAME_PLAY, NETWORK_PAGE, NETWORK_SETUP_PAGE, ARCHIVE_PAGE, TRACKS_PAGE,
    SPEECH_PAGE, PET_NAME_PAGE, NIGHT_PAGE, BACKUP_PAGE, UTILITY_PREFS, PERSONAL_PAGE, MESSAGE_HISTORY, WEATHER_PAGE,
    WELCOME_PAGE, PAGE_COUNT } Page_t;
typedef enum { GO_SETTINGS, GO_EDIT, GO_PALETTE, GO_LOCATOR, GO_MEASURE, GO_ALARMS, GO_NETWORK, GO_RECORDINGS,
    GO_TRACKS, GO_PET_NAME, GO_NIGHT, GO_BACKUP, GO_DEVICE, GO_NETWORK_SETUP, GO_PERSONAL, GO_SPEECH, GO_HISTORY, LESS, MORE, ACTION, SECONDARY, NEXT, PREVIOUS, PERF,
    DEVICE_DETAILS, PICK_EYES, PICK_EXPRESSION, PICK_CHEEKS, PICK_BACKGROUND, PICK_BROWS,
    PALETTE_RESET, CLOCK_AUTO, CLOCK_ZONE_CITY, CLOCK_ZONE_MANUAL, SEEK_BACK, SEEK_FORWARD, MUSIC_SHUFFLE, MUSIC_REPEAT,
    CLOCK_WEATHER_LOCATION, CLOCK_TRANSITION, SETTINGS_MORE, MUSIC_LOCAL, MUSIC_YANDEX, MUSIC_VK,
    OPEN_UTILITY_PREFS, REPLAY_WELCOME, GO_ADVANCED } Action_t;
typedef enum { DATE_YEAR, DATE_MONTH, DATE_DAY, DATE_HOUR, DATE_MINUTE, DATE_ZONE, DATE_FIELDS } DateField_t;
typedef struct {
    lv_obj_t *root;         // Постоянный экран
    Label_t value, detail;  // Значение и пояснение
    Label_t action;         // Изменяемая подпись главной кнопки
} View_t;
static View_t pages[PAGE_COUNT];
static App_t *app;
static TouchGesture_t touch;
static bool screen_loading;
static bool face_control_touch; // Начавшееся на кнопке касание остается у LVGL
static PetColor_t color_role;
static uint32_t draft_colors[PET_COLOR_COUNT];   // RGB888 по детали лица
static lv_color_t preview_colors[PET_COLOR_COUNT]; // Видимые цвета миниатюры по детали лица
static lv_color_t preview_pupil;
static lv_obj_t *role_buttons[PET_COLOR_COUNT];  // Кнопка выбора детали по PetColor_t
static lv_obj_t *palette_preview;
static lv_obj_t *sound_ring;
static SoundBearing_t ring_projection = BEARING_UNKNOWN;

static int64_t startup_profile_until_ms;
#ifdef PETBOX_FACE_GIFT
static bool welcome_active; // Пользователь выполняет шаги знакомства
static bool welcome_restart; // Новые подключения применяются после перезапуска
static bool welcome_close_setup; // Сетевой задаче еще нужна команда закрытия
static int64_t welcome_setup_until; // Ожидаемый срок запуска точки, мс
static WelcomeStep_t welcome_step; // Текущий шаг знакомства
static lv_obj_t *practice_hint; // Подсказка поверх часов во время практики
static lv_obj_t *settings_welcome; // Повтор знакомства в дополнительных настройках
#endif

static Page_t page, target;
#ifdef PETBOX_FACE_GIFT
/* Первый запуск и повтор используют одну последовательность экранов. */
static void StartWelcome(void)
{
    welcome_active = true;
    welcome_restart = false;
    welcome_setup_until = 0;
    welcome_step = WELCOME_START;
    target = WELCOME_PAGE;
}

/* Команда запускает временную сеть, а повтор доступен после отказа. */
static void StartWelcomeSetup(void)
{
    if (Network_Request(NETWORK_BEGIN_WELCOME_SETUP))
        welcome_setup_until = App_Now() + 5000;
}

/* Практика начинается после закрытия настроек из браузера или явного пропуска. */
static void PracticeWelcome(void)
{
    if (welcome_step == WELCOME_NETWORK) {
        welcome_restart = SetupPortal_RestartNeeded();
        welcome_close_setup = true;
    }
    WelcomeScreen_CloseQr();
    welcome_step = WELCOME_PRACTICE;
}

/* Кнопка завершает настройку и при необходимости применяет подключения. */
static void ChooseWelcome(WelcomeAction_t action)
{
    if (screen_loading || touch.skip_click || target != WELCOME_PAGE)
        return;
    if (action == WELCOME_SKIP) {
        if (welcome_step == WELCOME_START || welcome_step == WELCOME_NETWORK)
            PracticeWelcome();
        else if (welcome_step == WELCOME_PRACTICE)
            welcome_step = WELCOME_DONE;
    }
    else if (action == WELCOME_NEXT && welcome_step == WELCOME_DONE) {
        Services_FinishWelcome(welcome_restart);
        welcome_active = false;
        target = FACE;
    }
    else if (action == WELCOME_OPEN && welcome_step == WELCOME_START) {
        welcome_step = WELCOME_NETWORK;
        StartWelcomeSetup();
    }
    else if (action == WELCOME_OPEN && welcome_step == WELCOME_NETWORK) {
        NetworkSetupInfo_t info;
        if (Network_SetupInfo(&info) && !info.usb)
            WelcomeScreen_WifiQr(&info);
        else
            StartWelcomeSetup();
    }
}
#endif
static Page_t last_utility = CLOCK, prefs_owner = CLOCK;
static Label_t prefs_title, prefs_primary, prefs_second, prefs_value, clock_transition;
static lv_obj_t *clock_location, *prefs_done;
static lv_obj_t *prefs_minus, *prefs_plus;
static Label_t settings_more;
static lv_obj_t *settings_palette, *settings_locator, *settings_device, *settings_advanced;
static lv_obj_t *music_sources[MUSIC_ORIGIN_COUNT]; // Кнопки по источнику музыки
static Label_t music_source_status;
static lv_obj_t *clock_period_minus, *clock_period_plus, *clock_alarm_button;
static Label_t clock_period_value;
static const unsigned clock_period_seconds[] = {5, 10, 15, 20, 30, 45, 60, 120}; // Период по индексу поля, с
static int64_t clock_slide_started_ms; // Вход на экран часов, мс
static bool clock_weather_focus, clock_weather_target; // Вид прогноза на экране и цель перехода
static Page_t speech_return = RECORDER; // Экран, с которого открыли запись
static bool wake_speech; // Открытый голосовой разговор с главного экрана
static int64_t wake_next_ms; // Момент повторного захвата или возврата, мс
static int64_t wake_reconnect_until_ms; // Крайний срок ожидания сети в разговоре, мс
static bool sleep_clock_visible; // Часы замещают мимику после засыпания
enum { SLEEP_FACE_MS = 45000 }; // Лицо перед появлением часов, мс

bool Ui_FaceVisible(void)
{
    return page == FACE && target == FACE && !screen_loading;
}

bool Ui_SleepClockVisible(void)
{
    return sleep_clock_visible;
}
static bool profile, setting_clock;
/* Скрытые замеры остаются совместимыми с сохраненными данными версии 5 */
static const Setting_t settings_basic[] = { SET_LIGHT, SET_VOLUME, SET_SOUNDS, SET_SLEEP,
    SET_DETAIL, SET_DND, SET_TEMPERAMENT }; // Параметр по номеру в основном списке
static const Setting_t settings_advanced_fields[] = { SET_SENSE, SET_EMPTY_MV, SET_FULL_MV, SET_MIC_FLIP }; // Параметр в подробном списке
static bool settings_detailed; // Открыты дополнительные параметры
static const unsigned settings_basic_count = sizeof(settings_basic) / sizeof(*settings_basic); // Основных параметров
static const unsigned settings_advanced_count = sizeof(settings_advanced_fields) / sizeof(*settings_advanced_fields); // Дополнительных параметров
static unsigned settings_basic_index; // Последний основной параметр
static unsigned setting_index; // Номер параметра в открытом списке
static unsigned setting_field; // Выбранный параметр

/* Возврат из дополнительных параметров восстанавливает основной список. */
static void CloseAdvancedSettings(void)
{
    settings_detailed = false;
    setting_index = settings_basic_index;
    setting_field = settings_basic[setting_index];
}
static lv_obj_t *setting_minus, *setting_plus, *measure_button, *pet_name_button, *night_button;
static Label_t settings_title;
static bool measuring, short_sample;
static const char *const pace_names[PACE_COUNT] = {
    [PACE_FOLLOW] = "Веду пальцем", [PACE_STROKE] = "Глажу", [PACE_TICKLE] = "Смешу"
};
static DateField_t date_field;
static struct tm editor;
static int editor_zone;        // Смещение UTC в четвертях часа
static bool editor_auto, editor_by_city, editor_time_changed;
static lv_obj_t *clock_auto_button, *clock_city_button, *clock_manual_button, *clock_minus, *clock_plus;
static int64_t next_frame;
static PetMood_t drawn_mood; // Последняя отрисованная эмоция на лице
static Label_t clock_power, replay_action, device_version;
#ifdef PETBOX_FACE_GIFT
static lv_obj_t *recorder_speech;
#endif
static lv_obj_t *recorder_archive;
static bool device_expanded;
static bool device_has_personal;
static TransportButton_t timer_control, player_control, record_control, replay_control;
static lv_obj_t *timer_reset;
static lv_obj_t *timer_minus, *timer_plus;
static enum { TIMER_COUNTDOWN, TIMER_STOPWATCH, TIMER_POMODORO, TIMER_MODE_COUNT } timer_view;
static lv_obj_t *memory_names[MEMORY_COUNT]; // Подпись пула по MemoryKind_t
static lv_obj_t *device_details, *device_backup, *device_personal;
static TransportButton_t player_previous, player_next, player_shuffle, player_repeat;
static lv_obj_t *player_list;
static Label_t player_volume;
static lv_obj_t *player_seek_back, *player_seek_forward;
static lv_obj_t *player_progress; // Шкала показывает положение при известной длительности
static lv_obj_t *player_note, *player_cover; // Заглушка и обложка текущего трека
static lv_img_dsc_t player_cover_image; // Дескриптор и буфер принадлежат графическому потоку
static uint64_t player_cover_revision; // Номер загруженной в буфер обложки
static Label_t player_elapsed, player_duration; // Подписи прошедшего и полного времени
static Label_t face_track; // Название текущего трека под лицом во время танца
static unsigned track_first; // Первый номер страницы от 1
static unsigned track_hosted_total; // Число позиций сетевого списка
static unsigned track_shown; // Первый номер страницы, видимой на экране
static unsigned track_playlist; // Номер сетевого списка либо вкладки плейлистов
static unsigned track_catalog_first; // Страница каталога для возврата из плейлиста
static MusicOrigin_t track_origin; // Источник библиотеки на открытом экране
static char track_catalog_names[AUDIO_TRACK_PAGE_SIZE][AUDIO_TRACK_TITLE_BYTES]; // Названия по строке каталога
static uint32_t track_request_at; // Время принятия запроса сетевого списка, мс
static bool track_page_requested; // Запрос страницы принят владельцем списка
static Label_t free_memory[MEMORY_COUNT]; // Свободные КБ по MemoryKind_t

static bool IsUtility(Page_t id)
{
    return id >= CLOCK && id <= CONNECTIONS;
}

/* Кольцевой порядок дает доступ к настройкам и системе также от часов вниз */
static Page_t NextUtility(Page_t id, int step)
{
    int count = CONNECTIONS - CLOCK + 1;
    return (Page_t)(CLOCK + (id - CLOCK + count + step) % count);
}

/* Календарное поле остается в допустимом диапазоне после изменения месяца */
static void EditDate(int step)
{
    if (date_field == DATE_ZONE) {
        if (!editor_by_city)
            editor_zone = LV_CLAMP(-CLOCK_ZONE_ZERO, editor_zone + step, CLOCK_ZONE_MAX - CLOCK_ZONE_ZERO);
        return;
    }

    editor_time_changed = true;
    int year = editor.tm_year + 1900, month = editor.tm_mon + 1;
    switch (date_field) {
    case DATE_YEAR: editor.tm_year = 100 + (editor.tm_year - 100 + step + 100) % 100; break;
    case DATE_MONTH: editor.tm_mon = (editor.tm_mon + step + 12) % 12; break;
    case DATE_DAY: {
        int days = Board_MonthDays(year, month);
        editor.tm_mday = 1 + (editor.tm_mday - 1 + step + days) % days;
        break;
    }
    case DATE_HOUR: editor.tm_hour = (editor.tm_hour + step + 24) % 24; break;
    case DATE_MINUTE: editor.tm_min = (editor.tm_min + step + 60) % 60; break;
    default: break;
    }
    int days = Board_MonthDays(editor.tm_year + 1900, editor.tm_mon + 1);
    if (editor.tm_mday > days)
        editor.tm_mday = days;
}

static void RefreshUtilityPrefs(void);

/* Зарезервированное значение выбирает штатное перетекание. */
static ClockAnimation_t ClockAnimation(uint16_t flags)
{
    unsigned value = (flags & UTILITY_CLOCK_ANIMATION_MASK) >> UTILITY_CLOCK_ANIMATION_SHIFT;
    return value <= CLOCK_ANIMATION_CUT ? (ClockAnimation_t)value : CLOCK_ANIMATION_MORPH;
}

/* Общая страница использует параметры открытой утилиты. */
static void ChangeUtilityPrefs(Action_t action)
{
    if (action == SECONDARY) {
        target = prefs_owner;
        return;
    }
    if (prefs_owner == SETTINGS) {
        if (action == GO_PALETTE)
            target = PALETTE;
        else if (action == GO_LOCATOR)
            target = SOUND_LOCATOR;
        else if (action == GO_DEVICE)
            target = DIAGNOSTICS;
        else if (action == GO_ADVANCED) {
            settings_basic_index = setting_index;
            setting_index = 0;
            setting_field = settings_advanced_fields[0];
            settings_detailed = true;
            target = SETTINGS;
        }
#ifdef PETBOX_FACE_GIFT
        else if (action == REPLAY_WELCOME && !app->alarms.ringing) {
            StartWelcome();
        }
#endif
        return;
    }
    uint16_t *flags = &app->settings.utility_flags;
    if (prefs_owner == PLAYER) {
        if (action == LESS || action == MORE)
            App_Adjust(app, SET_VOLUME, action == LESS ? -5 : 5);
        else if (action >= MUSIC_LOCAL && action <= MUSIC_VK)
            App_SelectMusicOrigin(app, (MusicOrigin_t)(action - MUSIC_LOCAL));
    }
    else if (prefs_owner == CLOCK && action != ACTION) {
        if (action == CLOCK_WEATHER_LOCATION) {
            target = WEATHER_PAGE;
            return;
        }
        if (action == NEXT) {
            uint16_t mode = (*flags & UTILITY_CLOCK_SLIDESHOW) ? 0 :
                (*flags & UTILITY_CLOCK_WEATHER_FOCUS) ? UTILITY_CLOCK_SLIDESHOW : UTILITY_CLOCK_WEATHER_FOCUS;
            *flags = (*flags & ~(UTILITY_CLOCK_SLIDESHOW | UTILITY_CLOCK_WEATHER_FOCUS |
                UTILITY_CLOCK_NO_WEATHER)) | mode;
        }
        else if (action == CLOCK_TRANSITION) {
            unsigned next = (ClockAnimation(*flags) + 1) % (CLOCK_ANIMATION_CUT + 1);
            *flags = (*flags & ~UTILITY_CLOCK_ANIMATION_MASK) | (next << UTILITY_CLOCK_ANIMATION_SHIFT);
        }
        else if (*flags & UTILITY_CLOCK_SLIDESHOW) {
            int index = (*flags & UTILITY_CLOCK_PERIOD_MASK) >> UTILITY_CLOCK_PERIOD_SHIFT;
            int last = sizeof(clock_period_seconds) / sizeof(*clock_period_seconds) - 1;
            index = action == MORE ? LV_MIN(index + 1, last) : LV_MAX(index - 1, 0);
            *flags = (*flags & ~UTILITY_CLOCK_PERIOD_MASK) | (index << UTILITY_CLOCK_PERIOD_SHIFT);
        }
        Services_Save(&app->settings);
    }
    else if (prefs_owner == TIMER && action == ACTION) {
        unsigned mode = ((*flags & UTILITY_TIMER_MODE_MASK) >> UTILITY_TIMER_MODE_SHIFT) + 1;
        timer_view = mode % TIMER_MODE_COUNT;
        *flags = (*flags & ~UTILITY_TIMER_MODE_MASK) | (timer_view << UTILITY_TIMER_MODE_SHIFT);
        Services_Save(&app->settings);
    }
    else if (action == ACTION || action == NEXT) {
        static const uint16_t toggles[] = {
            [CLOCK] = UTILITY_CLOCK_TEXT, [WEATHER_PAGE] = UTILITY_WEATHER_COMPACT,
            [RECORDER] = UTILITY_RECORDER_NO_METER, [CONNECTIONS] = UTILITY_CONNECTION_STATIC
        };
        *flags ^= toggles[prefs_owner];
        if (prefs_owner == CONNECTIONS)
            NetworkScreen_AnimationEnabled((*flags & UTILITY_CONNECTION_STATIC) == 0);
        Services_Save(&app->settings);
    }
    RefreshUtilityPrefs();
}

static void ApplyUtilityStyle(Page_t id);
static void ShowPalette(void);
static void SavePalette(void);

/* Календарь и будильники возвращаются к часам */
static void CloseClockEditor(void)
{
    target = CLOCK;
}

/* Редактор меняет поле при коротком касании и удержании */
static void DateStep(lv_event_t *event)
{
    if (page == EDITOR && target == page && !screen_loading && !touch.skip_click && !touch.blocked) {
        Action_t action = (Action_t)(intptr_t)lv_event_get_user_data(event);
        EditDate(action == LESS ? -1 : 1);
    }
}

static bool PersonalAvailable(void)
{
    const struct tm *date = app->sensors.clock_valid ? &app->sensors.date : NULL;
    return Audio_PersonalAvailableAt(date) && (Audio_PersonalNote() || app->audio.personal_audio);
}

static bool PersonalInputAllowed(void)
{
    return !screen_loading && !touch.skip_click && target == PERSONAL_PAGE && !app->alarms.ringing &&
        PersonalAvailable();
}

static void TogglePersonalAudio(void)
{
    App_Audio(app, AUDIO_PERSONAL_TOGGLE);
}

/* Навигация откладывается до выхода из обработчика LVGL */
static void Click(lv_event_t *event)
{
    if (screen_loading || touch.skip_click || target != page)
        return;
    Action_t action = (Action_t)(intptr_t)lv_event_get_user_data(event);
    if (page == UTILITY_PREFS) {
        ChangeUtilityPrefs(action);
        return;
    }
    if (action == OPEN_UTILITY_PREFS) {
        prefs_owner = page;
        target = UTILITY_PREFS;
        return;
    }
    static const Page_t destination[] = { SETTINGS, EDITOR, PALETTE, SOUND_LOCATOR, PACE_METER, ALARMS, NETWORK_PAGE,
        ARCHIVE_PAGE, TRACKS_PAGE, PET_NAME_PAGE, NIGHT_PAGE, BACKUP_PAGE, DIAGNOSTICS, NETWORK_SETUP_PAGE, PERSONAL_PAGE,
        SPEECH_PAGE };
    if (action <= GO_SPEECH) {
        if (action == GO_SPEECH)
            speech_return = RECORDER;
        if ((action != GO_PERSONAL || PersonalAvailable()) && (action != GO_SPEECH || app->audio.speech_gateway))
            target = destination[action];
        return;
    }
    if (action == GO_HISTORY) {
        target = MESSAGE_HISTORY;
        return;
    }
    int step = action == LESS ? -1 : 1;
    if (page == TIMER) {
        if (timer_view == TIMER_STOPWATCH) {
            if (action == ACTION)
                Stopwatch_Toggle(&app->stopwatch, App_Now());
            else if (action == SECONDARY)
                Stopwatch_Reset(&app->stopwatch);
        }
        else if (timer_view == TIMER_POMODORO) {
            Pomodoro_t *pomodoro = &app->pomodoro;
            if (action == ACTION)
                App_PomodoroToggle(app);
            else if (action == SECONDARY)
                Pomodoro_Reset(pomodoro);
            else
                Pomodoro_SetDuration(pomodoro, pomodoro->phase, (int)pomodoro->minutes[pomodoro->phase] + step);
        }
        else if (action == ACTION)
            App_TimerToggle(app);
        else if (action == SECONDARY)
            App_TimerReset(app);
        else
            App_Duration(app, (int)app->duration_min + step);
    }
    else if (page == PLAYER) {
        if (action == ACTION)
            App_Audio(app, AUDIO_MUSIC_TOGGLE);
        else if (action == NEXT || action == PREVIOUS)
            App_Audio(app, action == NEXT ? AUDIO_NEXT : AUDIO_PREVIOUS);
        else if (action == SEEK_BACK || action == SEEK_FORWARD)
            App_SeekMusic(app, action == SEEK_BACK ? -10 : 10);
        else if (action == MUSIC_SHUFFLE || action == MUSIC_REPEAT)
            App_Audio(app, action == MUSIC_SHUFFLE ? AUDIO_MUSIC_SHUFFLE_TOGGLE : AUDIO_MUSIC_REPEAT_NEXT);
    }
    else if (page == RECORDER) {
        if (action == ACTION)
            App_Audio(app, app->audio.mode == AUDIO_RECORD ? AUDIO_STOP : AUDIO_CAPTURE);
        else
            App_Audio(app, app->audio.mode == AUDIO_REPLAY ? AUDIO_STOP : AUDIO_LAST);
    }
    else if (page == SETTINGS) {
        bool advanced = settings_detailed;
        if (action == SETTINGS_MORE) {
            if (advanced)
                CloseAdvancedSettings();
            prefs_owner = SETTINGS;
            target = UTILITY_PREFS;
        }
        else if (action == PREVIOUS || action == NEXT) {
            const Setting_t *fields = advanced ? settings_advanced_fields : settings_basic;
            unsigned count = advanced ? settings_advanced_count : settings_basic_count;
            setting_index = (setting_index + (action == NEXT ? 1 : count - 1)) % count;
            setting_field = fields[setting_index];
        }
        else if (setting_field < SET_COUNT && (action == LESS || action == MORE)) {
            int amount = setting_field == SET_SLEEP || setting_field == SET_SOUNDS || setting_field == SET_MIC_FLIP ? 1 : 5;
            if (setting_field == SET_EMPTY_MV || setting_field == SET_FULL_MV)
                amount = 10;
            if (setting_field == SET_DETAIL || setting_field == SET_DND || setting_field == SET_TEMPERAMENT)
                amount = 1;
            App_Adjust(app, setting_field, step * amount);
            if (setting_field == SET_DETAIL) {
                device_expanded = false;
                ApplyUtilityStyle(page);
                next_frame = 0;
            }
        }
    }
    else if (page == PALETTE) {
        if (action == PALETTE_RESET) {
            memcpy(draft_colors, pet_default_colors, sizeof(draft_colors));
            SavePalette();
        }
        else
            color_role = (PetColor_t)(action - PICK_EYES);
        ShowPalette();
    }
    else if (page == EDITOR) {
        if (action == NEXT)
            date_field = (date_field + 1) % DATE_FIELDS;
        else if (action == CLOCK_AUTO)
            editor_auto = !editor_auto;
        else if (action == CLOCK_ZONE_CITY || action == CLOCK_ZONE_MANUAL)
            editor_by_city = action == CLOCK_ZONE_CITY;
        else if (action == ACTION) {
            bool write_date = editor_time_changed || (!app->sensors.clock_valid && !editor_auto);
            editor.tm_sec = 0;
            if (!write_date || Services_SetClock(editor)) {
                App_ClockZone(app, editor_zone, editor_auto, editor_by_city);
                CloseClockEditor();
                setting_clock = write_date;
            }
        }
    }
    else if (page == DIAGNOSTICS && action == DEVICE_DETAILS) {
        device_expanded = !device_expanded;
        ApplyUtilityStyle(page);
        next_frame = 0;
    }
    else if (page == DIAGNOSTICS && action == PERF) {
        startup_profile_until_ms = 0;
        profile = !profile;
        Performance_Enable(profile);
        next_frame = 0;
    }
}

/* Плашка кнопки имеет устойчивый размер и простую зону касания */
static lv_obj_t *Button(View_t *view, int x, int y, int width, const char *caption, Action_t action)
{
    lv_obj_t *label = Ui_Button(view->root, x, y, width, caption);
    lv_obj_t *button = lv_obj_get_parent(label);
    if (view == &pages[EDITOR] && (action == LESS || action == MORE)) {
        lv_obj_add_event_cb(button, DateStep, LV_EVENT_SHORT_CLICKED, (void *)(intptr_t)action);
        lv_obj_add_event_cb(button, DateStep, LV_EVENT_LONG_PRESSED, (void *)(intptr_t)action);
        lv_obj_add_event_cb(button, DateStep, LV_EVENT_LONG_PRESSED_REPEAT, (void *)(intptr_t)action);
    }
    else
        lv_obj_add_event_cb(button, Click, LV_EVENT_CLICKED, (void *)(intptr_t)action);
    return label;
}

/* LVGL пропускает опрос при анимации. Снимок сенсора учитывает палец на стыке экранов */
static void ScreenLoaded(lv_event_t *event)
{
    if (lv_event_get_target(event) != pages[page].root)
        return;
    int x, y;
    Gesture_Reset(&touch, Services_Touch(&x, &y, NULL));
    if (page == GAME_PLAY)
        GameScreen_Ready(App_Now());
    screen_loading = false;
}

static void BuildPalette(View_t *view);

/* Кольцо показывает обе позиции с одной задержкой относительно линии микрофонов */
static void DrawSoundRing(lv_event_t *event)
{
    lv_area_t box;
    lv_obj_get_coords(lv_event_get_target(event), &box);
    lv_point_t center = {box.x1 + 180, box.y1 + 180};
    lv_draw_ctx_t *ctx = lv_event_get_draw_ctx(event);
    lv_draw_arc_dsc_t pen;
    lv_draw_arc_dsc_init(&pen);
    pen.width = 8;
    pen.color = Ui_ThemeTone(UI_TONE_CARD);
    lv_draw_arc(ctx, &pen, &center, 172, 0, 360);
    pen.color = Ui_ThemeTone(UI_TONE_ACCENT);
    if (ring_projection == BEARING_UNKNOWN)
        return;

    /* Две зеркальные дуги имеют одну задержку. Вдоль линии микрофонов они совпадают */
    int angle = (int)lroundf(acosf(ring_projection / 100.0f) * 57.29578f);
    int first = (360 + MIC_AXIS_DEG + angle) % 360;
    int second = (360 + MIC_AXIS_DEG - angle) % 360;
    lv_draw_arc(ctx, &pen, &center, 172, (first + 342) % 360, (first + 18) % 360);
    if (first != second)
        lv_draw_arc(ctx, &pen, &center, 172, (second + 342) % 360, (second + 18) % 360);
}

/* Последняя отметка кратко видна после хлопка и затем гаснет */
static void RefreshLocator(View_t *view)
{
    const AudioStatus_t *audio = &app->audio;
    int64_t now = App_Now();
    SoundBearing_t projection = BEARING_UNKNOWN;
    const char *caption;
    if (!audio->ready)
        caption = "Микрофоны недоступны";
    else if (!app->settings.values[SET_SENSE])
        caption = "Чувствительность 0%";
    else if (audio->mode == AUDIO_RECORD)
        caption = "Идет запись";
    else if (audio->mode == AUDIO_MUSIC || audio->mode == AUDIO_REPLAY)
        caption = "Идет воспроизведение";
    else if (audio->bearing_ms && now - audio->bearing_ms <= ACOUSTIC_MARK_MS) {
        projection = App_SoundProjection(app);
        caption = abs(projection) >= 96 ? "Вдоль оси" : "Две позиции";
    }
    else if (!audio->locating)
        caption = "Пауза измерения";
    else if (audio->signal_ms && now - audio->signal_ms <= ACOUSTIC_MARK_MS)
        caption = "Сторона неясна";
    else
        caption = "Тише порога";

    Ui_Text(&view->value, "%s", caption);
    if (audio->ready && audio->mode == AUDIO_QUIET && (audio->locating || !app->settings.values[SET_SENSE]))
        Ui_Text(&view->detail, "Уровень %u%%", audio->level);
    else if (projection != BEARING_UNKNOWN)
        Ui_Text(&view->detail, "Последний отклик");
    else
        Ui_Text(&view->detail, "");
    if (projection != ring_projection) {
        ring_projection = projection;
        lv_obj_invalidate(sound_ring);
    }
}

/* На новой странице прежние строки уступают место состоянию загрузки. */
static void SetTrackPage(unsigned first)
{
    track_first = first;
    track_shown = 0;
    track_page_requested = false;
    TracksScreen_Show(0, 0, 0, NULL);
    TracksScreen_Status("Загрузка");
}

/* Источник и выбранная вкладка задают владельца и состав страницы. */
static void ShowTrackView(TracksView_t view, unsigned playlist, unsigned first, const char *name, bool animate)
{
    track_playlist = playlist;
    track_hosted_total = 0;
    TracksScreen_View(view, name, animate);
    SetTrackPage(first);
}

static void OpenTracks(void)
{
    track_origin = app->audio.music_origin;
    track_catalog_first = 1;
    unsigned number = app->audio.track_number;
    unsigned first = track_origin == MUSIC_ORIGIN_LOCAL && number ?
        (number - 1) / AUDIO_TRACK_PAGE_SIZE * AUDIO_TRACK_PAGE_SIZE + 1 : 1;
    ShowTrackView(track_origin == MUSIC_ORIGIN_LOCAL ? TRACKS_LOCAL : TRACKS_SAVED, 0, first, "", false);
}

static bool TrackInput(void)
{
    return !screen_loading && !touch.skip_click && target == TRACKS_PAGE;
}

static void SelectTrackTab(TracksView_t view)
{
    if (track_origin == MUSIC_ORIGIN_LOCAL || (track_playlist && track_playlist != HOSTED_MUSIC_PLAYLISTS))
        return;
    unsigned playlist = view == TRACKS_PLAYLISTS ? HOSTED_MUSIC_PLAYLISTS : 0;
    if (track_playlist != playlist)
        ShowTrackView(view, playlist, 1, "", true);
}

static void ChooseTrackTab(TracksView_t view)
{
    if (TrackInput())
        SelectTrackTab(view);
}

static void BackFromTracks(void)
{
    if (track_playlist && track_playlist != HOSTED_MUSIC_PLAYLISTS)
        ShowTrackView(TRACKS_PLAYLISTS, HOSTED_MUSIC_PLAYLISTS, track_catalog_first, "", false);
    else
        target = PLAYER;
}

static void BackTrackButton(void)
{
    if (TrackInput())
        BackFromTracks();
}

/* Выбирается только строка подтвержденной страницы. */
static void TurnTrackPage(int step)
{
    if (!TrackInput() || track_shown != track_first)
        return;
    int first = (int)track_first + step * AUDIO_TRACK_PAGE_SIZE;
    unsigned total = track_origin == MUSIC_ORIGIN_LOCAL ? app->audio.track_total : track_hosted_total;
    if (first >= 1 && (unsigned)first <= total)
        SetTrackPage((unsigned)first);
}

static void ChooseTrack(unsigned number)
{
    if (!TrackInput() || track_shown != track_first)
        return;
    if (track_playlist == HOSTED_MUSIC_PLAYLISTS) {
        track_catalog_first = track_first;
        ShowTrackView(TRACKS_PLAYLIST, number, 1, track_catalog_names[number - track_first], false);
    }
    else if (track_origin == MUSIC_ORIGIN_LOCAL ? App_SelectTrack(app, number) :
        HostedMusic_PlayIndex(number, track_playlist))
        target = PLAYER;
}

static void ToggleSpeechCapture(void)
{
    if (!screen_loading && !touch.skip_click && target == SPEECH_PAGE)
        App_ToggleSpeech(app);
}

static void ToggleSpeechReplay(void)
{
    if (!screen_loading && !touch.skip_click && target == SPEECH_PAGE)
        App_Audio(app, AUDIO_SPEECH_REPLAY);
}

static void SendSpeechClip(void)
{
    if (!screen_loading && !touch.skip_click && target == SPEECH_PAGE)
        App_SendSpeech(app);
}

static void ChangeSpeechKind(void)
{
    if (!screen_loading && !touch.skip_click && target == SPEECH_PAGE && App_CanSendSpeech(app))
        app->speech_kind = app->speech_kind == SPEECH_MESSAGE_WISH ? SPEECH_MESSAGE_AUTO : app->speech_kind + 1;
}

static bool MessageControlsActive(void)
{
    return page == FACE && target == FACE && !screen_loading && !app->alarms.ringing;
}

static void OpenFaceMessage(void)
{
    if (!MessageControlsActive())
        return;
    const Message_t *entry = Messages_Next(&app->messages);
    if (entry && App_MessagePlay(app, false) && !entry->audio_id[0]) {
        speech_return = FACE;
        target = SPEECH_PAGE;
    }
}

static void RepeatFaceMessage(void)
{
    if (!MessageControlsActive())
        return;
    const Message_t *entry = Messages_Last(&app->messages);
    if (entry && App_MessagePlay(app, true) && !entry->audio_id[0]) {
        speech_return = FACE;
        target = SPEECH_PAGE;
    }
}

static void StopFaceMessage(void)
{
    if (MessageControlsActive())
        App_MessageStop(app);
}

static void ReplyFaceMessage(void)
{
    if (MessageControlsActive() && App_MessageCompose(app, true)) {
        speech_return = FACE;
        target = SPEECH_PAGE;
    }
}

static void NewHistoryMessage(void)
{
    if (target == MESSAGE_HISTORY && !screen_loading && App_MessageCompose(app, false)) {
        speech_return = MESSAGE_HISTORY;
        target = SPEECH_PAGE;
    }
}

static uint32_t message_event_serial; // Последний запрос истории на отправку события
static bool message_event_pending; // Ожидается результат записи на карте

static bool SendHistoryEvent(MessageEvent_t event)
{
    if (target != MESSAGE_HISTORY || screen_loading || message_event_pending)
        return false;
    uint32_t serial = message_event_serial == UINT32_MAX ? 1 : message_event_serial + 1;
    if (!App_MessageSendEvent(app, serial, event))
        return false;
    message_event_serial = serial;
    message_event_pending = true;
    return true;
}

static void OpenHistoryEntry(const MessageArchiveEntry_t *entry)
{
    if (target != MESSAGE_HISTORY || screen_loading || !App_MessagePlayArchive(app, entry))
        return;
    if (entry->message.audio_id[0]) {
        target = FACE;
    } else {
        speech_return = MESSAGE_HISTORY;
        target = SPEECH_PAGE;
    }
}

static bool DeleteHistoryEntry(const char *id)
{
    return target == MESSAGE_HISTORY && !screen_loading && !Messages_Current(&app->messages) && Audio_DeleteMessage(id);
}

static bool NameInputAllowed(void)
{
    return !screen_loading && !touch.skip_click && target == PET_NAME_PAGE;
}

static bool SavePetName(const char *name)
{
    if (!NameInputAllowed() || !App_SetPetName(app, name, NULL))
        return false;
    target = SETTINGS;
    return true;
}

static bool NightInputAllowed(void)
{
    return !screen_loading && !touch.skip_click && !touch.blocked && target == NIGHT_PAGE;
}

/* Выход через «Готово» сохраняет обе границы одновременно. */
static void SaveNightSchedule(unsigned start, unsigned end)
{
    App_SetNightSchedule(app, start, end);
    target = SETTINGS;
}

static bool BackupInputAllowed(void)
{
    return !screen_loading && !touch.skip_click && target == BACKUP_PAGE;
}

static void SaveBackup(void)
{
    App_BackupRequest(app, false);
}

static void LoadBackup(void)
{
    App_BackupRequest(app, true);
}

static void ApplyBackup(void)
{
    App_BackupApply(app);
}

static void PrepareReset(void)
{
    App_BackupPrepareReset(app);
}

static void CancelReset(void)
{
    App_BackupCancelReset(app);
}

static void RefreshTracks(void)
{
    if (track_origin != app->audio.music_origin)
        OpenTracks();
    AudioTrackPage_t result;
    if (track_origin != MUSIC_ORIGIN_LOCAL) {
        bool connected;
        bool known = HostedMusic_Account(track_origin, &connected);
        if (!app->audio.music_service_configured || (known && !connected)) {
            track_page_requested = false;
            if (track_shown) {
                track_shown = 0;
                TracksScreen_Show(0, 0, 0, NULL);
            }
            TracksScreen_Status("Нет аккаунта");
            return;
        }
        unsigned selected;
        bool received = HostedMusic_CopyTracks(&result, &selected, track_playlist) && result.first == track_first;
        if ((!track_page_requested || (!received && lv_tick_elaps(track_request_at) >= 5000)) &&
            HostedMusic_RequestTracks(track_first, track_playlist)) {
            track_page_requested = true;
            track_request_at = lv_tick_get();
        }
        if (received) {
            bool catalog = track_playlist == HOSTED_MUSIC_PLAYLISTS;
            track_hosted_total = result.total;
            if (catalog)
                memcpy(track_catalog_names, result.titles, sizeof(track_catalog_names));
            TracksScreen_Show(result.first, result.total, catalog ? 0 : selected, result.titles);
            TracksScreen_Status(result.total ? "" : catalog ? "Нет плейлистов" : "Нет треков");
            track_shown = result.first;
        }
        else
            TracksScreen_Status("Загрузка");
        return;
    }
    if (!app->audio.ready || !app->audio.track_total) {
        track_page_requested = false;
        track_shown = 0;
        TracksScreen_Show(0, 0, 0, NULL);
        TracksScreen_Status("Нет треков");
        return;
    }
    if (!track_page_requested)
        track_page_requested = Audio_Command(AUDIO_TRACK_PAGE, track_first);
    if (Audio_TrackPage(&result) && result.first == track_first) {
        TracksScreen_Show(result.first, result.total, app->audio.track_number, result.titles);
        TracksScreen_Status(result.total ? "" : "Нет треков");
        track_shown = result.first;
    }
    else
        TracksScreen_Selected(app->audio.track_number);
}

static void PrefsMark(lv_draw_ctx_t *context, int x, int y, int width, int height, int radius, UiTone_t tone)
{
    lv_draw_rect_dsc_t fill;
    lv_draw_rect_dsc_init(&fill);
    fill.bg_color = Ui_ThemeTone(tone);
    fill.radius = radius;
    lv_area_t box = {x, y, x + width - 1, y + height - 1};
    lv_draw_rect(context, &fill, &box);
}

static void PrefsStroke(lv_draw_ctx_t *context, lv_point_t from, lv_point_t to, UiTone_t tone)
{
    lv_draw_line_dsc_t line;
    lv_draw_line_dsc_init(&line);
    line.width = 2;
    line.round_start = line.round_end = true;
    line.color = Ui_ThemeTone(tone);
    lv_draw_line(context, &line, &from, &to);
}

/* Образец сегментного шрифта в размере кнопки. */
static void PrefsClockSample(lv_draw_ctx_t *context, int x, int y)
{
    static const uint8_t masks[] = {0x06, 0x5b, 0x4f, 0x66};
    static const int ends[][4] = { // Координаты концов по номеру сегмента, пиксели
        {2, 0, 13, 0}, {15, 2, 15, 13}, {15, 17, 15, 28}, {2, 30, 13, 30},
        {0, 17, 0, 28}, {0, 2, 0, 13}, {2, 15, 13, 15}
    };
    for (unsigned digit = 0; digit < sizeof(masks); ++digit) {
        int left = x + (int)digit * 24 + (digit >= 2 ? 8 : 0);
        for (unsigned segment = 0; segment < sizeof(ends) / sizeof(*ends); ++segment) {
            if (masks[digit] & (1u << segment)) {
                lv_point_t from = {left + ends[segment][0], y + ends[segment][1]};
                lv_point_t to = {left + ends[segment][2], y + ends[segment][3]};
                PrefsStroke(context, from, to, UI_TONE_TEXT);
            }
        }
    }

    PrefsMark(context, x + 45, y + 8, 4, 4, 2, UI_TONE_ACCENT);
    PrefsMark(context, x + 45, y + 18, 4, 4, 2, UI_TONE_ACCENT);
}

/* Положение движка передает состояние двоичного параметра. */
static void PrefsSwitch(lv_draw_ctx_t *context, int x, int y, bool enabled)
{
    PrefsMark(context, x, y - 10, 42, 20, 10, enabled ? UI_TONE_ACTIVE : UI_TONE_CARD);
    PrefsMark(context, x + (enabled ? 24 : 4), y - 7, 14, 14, 7, enabled ? UI_TONE_ACCENT : UI_TONE_MUTED);
}

static void DrawPreference(lv_event_t *event)
{
    lv_area_t box;
    lv_obj_get_coords(lv_event_get_target(event), &box);
    lv_draw_ctx_t *context = lv_event_get_draw_ctx(event);
    int x = box.x1 + 33, y = (box.y1 + box.y2 + 1) / 2;
    uint16_t flags = app->settings.utility_flags;
    if (prefs_owner == CLOCK) {
        if (lv_event_get_user_data(event)) {
            lv_point_t center = {x, y};
            WeatherScreen_DrawIcon(context, center, 2, 43);
        }
        else if (!(flags & UTILITY_CLOCK_TEXT))
            PrefsClockSample(context, (box.x1 + box.x2 + 1) / 2 - 55, y - 15);
    }
    else if (prefs_owner == RECORDER) {
        static const int heights[] = {10, 18, 26, 15, 8}; // Высота полос по порядку, пиксели
        for (unsigned bar = 0; bar < sizeof(heights) / sizeof(*heights); ++bar)
            PrefsMark(context, x - 15 + (int)bar * 7, y - heights[bar] / 2, 3, heights[bar], 2, UI_TONE_ACCENT);
        PrefsSwitch(context, box.x2 - 61, y, !(flags & UTILITY_RECORDER_NO_METER));
    }
    else if (prefs_owner == WEATHER_PAGE) {
        PrefsMark(context, x - 11, y - 10, 22, 4, 2, UI_TONE_ACCENT);
        PrefsMark(context, x - 11, y - 2, 16, 3, 1, UI_TONE_ACCENT);
        if (!(flags & UTILITY_WEATHER_COMPACT))
            PrefsMark(context, x - 11, y + 6, 20, 3, 1, UI_TONE_ACCENT);
    }
    else if (prefs_owner == TIMER || prefs_owner == CONNECTIONS) {
        lv_draw_arc_dsc_t outline;
        lv_draw_arc_dsc_init(&outline);
        outline.color = Ui_ThemeTone(prefs_owner == CONNECTIONS ? UI_TONE_LINE : UI_TONE_ACCENT);
        outline.width = 2;
        lv_point_t center = {x, y};
        lv_draw_arc(context, &outline, &center, 12, 0, 360);
        if (prefs_owner == CONNECTIONS) {
            PrefsMark(context, x + 5, y - 11, 6, 6, 3, UI_TONE_ACCENT);
            PrefsSwitch(context, box.x2 - 61, y, !(flags & UTILITY_CONNECTION_STATIC));
        }
        else {
            unsigned mode = (flags & UTILITY_TIMER_MODE_MASK) >> UTILITY_TIMER_MODE_SHIFT;
            lv_point_t top = {x, y - 6};
            lv_point_t end = {x + (mode == TIMER_POMODORO ? -5 : 6), y + (mode == TIMER_STOPWATCH ? 3 : 0)};
            PrefsStroke(context, top, center, UI_TONE_ACCENT);
            PrefsStroke(context, center, end, UI_TONE_ACCENT);
        }
    }
}

/* Статические страницы появляются при первом входе и затем используются повторно */
static void Build(Page_t id)
{
    View_t *view = &pages[id];
    if (id == SPEECH_PAGE) {
        view->root = pages[FACE].root;
        SpeechScreen_Build(view->root, ToggleSpeechCapture, ToggleSpeechReplay, SendSpeechClip, ChangeSpeechKind);
        return;
    }
    view->root = lv_obj_create(NULL);
    lv_obj_add_event_cb(view->root, ScreenLoaded, LV_EVENT_SCREEN_LOADED, NULL);
    lv_obj_remove_style_all(view->root);
    Ui_ThemeStyle(view->root, UI_TONE_SCREEN, LV_PART_MAIN);
    lv_obj_set_style_bg_opa(view->root, LV_OPA_COVER, 0);
    lv_obj_set_style_text_font(view->root, &petbox_font, 0);
    lv_obj_clear_flag(view->root, LV_OBJ_FLAG_SCROLLABLE);
#ifdef PETBOX_FACE_GIFT
    if (id == WELCOME_PAGE) {
        WelcomeScreen_Build(view->root, ChooseWelcome);
        return;
    }
#endif
    if (id == FACE)
        return;
    if (id == MESSAGE_HISTORY) {
        MessageHistory_Build(view->root, NewHistoryMessage, Audio_RequestMessageHistory, OpenHistoryEntry,
            DeleteHistoryEntry, MessageService_SetConsent, SendHistoryEvent);
        return;
    }
    static const char *const titles[] = { [TIMER] = "Таймер", [RECORDER] = "Диктофон",
        [SETTINGS] = "Настройки", [CONNECTIONS] = "Связь", [EDITOR] = "Дата и время", [DIAGNOSTICS] = "Устройство" };
    if (id == GAME_LIST) {
        GameList_Build(view->root);
        return;
    }
    if (id == GAME_PLAY) {
        GameScreen_Build(view->root);
        return;
    }
    if (id == PALETTE) {
        BuildPalette(view);
        return;
    }
    if (id == ALARMS) {
        AlarmScreen_Build(view->root, app, CloseClockEditor);
        return;
    }
    if (id == UTILITY_PREFS) {
        prefs_title.object = Ui_Label(view->root, 59, 260, "");
        prefs_primary.object = Button(view, 180, 111, 220, "", ACTION);
        lv_obj_t *primary = lv_obj_get_parent(prefs_primary.object);
        lv_obj_set_height(primary, 55);
        lv_obj_add_event_cb(primary, DrawPreference, LV_EVENT_DRAW_MAIN_END, NULL);
        prefs_second.object = Button(view, 180, 168, 220, "", NEXT);
        lv_obj_align(prefs_second.object, LV_ALIGN_LEFT_MID, 59, 0);
        clock_period_minus = lv_obj_get_parent(Button(view, 83, 219, 44, "-", LESS));
        clock_period_plus = lv_obj_get_parent(Button(view, 277, 219, 44, "+", MORE));
        clock_period_value.object = Ui_Label(view->root, 208, 100, "");
        lv_obj_add_event_cb(lv_obj_get_parent(prefs_second.object), DrawPreference, LV_EVENT_DRAW_MAIN_END, (void *)1);
        music_sources[MUSIC_ORIGIN_LOCAL] = lv_obj_get_parent(Button(view, 180, 93, 196, "Локально", MUSIC_LOCAL));
        music_sources[MUSIC_ORIGIN_YANDEX] = lv_obj_get_parent(Button(view, 180, 136, 196, "Яндекс Музыка", MUSIC_YANDEX));
        music_sources[MUSIC_ORIGIN_VK] = lv_obj_get_parent(Button(view, 180, 179, 196, "VK Музыка", MUSIC_VK));
        music_source_status.object = Ui_Label(view->root, 215, 260, "");
        Ui_ThemeStyle(music_source_status.object, UI_TONE_MUTED, LV_PART_MAIN);
        prefs_value.object = Ui_Label(view->root, 255, 130, "");
        prefs_minus = lv_obj_get_parent(Button(view, 83, 255, 48, "-", LESS));
        prefs_plus = lv_obj_get_parent(Button(view, 277, 255, 48, "+", MORE));
        settings_palette = lv_obj_get_parent(Button(view, 180, 94, 182, "Палитра", GO_PALETTE));
        settings_locator = lv_obj_get_parent(Button(view, 180, 136, 182, "Откуда звук", GO_LOCATOR));
        settings_device = lv_obj_get_parent(Button(view, 180, 178, 182, "Устройство", GO_DEVICE));
        settings_advanced = lv_obj_get_parent(Button(view, 180, 220, 182, "Дополнительно", GO_ADVANCED));
        lv_obj_t *settings_items[] = { settings_palette, settings_locator, settings_device, settings_advanced };
        for (unsigned index = 0; index < sizeof(settings_items) / sizeof(*settings_items); ++index)
            lv_obj_set_height(settings_items[index], 37);
#ifdef PETBOX_FACE_GIFT
        settings_welcome = lv_obj_get_parent(Button(view, 180, 262, 182, "Знакомство", REPLAY_WELCOME));
        lv_obj_set_height(settings_welcome, 37);
#endif
        clock_transition.object = Button(view, 180, 262, 200, "", CLOCK_TRANSITION);
        lv_obj_set_height(lv_obj_get_parent(clock_transition.object), 36);
        lv_obj_set_y(lv_obj_get_parent(clock_transition.object), 244);
        clock_location = lv_obj_get_parent(Button(view, 126, 306, 98, "Место", CLOCK_WEATHER_LOCATION));
        prefs_done = lv_obj_get_parent(Button(view, 180, 306, 98, "Готово", SECONDARY));
        Ui_ThemeStyle(prefs_done, UI_TONE_ACCENT, LV_PART_MAIN);
        return;
    }
    if (id == NETWORK_PAGE) {
        NetworkScreen_Build(view->root);
        return;
    }
    if (id == NETWORK_SETUP_PAGE) {
        NetworkSetupScreen_Build(view->root);
        return;
    }
    if (id == WEATHER_PAGE) {
        WeatherScreen_Build(view->root);
        return;
    }
    if (id == ARCHIVE_PAGE) {
        RecordingsScreen_Build(view->root, app);
        return;
    }
    if (id == TRACKS_PAGE) {
        TracksScreen_Build(view->root, TurnTrackPage, ChooseTrack, ChooseTrackTab, BackTrackButton);
        return;
    }
    if (id == PET_NAME_PAGE) {
        PetNameScreen_Build(view->root, NameInputAllowed, SavePetName);
        return;
    }
    if (id == NIGHT_PAGE) {
        NightScreen_Build(view->root, NightInputAllowed, SaveNightSchedule);
        return;
    }
    if (id == BACKUP_PAGE) {
        SettingsBackupScreen_Build(view->root, BackupInputAllowed, SaveBackup, LoadBackup, ApplyBackup,
            PrepareReset, CancelReset);
        return;
    }
    if (id == PERSONAL_PAGE) {
        PersonalScreen_Build(view->root, PersonalInputAllowed, TogglePersonalAudio);
        return;
    }
    if (id == PACE_METER) {
        view->value.object = Ui_Label(view->root, 74, 232, "");
        view->detail.object = Ui_Label(view->root, 169, 280, "");
        view->action.object = Button(view, 180, 298, 136, "Отмена", GO_SETTINGS);
        return;
    }
    if (id == SOUND_LOCATOR) {
        sound_ring = lv_obj_create(view->root);
        lv_obj_remove_style_all(sound_ring);
        lv_obj_set_size(sound_ring, 360, 360);
        lv_obj_clear_flag(sound_ring, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_add_event_cb(sound_ring, DrawSoundRing, LV_EVENT_DRAW_MAIN_END, NULL);
        Ui_Label(view->root, 73, 230, "Источник звука");
        view->value.object = Ui_Label(view->root, 161, 284, "");
        view->detail.object = Ui_Label(view->root, 201, 202, "");
        return;
    }
    if (id == CLOCK) {
        ClockFace_Build(view->root);
        view->detail.object = Ui_Label(view->root, 90, 230, "");
        view->value.object = Ui_Label(view->root, 174, 280, "");
        view->action.object = Button(view, 105, 253, 146, "Дата и время", GO_EDIT);
        clock_alarm_button = lv_obj_get_parent(Button(view, 255, 253, 146, "Будильники", GO_ALARMS));
        clock_power.object = Ui_Label(view->root, 297, 178, "");
        Ui_ThemeStyle(clock_power.object, UI_TONE_MUTED, LV_PART_MAIN);
        return;
    }
    if (id == TIMER) {
        UtilityArt_Attach(view->root, ART_TIMER);
        view->value.object = Button(view, 180, 54, 168, "", OPEN_UTILITY_PREFS);
        lv_obj_t *mode = lv_obj_get_parent(view->value.object);
        lv_obj_set_height(mode, 30);
        lv_obj_set_y(mode, 39);
        lv_obj_align(view->value.object, LV_ALIGN_CENTER, -8, 0);
        lv_obj_t *chevron = lv_label_create(mode);
        lv_label_set_text_static(chevron, LV_SYMBOL_DOWN);
        lv_obj_set_style_text_font(chevron, LV_FONT_DEFAULT, LV_PART_MAIN);
        lv_obj_align(chevron, LV_ALIGN_RIGHT_MID, -13, 0);
        view->detail.object = Ui_Label(view->root, 193, 270, "");
        timer_minus = lv_obj_get_parent(Button(view, 77, 233, 54, "-", LESS));
        timer_plus = lv_obj_get_parent(Button(view, 283, 233, 54, "+", MORE));
        view->action.object = Button(view, 180, 233, 128, "Старт", ACTION);
        Ui_TransportAttach(&timer_control, view->action.object, TRANSPORT_PLAY);
        Ui_ThemeStyle(timer_control.button, UI_TONE_ACCENT, LV_PART_MAIN);
        timer_reset = lv_obj_get_parent(Button(view, 180, 282, 104, "Сброс", SECONDARY));
        return;
    }
    lv_obj_t *title = id == PLAYER ? NULL : Ui_Label(view->root, id == RECORDER ? 50 : 40,
        id == RECORDER ? 150 : 210, titles[id]);
    if (id == RECORDER) {
        UtilityArt_Attach(view->root, ART_RECORDER);
        view->value.object = Ui_Label(view->root, 190, 270, "");
        view->detail.object = Ui_Label(view->root, 217, 300, "");
        view->action.object = Button(view, 180, 255, 88, "Запись", ACTION);
        Ui_TransportAttach(&record_control, view->action.object, TRANSPORT_RECORD);
        Ui_ThemeStyle(record_control.button, UI_TONE_ACCENT, LV_PART_MAIN);
        Ui_ThemeStyle(record_control.button, UI_TONE_STATUS, LV_STATE_CHECKED);
        replay_action.object = Button(view, 125, 302, 110, "Прослушка", SECONDARY);
        Ui_TransportAttach(&replay_control, replay_action.object, TRANSPORT_PLAY);
        recorder_archive = lv_obj_get_parent(Button(view, 242, 302, 94, "Записи", GO_RECORDINGS));
#ifdef PETBOX_FACE_GIFT
        recorder_speech = lv_obj_get_parent(Button(view, 270, 302, 54, "Речь", GO_SPEECH));
        lv_obj_add_flag(recorder_speech, LV_OBJ_FLAG_HIDDEN);
#endif
    }
    else if (id == PLAYER) {
        view->value.object = Ui_Label(view->root, 152, 254, "");
        lv_obj_set_height(view->value.object, petbox_font.line_height);
        lv_label_set_long_mode(view->value.object, LV_LABEL_LONG_SCROLL);
        lv_obj_set_style_anim_speed(view->value.object, 20, LV_PART_MAIN);
        view->detail.object = Ui_Label(view->root, 179, 146, "");
        Ui_ThemeStyle(view->detail.object, UI_TONE_MUTED, LV_PART_MAIN);
        enum { SEEK_Y = 86, TRANSPORT_Y = 235, CONTROL_WIDTH = 64 };
        lv_obj_t *art = lv_obj_create(view->root);
        lv_obj_remove_style_all(art);
        lv_obj_set_size(art, 96, 96);
        lv_obj_align(art, LV_ALIGN_TOP_MID, 0, SEEK_Y - 48);
        lv_obj_set_style_radius(art, 22, LV_PART_MAIN);
        lv_obj_set_style_clip_corner(art, true, LV_PART_MAIN);
        lv_obj_set_style_bg_opa(art, LV_OPA_COVER, LV_PART_MAIN);
        Ui_ThemeStyle(art, UI_TONE_CARD, LV_PART_MAIN);
        lv_obj_clear_flag(art, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_t *note = Ui_Label(art, 48, 96, LV_SYMBOL_AUDIO);
        player_note = note;
        lv_obj_set_style_text_font(note, &lv_font_montserrat_48, LV_PART_MAIN);
        lv_obj_set_y(note, 48 - lv_font_montserrat_48.line_height / 2);
        Ui_ThemeStyle(note, UI_TONE_MUTED, LV_PART_MAIN);
        player_cover = lv_img_create(art);
        lv_obj_center(player_cover);
        lv_obj_add_flag(player_cover, LV_OBJ_FLAG_HIDDEN);
        view->action.object = Button(view, 180, TRANSPORT_Y, 62, "", ACTION);
        Ui_TransportAttach(&player_control, view->action.object, TRANSPORT_PLAY);
        Ui_ThemeStyle(player_control.button, UI_TONE_ACCENT, LV_PART_MAIN);
        Ui_ThemeStyle(player_control.button, UI_TONE_ACCENT, LV_STATE_CHECKED);
        lv_obj_set_y(player_control.button, TRANSPORT_Y - 31);
        lv_obj_set_height(player_control.button, 62);
        lv_obj_set_style_radius(player_control.button, LV_RADIUS_CIRCLE, LV_PART_MAIN);
        Ui_TransportAttach(&player_previous, Button(view, 108, TRANSPORT_Y, 48, "", PREVIOUS),
            TRANSPORT_PREVIOUS);
        Ui_TransportAttach(&player_next, Button(view, 252, TRANSPORT_Y, 48, "", NEXT),
            TRANSPORT_NEXT);
        Ui_TransportAttach(&player_shuffle, Button(view, 53, TRANSPORT_Y, 46, "", MUSIC_SHUFFLE),
            TRANSPORT_SHUFFLE);
        Ui_TransportAttach(&player_repeat, Button(view, 307, TRANSPORT_Y, 46, "", MUSIC_REPEAT),
            TRANSPORT_REPEAT);
        player_seek_back = lv_obj_get_parent(Button(view, 89, SEEK_Y, CONTROL_WIDTH, "-10 с", SEEK_BACK));
        player_seek_forward = lv_obj_get_parent(Button(view, 271, SEEK_Y, CONTROL_WIDTH, "+10 с", SEEK_FORWARD));
        player_list = lv_obj_get_parent(Button(view, 126, 291, 84, "Треки", GO_TRACKS));
        player_volume = (Label_t){ .object = Button(view, 234, 291, 84, "Звук", OPEN_UTILITY_PREFS) };
        lv_obj_t *controls[] = { player_previous.button, player_next.button, player_seek_back, player_seek_forward,
            player_list, lv_obj_get_parent(player_volume.object), player_shuffle.button, player_repeat.button };
        for (unsigned index = 0; index < sizeof(controls) / sizeof(*controls); ++index) {
            lv_obj_set_style_bg_opa(controls[index], LV_OPA_TRANSP, LV_PART_MAIN);
            lv_obj_set_style_bg_opa(controls[index], LV_OPA_COVER, LV_STATE_PRESSED);
            lv_obj_set_style_opa(controls[index], LV_OPA_60, LV_STATE_DISABLED);
        }
        player_progress = lv_bar_create(view->root);
        lv_obj_remove_style_all(player_progress);
        lv_obj_set_size(player_progress, 300, 4);
        lv_obj_align(player_progress, LV_ALIGN_TOP_MID, 0, 194);
        lv_obj_set_style_radius(player_progress, 2, LV_PART_MAIN);
        lv_obj_set_style_radius(player_progress, 2, LV_PART_INDICATOR);
        Ui_ThemeStyle(player_progress, UI_TONE_CARD, LV_PART_MAIN);
        Ui_ThemeStyle(player_progress, UI_TONE_ACCENT, LV_PART_INDICATOR);
        lv_obj_set_style_bg_opa(player_progress, LV_OPA_COVER, LV_PART_MAIN);
        lv_obj_set_style_bg_opa(player_progress, LV_OPA_COVER, LV_PART_INDICATOR);
        lv_bar_set_range(player_progress, 0, 1000);
        player_elapsed.object = Ui_Label(view->root, 179, 300, "");
        player_duration.object = Ui_Label(view->root, 179, 300, "");
        lv_obj_set_style_text_align(player_elapsed.object, LV_TEXT_ALIGN_LEFT, LV_PART_MAIN);
        lv_obj_set_style_text_align(player_duration.object, LV_TEXT_ALIGN_RIGHT, LV_PART_MAIN);
        Ui_ThemeStyle(player_elapsed.object, UI_TONE_MUTED, LV_PART_MAIN);
        Ui_ThemeStyle(player_duration.object, UI_TONE_MUTED, LV_PART_MAIN);
    }
    else if (id == SETTINGS) {
        UtilityArt_Attach(view->root, ART_SETTINGS);
        settings_title.object = title;
        Ui_ThemeStyle(title, UI_TONE_STATUS_TEXT, LV_STATE_USER_1);
        view->value.object = Ui_Label(view->root, 108, 252, "");
        view->detail.object = Ui_Label(view->root, 143, 166, "");
        setting_minus = lv_obj_get_parent(Button(view, 60, 148, 48, "-", LESS));
        setting_plus = lv_obj_get_parent(Button(view, 300, 148, 48, "+", MORE));
        measure_button = lv_obj_get_parent(Button(view, 294, 153, 86, "Замер", GO_MEASURE));
        lv_obj_add_flag(measure_button, LV_OBJ_FLAG_HIDDEN);
        view->action.object = Ui_Label(view->root, 181, 310, "");
        pet_name_button = lv_obj_get_parent(Button(view, 180, 179, 104, "Имя", GO_PET_NAME));
        lv_obj_set_height(pet_name_button, 35);
        lv_obj_add_flag(pet_name_button, LV_OBJ_FLAG_HIDDEN);
        night_button = lv_obj_get_parent(Button(view, 180, 179, 104, "Ночь", GO_NIGHT));
        lv_obj_set_height(night_button, 35);
        lv_obj_add_flag(night_button, LV_OBJ_FLAG_HIDDEN);
        lv_obj_t *previous = Button(view, 86, 223, 54, LV_SYMBOL_LEFT, PREVIOUS);
        lv_obj_t *next = Button(view, 274, 223, 54, LV_SYMBOL_RIGHT, NEXT);
        lv_obj_set_style_text_font(previous, LV_FONT_DEFAULT, LV_PART_MAIN);
        lv_obj_set_style_text_font(next, LV_FONT_DEFAULT, LV_PART_MAIN);
        settings_more.object = Button(view, 180, 274, 104, "Ещё", SETTINGS_MORE);
    }
    else if (id == CONNECTIONS) {
        NetworkScreen_StyleLink(Button(view, 180, 113, 244, "Подключение", GO_NETWORK_SETUP), CONNECTION_SETUP);
        NetworkScreen_StyleLink(Button(view, 180, 189, 244, "Wi-Fi", GO_NETWORK), CONNECTION_WIFI);
        NetworkScreen_StyleLink(Button(view, 180, 265, 244, "Сообщения", GO_HISTORY), CONNECTION_MESSAGES);
    }
    else if (id == DIAGNOSTICS) {
        UtilityArt_Attach(view->root, ART_DEVICE);
        view->value.object = Ui_Label(view->root, 105, 72, "");
        lv_obj_set_x(view->value.object, 67);
        view->detail.object = Ui_Label(view->root, 138, 282, "");
        static const char *const groups[MEMORY_COUNT] = {"SRAM", "DMA", "PSRAM"};
        for (unsigned group = 0; group < MEMORY_COUNT; ++group) {
            int y = 173 + 25 * group;
            memory_names[group] = Ui_Label(view->root, y, 92, groups[group]);
            lv_obj_set_x(memory_names[group], -97);
            free_memory[group].object = Ui_Label(view->root, y, 108, "");
            lv_obj_set_x(free_memory[group].object, 87);
        }
        device_version.object = Ui_Label(view->root, 60, 235, "");
        view->action.object = Button(view, 122, 258, 96, "FPS USB", PERF);
        device_details = Button(view, 122, 258, 96, "Детали", DEVICE_DETAILS);
        device_backup = Button(view, 238, 258, 96, "Копия", GO_BACKUP);
        device_personal = lv_obj_get_parent(Button(view, 180, 304, 128, "Записка", GO_PERSONAL));
        // Низкие кнопки разделяют два ряда внутри нижней хорды экрана.
        lv_obj_set_height(lv_obj_get_parent(view->action.object), 36);
        lv_obj_set_height(lv_obj_get_parent(device_details), 36);
        lv_obj_set_height(lv_obj_get_parent(device_backup), 36);
        lv_obj_add_flag(device_personal, LV_OBJ_FLAG_HIDDEN);
    }
    else if (id == EDITOR) {
        view->value.object = Ui_Label(view->root, 94, 270, "");
        view->detail.object = Ui_Label(view->root, 137, 304, "");
        clock_minus = lv_obj_get_parent(Button(view, 81, 197, 58, "-", LESS));
        clock_plus = lv_obj_get_parent(Button(view, 279, 197, 58, "+", MORE));
        Button(view, 180, 197, 124, "Поле", NEXT);
        lv_obj_t *done = Button(view, 180, 251, 175, "Готово", ACTION);
        Ui_ThemeStyle(lv_obj_get_parent(done), UI_TONE_ACCENT, LV_PART_MAIN);
        clock_auto_button = lv_obj_get_parent(Button(view, 180, 300, 150, "Автовремя", CLOCK_AUTO));
        clock_city_button = lv_obj_get_parent(Button(view, 106, 146, 132, "По городу", CLOCK_ZONE_CITY));
        clock_manual_button = lv_obj_get_parent(Button(view, 254, 146, 132, "Вручную", CLOCK_ZONE_MANUAL));
    }
}

static void Visible(lv_obj_t *object, bool visible)
{
    if (lv_obj_has_flag(object, LV_OBJ_FLAG_HIDDEN) == !visible)
        return;
    if (visible)
        lv_obj_clear_flag(object, LV_OBJ_FLAG_HIDDEN);
    else
        lv_obj_add_flag(object, LV_OBJ_FLAG_HIDDEN);
}

/* Название нового трека начинает прокрутку с первого символа и останавливается на краях. */
static void RefreshPlayerTitle(Label_t *label, const char *title)
{
    if (!strcmp(label->text, title))
        return;
    lv_label_set_long_mode(label->object, LV_LABEL_LONG_CLIP);
    Ui_Text(label, "%s", title);
    lv_label_set_long_mode(label->object, LV_LABEL_LONG_SCROLL);
    lv_anim_t *scroll = lv_anim_get(label->object, NULL);
    if (scroll) {
        lv_anim_set_path_cb(scroll, lv_anim_path_ease_in_out);
        lv_anim_set_delay(scroll, 700);
        lv_anim_set_playback_delay(scroll, 900);
        lv_anim_set_repeat_delay(scroll, 900);
    }
}

/* Новая композиция сразу скрывает прежнюю обложку до получения своей. */
static void RefreshPlayerCover(uint64_t revision)
{
    if (revision && revision != player_cover_revision) {
        if (!player_cover_image.data) {
            player_cover_image.data = heap_caps_malloc(HOSTED_MUSIC_COVER_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
            player_cover_image.data_size = HOSTED_MUSIC_COVER_BYTES;
            player_cover_image.header.cf = LV_IMG_CF_TRUE_COLOR;
            player_cover_image.header.w = HOSTED_MUSIC_COVER_SIZE;
            player_cover_image.header.h = HOSTED_MUSIC_COVER_SIZE;
        }
        if (player_cover_image.data && HostedMusic_CopyCover(revision, (void *)player_cover_image.data)) {
#if LV_COLOR_16_SWAP
            uint16_t *pixels = (uint16_t *)player_cover_image.data; // Пиксели из сети по строкам
            for (size_t index = 0; index < HOSTED_MUSIC_COVER_BYTES / sizeof(*pixels); ++index)
                pixels[index] = (uint16_t)(pixels[index] >> 8 | pixels[index] << 8);
#endif
            player_cover_revision = revision;
            lv_img_cache_invalidate_src(&player_cover_image);
            lv_img_set_src(player_cover, &player_cover_image);
            lv_obj_center(player_cover);
            lv_obj_invalidate(player_cover);
        }
    }
    bool show_cover = revision && revision == player_cover_revision;
    Visible(player_cover, show_cover);
    Visible(player_note, !show_cover);
}

/* Активный источник подтверждает аудиозадача. */
static void RefreshMusicPrefs(void)
{
    const AudioStatus_t *audio = &app->audio;
    for (MusicOrigin_t origin = MUSIC_ORIGIN_LOCAL; origin < MUSIC_ORIGIN_COUNT; ++origin) {
        if (origin == audio->music_origin)
            lv_obj_add_state(music_sources[origin], LV_STATE_CHECKED);
        else
            lv_obj_clear_state(music_sources[origin], LV_STATE_CHECKED);
    }
    bool connected;
    bool known = HostedMusic_Account(audio->music_origin, &connected);
    Ui_Text(&music_source_status, "%s", audio->music_origin == MUSIC_ORIGIN_LOCAL ? "" :
        !audio->music_service_configured || (known && !connected) ? "Аккаунт не подключен" : "");
    unsigned volume = Setting_Value(&app->settings, SET_VOLUME);
    Ui_Text(&prefs_value, "Звук %u%%", volume);
}

/* Образцы и переключатели показывают текущее значение параметра. */
static void RefreshUtilityPrefs(void)
{
    static const char *const titles[] = {
        [CLOCK] = "Часы", [TIMER] = "Таймер", [RECORDER] = "Диктофон", [PLAYER] = "Параметры музыки",
        [WEATHER_PAGE] = "Погода", [CONNECTIONS] = "Связь", [SETTINGS] = "Настройки"
    };
    static const char *const modes[] = { "Отсчет", "Секундомер", "Помодоро" };
    uint16_t flags = app->settings.utility_flags;
    Ui_Text(&prefs_title, "%s", titles[prefs_owner]);
    lv_obj_t *primary = lv_obj_get_parent(prefs_primary.object);
    lv_obj_t *second = lv_obj_get_parent(prefs_second.object);
    Visible(primary, prefs_owner != PLAYER && prefs_owner != SETTINGS);
    Visible(second, prefs_owner == CLOCK);
    bool slideshow = prefs_owner == CLOCK && (flags & UTILITY_CLOCK_SLIDESHOW);
    Visible(lv_obj_get_parent(clock_transition.object), slideshow);
    Visible(clock_location, prefs_owner == CLOCK);
    lv_obj_set_y(primary, (prefs_owner == CLOCK ? 111 : 121) - 21);
    lv_obj_set_width(prefs_done, prefs_owner == CLOCK ? 98 : 148);
    lv_obj_set_pos(prefs_done, prefs_owner == CLOCK ? 185 : 106, (prefs_owner == CLOCK || prefs_owner == SETTINGS ? 306 : 302) - 21);
    Visible(clock_period_minus, slideshow);
    Visible(clock_period_plus, slideshow);
    Visible(clock_period_value.object, slideshow);
    Visible(prefs_value.object, prefs_owner == PLAYER);
    Visible(prefs_minus, prefs_owner == PLAYER);
    Visible(prefs_plus, prefs_owner == PLAYER);
    for (MusicOrigin_t origin = MUSIC_ORIGIN_LOCAL; origin < MUSIC_ORIGIN_COUNT; ++origin)
        Visible(music_sources[origin], prefs_owner == PLAYER);
    Visible(music_source_status.object, prefs_owner == PLAYER);
    Visible(settings_palette, prefs_owner == SETTINGS);
    Visible(settings_locator, prefs_owner == SETTINGS);
    Visible(settings_device, prefs_owner == SETTINGS);
    Visible(settings_advanced, prefs_owner == SETTINGS);
#ifdef PETBOX_FACE_GIFT
    Visible(settings_welcome, prefs_owner == SETTINGS);
#endif
    lv_obj_set_style_text_font(prefs_primary.object, prefs_owner == CLOCK ? &lv_font_montserrat_48 : &petbox_font, 0);
    if (prefs_owner == TIMER || prefs_owner == WEATHER_PAGE)
        lv_obj_align(prefs_primary.object, LV_ALIGN_LEFT_MID, 59, 0);
    else
        lv_obj_center(prefs_primary.object);

    switch (prefs_owner) {
    case CLOCK:
        Ui_Text(&prefs_primary, flags & UTILITY_CLOCK_TEXT ? "12:34" : "");
        Ui_Text(&prefs_second, "%s", slideshow ? "Слайд-шоу" :
            flags & UTILITY_CLOCK_WEATHER_FOCUS ? "Только погода" : "Только часы");
        if (slideshow) {
            static const char *const animations[] = { "Перетекание", "Затухание", "Без перехода" };
            Ui_Text(&clock_transition, "%s", animations[ClockAnimation(flags)]);
            Ui_Text(&clock_period_value, "%u с", clock_period_seconds[
                (flags & UTILITY_CLOCK_PERIOD_MASK) >> UTILITY_CLOCK_PERIOD_SHIFT]);
        }
        break;
    case WEATHER_PAGE:
        Ui_Text(&prefs_primary, flags & UTILITY_WEATHER_COMPACT ? "Кратко" : "Подробно");
        break;
    case TIMER:
        Ui_Text(&prefs_primary, "%s", modes[(flags & UTILITY_TIMER_MODE_MASK) >> UTILITY_TIMER_MODE_SHIFT]);
        break;
    case PLAYER:
        RefreshMusicPrefs();
        break;
    default:
        Ui_Text(&prefs_primary, "");
        break;
    }
    lv_obj_invalidate(primary);
    lv_obj_invalidate(second);
}

static void ApplyUtilityStyle(Page_t id)
{
    View_t *view = &pages[id];
    bool detailed = app->settings.values[SET_DETAIL] != 0;
    bool show_details = detailed || id == SETTINGS || (id == DIAGNOSTICS && device_expanded);
    if (show_details)
        lv_obj_add_state(view->root, LV_STATE_USER_1);
    else
        lv_obj_clear_state(view->root, LV_STATE_USER_1);

    if (id == CLOCK) {
        lv_obj_t *date_button = lv_obj_get_parent(view->action.object);
        lv_obj_set_y(view->detail.object, (detailed ? 90 : 62) - 13);
        lv_obj_set_y(view->value.object, (detailed ? 174 : 160) - 13);
        lv_obj_set_width(date_button, detailed ? 146 : 138);
        lv_obj_set_width(clock_alarm_button, detailed ? 146 : 138);
        lv_obj_set_pos(date_button, detailed ? 32 : 40, detailed ? 232 : 257);
        lv_obj_set_pos(clock_alarm_button, 182, detailed ? 232 : 257);
        Visible(clock_power.object, detailed);
    }

    if (id == DIAGNOSTICS) {
        for (unsigned group = 0; group < MEMORY_COUNT; ++group) {
            Visible(memory_names[group], show_details);
            Visible(free_memory[group].object, show_details);
        }
        Visible(lv_obj_get_parent(view->action.object), show_details);
        Visible(device_version.object, show_details);
        lv_obj_t *details = lv_obj_get_parent(device_details);
        lv_obj_t *backup = lv_obj_get_parent(device_backup);
        device_has_personal = PersonalAvailable();
        Visible(device_personal, device_has_personal);
        Visible(details, !detailed);
        lv_label_set_text_static(device_details, device_expanded ? "Кратко" : "Детали");
        if (show_details) {
            lv_obj_set_pos(view->value.object, 67, 105 - 13);
            lv_obj_set_y(view->detail.object, 138 - 13);
            lv_obj_set_size(details, 96, 36);
            lv_obj_set_pos(details, device_has_personal ? 77 : 132, 282);
            lv_obj_set_size(device_personal, 104, 36);
            lv_obj_set_pos(device_personal, detailed ? 128 : 181, 282);
            lv_obj_set_size(backup, 96, 36);
            lv_obj_set_pos(backup, 190, 237);
        }
        else {
            lv_obj_set_pos(view->value.object, 92, 145 - 13);
            lv_obj_set_y(view->detail.object, 218 - 13);
            lv_obj_set_size(details, 106, 43);
            lv_obj_set_pos(details, 67, 254);
            lv_obj_set_size(backup, 106, 43);
            lv_obj_set_pos(backup, 187, 254);
            lv_obj_set_size(device_personal, 128, 32);
            lv_obj_set_pos(device_personal, 116, 302);
        }
    }
    lv_obj_invalidate(view->root);
}

/* Обновление рабочей палитры заканчивает одно изменение в NVS */
static void SavePalette(void)
{
    App_SetPalette(app, draft_colors);
    Ui_ThemeSet(Settings_Color(&app->settings, COLOR_BACKGROUND));
    Face_Palette();
}

/* У каждой детали миниатюры те же назначение цвета и порядок слоев, что у лица */
static void PreviewPart(lv_draw_ctx_t *ctx, int x, int y, int width, int height, lv_color_t color)
{
    lv_draw_rect_dsc_t fill;
    lv_draw_rect_dsc_init(&fill);
    fill.bg_color = color;
    fill.bg_opa = LV_OPA_COVER;
    fill.radius = LV_RADIUS_CIRCLE;
    lv_area_t box = {x, y, x + width - 1, y + height - 1};
    lv_draw_rect(ctx, &fill, &box);
}

static void DrawPreview(lv_event_t *event)
{
    lv_area_t area;
    lv_obj_get_coords(lv_event_get_target(event), &area);
    lv_draw_ctx_t *ctx = lv_event_get_draw_ctx(event);
    int x = area.x1, y = area.y1;
    PreviewPart(ctx, x, y, lv_area_get_width(&area), lv_area_get_height(&area), preview_colors[COLOR_BACKGROUND]);
    for (int side = 0; side < 2; ++side) {
        int eye_x = x + 24 + 59 * side;
        PreviewPart(ctx, eye_x + 2, y + 1, 21, 4, preview_colors[COLOR_BROWS]);
        PreviewPart(ctx, eye_x, y + 9, 25, 28, preview_colors[COLOR_EYES]);
#ifndef PETBOX_FACE_GIFT
        PreviewPart(ctx, eye_x + 6, y + 16, 13, 14, preview_pupil);
        PreviewPart(ctx, eye_x + 8, y + 17, 4, 4, preview_colors[COLOR_EYES]);
#else
        PreviewPart(ctx, eye_x + 9, y + 17, 7, 11, preview_pupil);
#endif
        PreviewPart(ctx, eye_x - 7 + 12 * side, y + 38, 21, 6, preview_colors[COLOR_CHEEKS]);
    }
    PreviewPart(ctx, x + 53, y + 36, 26, 13, preview_colors[COLOR_EXPRESSION]);
    PreviewPart(ctx, x + 51, y + 32, 30, 11, preview_colors[COLOR_BACKGROUND]);
}

static void PalettePreviewColors(void)
{
    Face_VisibleColors(draft_colors, preview_colors);
    preview_pupil = Face_PupilColor(preview_colors[COLOR_EYES]);
    lv_obj_invalidate(palette_preview);
}

/* Указатель меняет миниатюру, отпускание сохраняет выбранный цвет. */
static bool PaletteDrag(int x, int y, bool released)
{
    uint32_t previous = draft_colors[color_role];
    if (!PalettePicker_Drag(touch.origin_x, touch.origin_y, x, y, &draft_colors[color_role]))
        return false;
    if (previous != draft_colors[color_role])
        PalettePreviewColors();
    if (released)
        SavePalette();
    return true;
}

/* Выбранная деталь получает обводку, указатели следуют за ее цветом. */
static void ShowPalette(void)
{
    for (unsigned role = 0; role < PET_COLOR_COUNT; ++role)
        lv_obj_set_style_border_width(role_buttons[role], role == color_role ? 2 : 0, 0);
    PalettePicker_Color(draft_colors[color_role]);
    PalettePreviewColors();
}

static void BuildPalette(View_t *view)
{
    Ui_Label(view->root, 33, 155, "Палитра");
    palette_preview = lv_obj_create(view->root);
    lv_obj_remove_style_all(palette_preview);
    lv_obj_set_pos(palette_preview, 114, 51);
    lv_obj_set_size(palette_preview, 132, 50);
    lv_obj_clear_flag(palette_preview, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_event_cb(palette_preview, DrawPreview, LV_EVENT_DRAW_MAIN_END, NULL);

    role_buttons[COLOR_EYES] = lv_obj_get_parent(Button(view, 85, 125, 83, "Глаза", PICK_EYES));
    role_buttons[COLOR_BROWS] = lv_obj_get_parent(Button(view, 180, 125, 83, "Брови", PICK_BROWS));
    role_buttons[COLOR_EXPRESSION] = lv_obj_get_parent(Button(view, 275, 125, 83, "Рот", PICK_EXPRESSION));
    role_buttons[COLOR_CHEEKS] = lv_obj_get_parent(Button(view, 123, 167, 100, "Щёки", PICK_CHEEKS));
    role_buttons[COLOR_BACKGROUND] = lv_obj_get_parent(Button(view, 237, 167, 100, "Фон", PICK_BACKGROUND));
    for (unsigned role = 0; role < PET_COLOR_COUNT; ++role)
        lv_obj_set_height(role_buttons[role], 34);

    PalettePicker_Build(view->root);
    lv_obj_set_height(lv_obj_get_parent(Button(view, 180, 312, 160, "Сброс цветов", PALETTE_RESET)), 36);
}

void Ui_Init(App_t *device)
{
    app = device;
    Ui_ThemeSet(Settings_Color(&app->settings, COLOR_BACKGROUND));
    timer_view = (app->settings.utility_flags & UTILITY_TIMER_MODE_MASK) >> UTILITY_TIMER_MODE_SHIFT;
    NetworkScreen_AnimationEnabled((app->settings.utility_flags & UTILITY_CONNECTION_STATIC) == 0);
    Build(FACE);
    Face_Build(pages[FACE].root, device);
    face_track.object = Ui_Label(pages[FACE].root, 281, 224, "");
    lv_obj_set_height(face_track.object, 2 * petbox_font.line_height);
    lv_label_set_long_mode(face_track.object, LV_LABEL_LONG_DOT);
    Ui_ThemeStyle(face_track.object, UI_TONE_TEXT, LV_PART_MAIN);
    Visible(face_track.object, false);
    ClockFace_BuildSleep(pages[FACE].root);
    Face_MessageControls(OpenFaceMessage, RepeatFaceMessage, StopFaceMessage, ReplyFaceMessage);
    AlarmScreen_BuildNotice(pages[FACE].root, device);
    AlarmScreen_BuildReminder(lv_layer_top());
#ifdef PETBOX_FACE_GIFT
    if (Services_WelcomePending())
        StartWelcome();
#endif
    startup_profile_until_ms = App_Now() + 4000;
    profile = true;
    Performance_Enable(profile);
    lv_scr_load(pages[FACE].root);
    Face_Draw();
    drawn_mood = app->pet.mood;
}

/* Одно начало мимики и один звук на смену жеста */
static void TouchExpression(PetMood_t mood, Sound_t sound, bool down)
{
    App_Contact(app, mood, page == SPEECH_PAGE ? SOUND_NONE : sound);
    if (app->pet.mood == mood)
        app->pet.touch_expression = down ? PET_TOUCH_HELD : PET_TOUCH_BRIEF;
}

/* Владельцем всего контакта остается экран первого касания */
void Ui_Touch(bool down, int x, int y)
{
    if (down)
        App_Activity(app, App_Now());
    if (face_control_touch) {
        face_control_touch = down;
        return;
    }
    if (screen_loading || target != page || app->alarms.ringing)
        return;
    if (sleep_clock_visible && down) {
        face_control_touch = true;
        Gesture_Reset(&touch, false);
        lv_indev_wait_release(lv_indev_get_act());
        App_Contact(app, PET_WAKE, SOUND_WAKE);
        return;
    }
    bool face = page == FACE;
    bool wake_face = page == SPEECH_PAGE && wake_speech;
    int64_t now = App_Now();
    bool started = !touch.down && !touch.blocked && down;
    bool released = touch.down && !down;
    if (face && started && Face_MessageControlAt(x, y)) {
        face_control_touch = true;
        return;
    }
    // Прокрутка ответа сохраняет владение контактом до его конца.
    bool face_touch = face || (wake_face && (touch.down ? touch.face : !SpeechScreen_AnswerAt(x, y)));
    EyeHit_t eye = face_touch && started ? Face_EyeAt(x, y) : EYE_OUTSIDE;
    TouchAction_t action = wake_face && face_touch ? Gesture_SampleDialogue(&touch, down, x, y, eye, now) :
        Gesture_Sample(&touch, face_touch, down, x, y, eye, now);

    if (page == PALETTE && ((down && touch.down) || released) && PaletteDrag(x, y, released))
        return;

    /* Движение отменяет контакт LVGL до событий кнопки. */
    bool note_scroll = (page == PERSONAL_PAGE ||
        (page == SPEECH_PAGE && SpeechScreen_AnswerAt(touch.origin_x, touch.origin_y))) &&
        abs(y - touch.origin_y) > abs(x - touch.origin_x);
    if (touch.skip_click && (down || released) && !note_scroll)
        lv_indev_wait_release(lv_indev_get_act());

#ifdef PETBOX_FACE_GIFT
    if (welcome_active && page == WELCOME_PAGE) {
        if (welcome_step == WELCOME_PRACTICE && action == TOUCH_SWIPE_RIGHT)
            target = CLOCK;
        return;
    }
    if (welcome_active && page == CLOCK) {
        if (action == TOUCH_SWIPE_LEFT) {
            welcome_step = WELCOME_DONE;
            target = WELCOME_PAGE;
        }
        return;
    }
#endif

    /* Удержание на экране утилиты открывает ее параметры. */
    if (down && touch.down && !touch.skip_click &&
        (IsUtility(page) || (page == WEATHER_PAGE && !WeatherScreen_Editing())) &&
        now - touch.start_ms >= TOUCH_HOLD_MS) {
        if (page == SETTINGS && settings_detailed)
            CloseAdvancedSettings();
        prefs_owner = page;
        target = UTILITY_PREFS;
        lv_indev_wait_release(lv_indev_get_act());
        return;
    }
    if (page == SETTINGS && settings_detailed) {
        if (action == TOUCH_SWIPE_RIGHT) {
            CloseAdvancedSettings();
            prefs_owner = SETTINGS;
            target = UTILITY_PREFS;
        }
        return;
    }
    if (page == UTILITY_PREFS && (action == TOUCH_SWIPE_LEFT || action == TOUCH_SWIPE_RIGHT)) {
        target = prefs_owner;
        return;
    }

    if (page == PACE_METER) {
        if (started) {
            lv_area_t cancel;
            lv_obj_get_coords(lv_obj_get_parent(pages[PACE_METER].action.object), &cancel);
            measuring = x < cancel.x1 || x > cancel.x2 || y < cancel.y1 || y > cancel.y2;
            short_sample = false;
        }
        if (released && measuring) {
            measuring = false;
            uint16_t speed = Gesture_MeasuredSpeed(&touch);
            if (speed) {
                App_SetPace(app, (PaceSample_t)(setting_field - SET_COUNT), speed);
                target = SETTINGS;
            }
            else
                short_sample = true;
        }
        return;
    }
    if (face_touch && (released || action == TOUCH_TRACK))
        App_ReleaseTouch(app, now, action == TOUCH_TRACK || now - touch.start_ms >= TOUCH_SETTLE_MS);
    if (page == GAME_PLAY) {
        if (action == TOUCH_SWIPE_RIGHT)
            target = GAME_LIST;
        else if (started)
            GameScreen_Touch(x, y, now);
        return;
    }
    if (page == GAME_LIST) {
        if (action == TOUCH_SWIPE_RIGHT)
            target = FACE;
        else if (GameList_Touch(&touch, started, released, x, y))
            target = GAME_PLAY;
        return;
    }
    if (face && (action == TOUCH_SWIPE_LEFT || action == TOUCH_SWIPE_RIGHT)) {
        target = action == TOUCH_SWIPE_LEFT ? GAME_LIST : last_utility;
        app->pet.tracking = false;
        return;
    }
    if (page == PALETTE && released) {
        if (action == TOUCH_SWIPE_LEFT)
            target = FACE;
        else if (action == TOUCH_SWIPE_RIGHT)
            target = SETTINGS;
        return;
    }
    if (action == TOUCH_SWIPE_RIGHT && (page == NETWORK_PAGE || page == NETWORK_SETUP_PAGE || page == MESSAGE_HISTORY)) {
        target = CONNECTIONS;
        return;
    }
    if (action == TOUCH_SWIPE_RIGHT && page == WEATHER_PAGE) {
        if (!WeatherScreen_Back()) {
            prefs_owner = CLOCK;
            target = UTILITY_PREFS;
        }
        return;
    }
    if (action == TOUCH_SWIPE_RIGHT && (page == ARCHIVE_PAGE || (page == SPEECH_PAGE && !wake_face))) {
        target = page == SPEECH_PAGE ? speech_return : RECORDER;
        return;
    }
    if (page == TRACKS_PAGE && (action == TOUCH_SWIPE_LEFT || action == TOUCH_SWIPE_RIGHT)) {
        if (track_origin == MUSIC_ORIGIN_LOCAL || (track_playlist && track_playlist != HOSTED_MUSIC_PLAYLISTS)) {
            if (action == TOUCH_SWIPE_RIGHT)
                BackFromTracks();
        }
        else
            SelectTrackTab(track_playlist == HOSTED_MUSIC_PLAYLISTS ? TRACKS_SAVED : TRACKS_PLAYLISTS);
        return;
    }
    if (action == TOUCH_SWIPE_RIGHT && (page == BACKUP_PAGE || page == PERSONAL_PAGE)) {
        target = DIAGNOSTICS;
        return;
    }
    if (action == TOUCH_SWIPE_RIGHT && (page == SOUND_LOCATOR || page == EDITOR || page == ALARMS ||
        page == PET_NAME_PAGE || page == NIGHT_PAGE || page == DIAGNOSTICS)) {
        target = page == EDITOR || page == ALARMS ? CLOCK : SETTINGS;
        return;
    }
    if (!face && !wake_face && action == TOUCH_SWIPE_LEFT) {
        target = FACE;
        return;
    }
    if (!face_touch) {
        if (released && IsUtility(page)) {
            int dx = x - touch.origin_x, dy = y - touch.origin_y;
            if (abs(dy) >= 55 && abs(dy) >= 2 * abs(dx) && touch.travel <= 1.4f * abs(dy))
                target = NextUtility(page, dy < 0 ? 1 : -1);
        }
        return;
    }
    /* Короткое касание лица открывает плеер во время музыки, в том числе между танцевальными движениями. */
    if (face && app->audio.mode == AUDIO_MUSIC &&
        (action == TOUCH_TAP || action == TOUCH_TAP_BURST || action == TOUCH_WINK_LEFT || action == TOUCH_WINK_RIGHT)) {
        target = PLAYER;
        app->pet.tracking = false;
        return;
    }
    app->pet.tracking = touch.down;
    if (touch.down) {
        app->pet.gaze_x = (x - 180) / 9;
        app->pet.gaze_y = (y - 157) / 10;
        app->pet.contact_ms = now;
        app->touch_motion_ms = touch.points[touch.newest].time_ms;
    }
    switch (action) {
    case TOUCH_TAP_BURST:
        if (wake_face)
            TouchExpression(PET_GIGGLE, SOUND_NONE, false);
        else
            App_TapLaugh(app);
        break;
    case TOUCH_CIRCLE: TouchExpression(PET_DIZZY, down ? SOUND_NONE : SOUND_DIZZY, down); break;
    case TOUCH_SCRATCH: TouchExpression(PET_GIGGLE, down ? SOUND_NONE : SOUND_GIGGLE, down); break;
    case TOUCH_STROKE:
        if (!wake_face || (!app->audio.speech_reply && !app->audio.speech_playing)) {
            TouchExpression(PET_LOVE, down ? SOUND_NONE : SOUND_PURR, down);
            if (wake_face && Setting_Value(&app->settings, SET_SOUNDS) && !app->settings.dnd)
                App_Audio(app, AUDIO_DIALOGUE_PURR);
        }
        break;
    case TOUCH_HOLD: TouchExpression(PET_SHY, SOUND_SHY, down); break;
    case TOUCH_DOUBLE: TouchExpression(PET_SURPRISED, SOUND_SURPRISE, false); break;
    case TOUCH_WINK_LEFT:
    case TOUCH_WINK_RIGHT:
        Face_Wink(action == TOUCH_WINK_RIGHT);
        TouchExpression(PET_WINK, SOUND_WINK, false);
        break;
    case TOUCH_TAP: TouchExpression(PET_CURIOUS, SOUND_CURIOSITY, false); break;
    default: break;
    }
}

static void ClockChoice(lv_obj_t *button, bool selected)
{
    if (selected)
        lv_obj_add_state(button, LV_STATE_CHECKED);
    else
        lv_obj_clear_state(button, LV_STATE_CHECKED);
}

static void RefreshClockEditor(View_t *view)
{
    static const char *const fields[] = { "Год", "Месяц", "День", "Часы", "Минуты" };
    bool zone_field = date_field == DATE_ZONE;
    Visible(clock_city_button, zone_field);
    Visible(clock_manual_button, zone_field);
    Visible(clock_auto_button, zone_field);
    Visible(clock_minus, !zone_field || !editor_by_city);
    Visible(clock_plus, !zone_field || !editor_by_city);
    lv_obj_set_y(view->value.object, (zone_field ? 79 : 94) - 13);
    lv_obj_set_y(view->detail.object, (zone_field ? 105 : 137) - 13);
    if (!zone_field) {
        Ui_Text(&view->value, "%02d.%02d.%04d  %02d:%02d", editor.tm_mday, editor.tm_mon + 1,
            editor.tm_year + 1900, editor.tm_hour, editor.tm_min);
        Ui_Text(&view->detail, "%s", fields[date_field]);
        return;
    }

    int city_seconds;
    bool city_known = editor_by_city && App_ClockCityOffset(&city_seconds);
    int offset_seconds = city_known ? city_seconds : editor_zone * CLOCK_ZONE_STEP_MIN * 60;
    int minutes = abs(offset_seconds) / 60;
    Ui_Text(&view->value, "UTC%c%02d:%02d", offset_seconds < 0 ? '-' : '+', minutes / 60, minutes % 60);
    Ui_Text(&view->detail, editor_by_city && !city_known ? "Резерв" : "");
    ClockChoice(clock_city_button, editor_by_city);
    ClockChoice(clock_manual_button, !editor_by_city);
    ClockChoice(clock_auto_button, editor_auto);
}

/* Измененные значения служебного экрана используют постоянные строки */
static void Refresh(View_t *view, int64_t now)
{
    static const char *const weekdays[] = { "Воскресенье", "Понедельник", "Вторник", "Среда",
        "Четверг", "Пятница", "Суббота" };
    static const char *const settings[SET_COUNT] = { [SET_LIGHT] = "Яркость", [SET_VOLUME] = "Громкость",
        [SET_SOUNDS] = "Звуки питомца", [SET_SENSE] = "Чувствительность", [SET_SLEEP] = "Сон через",
        [SET_EMPTY_MV] = "Батарея 0%", [SET_FULL_MV] = "Батарея 100%", [SET_MIC_FLIP] = "Лево и право",
        [SET_DETAIL] = "Больше деталей", [SET_DND] = "Не беспокоить", [SET_TEMPERAMENT] = "Характер" };
    static const char *const temperament[TEMPERAMENT_COUNT] = { "Спокойный", "Обычный", "Живой" };
    struct tm *date = &app->sensors.date;
    unsigned seconds = (app->left_ms + 999) / 1000;
    char battery_text[48];
    if (app->sensors.battery.mode == BAT_CONNECTED)
        snprintf(battery_text, sizeof(battery_text), "Батарея %d%%", app->sensors.battery.percent);
    else if (app->sensors.battery.mode == BAT_USB_ONLY)
        strlcpy(battery_text, "USB, BAT выкл", sizeof(battery_text));
    else
        strlcpy(battery_text, "BAT неизвестно", sizeof(battery_text));

    switch (page) {
    case PACE_METER:
        Ui_Text(&view->value, "%s", pace_names[setting_field - SET_COUNT]);
        Ui_Text(&view->detail, "%s", measuring ? "Идет замер" : short_sample ? "Слишком короткий след" : "Проведите пальцем");
        break;
    case SOUND_LOCATOR:
        RefreshLocator(view);
        break;
    case CLOCK: {
        uint16_t flags = app->settings.utility_flags;
        unsigned period_ms = 1000 * clock_period_seconds[(flags & UTILITY_CLOCK_PERIOD_MASK) >> UTILITY_CLOCK_PERIOD_SHIFT];
        bool practice = false;
#ifdef PETBOX_FACE_GIFT
        practice = welcome_active;
#endif
        bool slideshow = !practice && (flags & UTILITY_CLOCK_SLIDESHOW) != 0;
        bool force_weather = !practice && !slideshow && (flags & UTILITY_CLOCK_WEATHER_FOCUS) != 0;
        if (!touch.down)
            clock_weather_target = slideshow ? ((now - clock_slide_started_ms) / period_ms) % 2 : force_weather;
        ClockAnimation_t animation = slideshow ? ClockAnimation(flags) : CLOCK_ANIMATION_CUT;
        clock_weather_focus = ClockFace_Update(view->root, date, app->sensors.clock_valid,
            (flags & UTILITY_CLOCK_TEXT) != 0, true, clock_weather_target, force_weather, animation, now);
        lv_obj_t *clock_details[] = {clock_power.object, view->value.object, view->detail.object,
            lv_obj_get_parent(view->action.object), clock_alarm_button}; // Подписи и кнопки по позиции
        lv_opa_t opacity = ClockFace_Opacity();
        for (unsigned index = 0; index < sizeof(clock_details) / sizeof(*clock_details); ++index) {
            if (lv_obj_get_style_opa(clock_details[index], LV_PART_MAIN) != opacity)
                lv_obj_set_style_opa(clock_details[index], opacity, LV_PART_MAIN);
        }
        Visible(clock_power.object, !practice && !clock_weather_focus && Setting_Value(&app->settings, SET_DETAIL));
        Visible(view->value.object, !clock_weather_focus);
        Visible(view->detail.object, !clock_weather_focus);
        Visible(lv_obj_get_parent(view->action.object), !practice && (!clock_weather_focus || !app->sensors.clock_valid));
        Visible(clock_alarm_button, !practice && !clock_weather_focus);
        Ui_Text(&clock_power, "%s", battery_text);
        Ui_Text(&view->value, "%s", app->sensors.clock_valid ? "" : "Время неизвестно");
        if (app->sensors.clock_valid)
            Ui_Text(&view->action, "%02d.%02d.%04d", date->tm_mday, date->tm_mon + 1, date->tm_year + 1900);
        else
            Ui_Text(&view->action, Setting_Value(&app->settings, SET_DETAIL) ? "Дата и время" : "Дата");
        if ((setting_clock || Setting_ClockAuto(&app->settings)) && app->sensors.clock_result < 0)
            Ui_Text(&view->detail, "Ошибка записи RTC");
        else
            Ui_Text(&view->detail, "%s", app->sensors.clock_valid ? weekdays[date->tm_wday] : "");
        break;
    }
    case EDITOR:
        RefreshClockEditor(view);
        break;
    case TIMER: {
        static const char *const modes[TIMER_MODE_COUNT] = { "Таймер", "Секундомер", "Помодоро" };
        Ui_Text(&view->value, "%s", modes[timer_view]);
        bool adjust = timer_view == TIMER_COUNTDOWN ||
            (timer_view == TIMER_POMODORO && app->pomodoro.state == POMODORO_READY);
        Visible(timer_minus, adjust);
        Visible(timer_plus, adjust);
        if (timer_view == TIMER_STOPWATCH) {
            int64_t elapsed = Stopwatch_Elapsed(&app->stopwatch, App_Now()) / 1000;
            Visible(timer_reset, elapsed > 0 || app->stopwatch.running);
            TimerArt_Update(view->root, (unsigned)(elapsed % 3600), 0, app->stopwatch.running);
            if (elapsed >= 3600)
                Ui_Text(&view->detail, "%lld ч", (long long)(elapsed / 3600));
            else
                Ui_Text(&view->detail, "");
            Ui_TransportUpdate(&timer_control, app->stopwatch.running ? TRANSPORT_PAUSE : TRANSPORT_PLAY);
            Ui_Text(&view->action, "%s", app->stopwatch.running ? "Пауза" : "Старт");
            break;
        }
        if (timer_view == TIMER_POMODORO) {
            const Pomodoro_t *pomodoro = &app->pomodoro;
            bool running = pomodoro->state == POMODORO_RUNNING;
            Visible(timer_reset, pomodoro->state != POMODORO_READY || pomodoro->phase != POMODORO_WORK ||
                pomodoro->work_done != 0);
            unsigned left = (Pomodoro_Remaining(pomodoro, App_Now()) + 999) / 1000;
            TimerArt_Update(view->root, left, pomodoro->minutes[pomodoro->phase], running);
            if (pomodoro->phase == POMODORO_WORK)
                Ui_Text(&view->detail, "Работа %u/%u", pomodoro->work_done + 1, (unsigned)POMODORO_WORK_COUNT);
            else
                Ui_Text(&view->detail, "%s", pomodoro->phase == POMODORO_SHORT_BREAK ? "Перерыв" : "Длинный перерыв");
            Ui_TransportUpdate(&timer_control, running ? TRANSPORT_PAUSE : TRANSPORT_PLAY);
            Ui_Text(&view->action, "%s", running ? "Пауза" : "Старт");
            break;
        }
        TimerArt_Update(view->root, seconds, app->duration_min, app->running);
        Visible(timer_reset, app->running || app->finished || seconds != app->duration_min * 60u);
        if (app->finished)
            Ui_Text(&view->detail, "Время вышло");
        else if (app->running || seconds == app->duration_min * 60u)
            Ui_Text(&view->detail, "");
        else
            Ui_Text(&view->detail, "На паузе");
        Ui_TransportUpdate(&timer_control, app->running ? TRANSPORT_PAUSE : TRANSPORT_PLAY);
        Ui_Text(&view->action, "%s", app->running ? "Пауза" : "Старт");
        break;
    }
    case PLAYER: {
        bool service = app->audio.music_origin != MUSIC_ORIGIN_LOCAL;
        bool connected;
        bool known = HostedMusic_Account(app->audio.music_origin, &connected);
        bool missing_account = service && (!app->audio.music_service_configured || (known && !connected));
        RefreshPlayerCover(app->audio.music_cover_revision);
        Ui_TransportUpdate(&player_repeat, app->audio.play_order == PLAY_ORDER_REPEAT ?
            TRANSPORT_REPEAT_ONE : TRANSPORT_REPEAT);
        if (app->audio.music_shuffle)
            lv_obj_add_state(player_shuffle.button, LV_STATE_CHECKED);
        else
            lv_obj_clear_state(player_shuffle.button, LV_STATE_CHECKED);
        if (app->audio.play_order != PLAY_ORDER_SINGLE)
            lv_obj_add_state(player_repeat.button, LV_STATE_CHECKED);
        else
            lv_obj_clear_state(player_repeat.button, LV_STATE_CHECKED);
        bool several = service ? !missing_account : app->audio.track_total > 1;
        if (app->audio.ready && (!service || app->audio.music_service_selected))
            lv_obj_clear_state(player_control.button, LV_STATE_DISABLED);
        else
            lv_obj_add_state(player_control.button, LV_STATE_DISABLED);
        if (app->audio.ready && !missing_account)
            lv_obj_clear_state(player_previous.button, LV_STATE_DISABLED);
        else
            lv_obj_add_state(player_previous.button, LV_STATE_DISABLED);
        if (several && app->audio.ready)
            lv_obj_clear_state(player_next.button, LV_STATE_DISABLED);
        else
            lv_obj_add_state(player_next.button, LV_STATE_DISABLED);
        if (app->audio.music_seekable) {
            lv_obj_clear_state(player_seek_back, LV_STATE_DISABLED);
            lv_obj_clear_state(player_seek_forward, LV_STATE_DISABLED);
        }
        else {
            lv_obj_add_state(player_seek_back, LV_STATE_DISABLED);
            lv_obj_add_state(player_seek_forward, LV_STATE_DISABLED);
        }
        bool show_tracks = app->audio.ready && (!service || app->audio.music_service_configured);
        Visible(player_list, show_tracks);
        lv_obj_set_x(lv_obj_get_parent(player_volume.object), show_tracks ? 192 : 138);
        RefreshPlayerTitle(&view->value, service && !app->audio.music_service_selected ? "Выберите трек" :
            *app->audio.title ? app->audio.title : "Нет трека");
        HostedMusicStatus_t status = service ? HostedMusic_Status() : HOSTED_MUSIC_IDLE;
        if (status == HOSTED_MUSIC_PENDING)
            Ui_Text(&view->detail, "Загрузка");
        else if (missing_account)
            Ui_Text(&view->detail, "Нет аккаунта");
        else if (status == HOSTED_MUSIC_FAILED || app->audio.error)
            Ui_Text(&view->detail, "Ошибка");
        else if (!app->audio.ready)
            Ui_Text(&view->detail, "Нет звука");
        else if (service && !app->audio.music_service_selected)
            Ui_Text(&view->detail, "Откройте треки");
        else if (app->audio.music_seeking && !app->audio.music_paused)
            Ui_Text(&view->detail, "Перемотка");
        else if (app->audio.music_buffering)
            Ui_Text(&view->detail, "Ожидание");
        else
            Ui_Text(&view->detail, "");
        /* Длительность отсутствует у эфира, но его прошедшее время доступно. */
        bool show_time = app->audio.mode == AUDIO_MUSIC || app->audio.music_paused ||
            app->audio.music_elapsed_s || app->audio.music_duration_s;
        uint32_t elapsed = app->audio.music_elapsed_s, duration = app->audio.music_duration_s;
        Visible(player_progress, show_time && duration);
        bool show_labels = show_time && (!view->detail.text[0] || (elapsed < 3600 && duration < 3600));
        Visible(player_elapsed.object, show_labels);
        Visible(player_duration.object, show_labels && duration);
        if (show_time)
            Ui_Text(&player_elapsed, "%u:%02u", (unsigned)(elapsed / 60), (unsigned)(elapsed % 60));
        if (duration) {
            Ui_Text(&player_duration, "%u:%02u", (unsigned)(duration / 60), (unsigned)(duration % 60));
            lv_bar_set_value(player_progress, elapsed >= duration ? 1000 : (uint64_t)elapsed * 1000 / duration,
                LV_ANIM_OFF);
        }
        Ui_TransportUpdate(&player_control, app->audio.mode == AUDIO_MUSIC ? TRANSPORT_PAUSE : TRANSPORT_PLAY);
        break;
    }
    case RECORDER: {
        bool recording = app->audio.mode == AUDIO_RECORD;
        bool replaying = app->audio.mode == AUDIO_REPLAY;
        bool has_recording = app->audio.saved;
        lv_obj_t *replay = lv_obj_get_parent(replay_action.object);
        bool show_replay = replaying || (has_recording && !recording && app->audio.ready);
        Visible(replay, show_replay);
        bool show_speech = false;
#ifdef PETBOX_FACE_GIFT
        show_speech = app->audio.speech_gateway;
        Visible(recorder_speech, show_speech);
        lv_obj_set_x(recorder_speech, show_replay ? 244 : 197);
        lv_obj_set_width(recorder_speech, show_replay ? 57 : 88);
#endif
        lv_obj_set_x(replay, show_speech ? 62 : 70);
        lv_obj_set_width(replay, show_speech ? 82 : 110);
        lv_obj_set_x(recorder_archive, show_replay ? (show_speech ? 150 : 195) : (show_speech ? 75 : 126));
        lv_obj_set_width(recorder_archive, show_replay ? 88 : 108);
        RecorderArt_Update(view->root, app->audio.level,
            !(app->settings.utility_flags & UTILITY_RECORDER_NO_METER) && app->audio.ready &&
            (app->audio.mode == AUDIO_QUIET || app->audio.mode == AUDIO_RECORD), app->audio.mode == AUDIO_RECORD, App_Now());
        Ui_TransportUpdate(&replay_control, app->audio.mode == AUDIO_REPLAY ? TRANSPORT_STOP : TRANSPORT_PLAY);
        Ui_TransportUpdate(&record_control, app->audio.mode == AUDIO_RECORD ? TRANSPORT_STOP : TRANSPORT_RECORD);
        Ui_Text(&replay_action, "%s", app->audio.mode == AUDIO_REPLAY ? "Стоп" : "Прослушка");
        if (recording || replaying || has_recording)
            Ui_Text(&view->value, "%u:%02u", app->audio.recorded_ms / 60000, app->audio.recorded_ms / 1000 % 60);
        else
            Ui_Text(&view->value, "");
        Ui_Text(&view->detail, "%s", app->audio.error ? "Ошибка записи или чтения" :
            !app->audio.ready ? "Звук недоступен" : app->audio.card ? "" : "Память до 30 с");
        Ui_Text(&view->action, "%s", app->audio.mode == AUDIO_RECORD ? "Стоп" : "Запись");
        break;
    }
    case SETTINGS:
        Ui_Text(&settings_title, "%s", app->sensors.storage_error ? "Не сохранено" :
            settings_detailed ? "Дополнительно" : "Настройки");
        Ui_Text(&settings_more, "%s", settings_detailed ? "Назад" : "Ещё");
        if (app->sensors.storage_error)
            lv_obj_add_state(settings_title.object, LV_STATE_USER_1);
        else
            lv_obj_clear_state(settings_title.object, LV_STATE_USER_1);
        Visible(pet_name_button, setting_field == SET_TEMPERAMENT);
        Visible(night_button, setting_field == SET_SLEEP);
        if (setting_field >= SET_COUNT) {
            unsigned sample = setting_field - SET_COUNT;
            unsigned speed = app->settings.pace[sample];
            lv_obj_add_flag(setting_minus, LV_OBJ_FLAG_HIDDEN);
            lv_obj_add_flag(setting_plus, LV_OBJ_FLAG_HIDDEN);
            lv_obj_clear_flag(measure_button, LV_OBJ_FLAG_HIDDEN);
            Ui_Text(&view->value, "%s", pace_names[sample]);
            if (speed)
                Ui_Text(&view->detail, "%u пикс/с", speed);
            else
                Ui_Text(&view->detail, "Нет замера");
            static const unsigned threshold[PACE_COUNT] = { [PACE_FOLLOW] = TRACK_PX_PER_S,
                [PACE_STROKE] = STROKE_PX_PER_S, [PACE_TICKLE] = SCRATCH_PX_PER_S };
            Ui_Text(&view->action, sample == PACE_FOLLOW ? "Ориентир %u пикс/с" : "Вход от %u пикс/с", threshold[sample]);
            break;
        }
        unsigned gate = app->audio.ready && app->audio.mode == AUDIO_QUIET && !app->alarms.ringing ? app->audio.voice_gate : 0;
        SettingsArt_Update(view->root, setting_index, settings_detailed ? settings_advanced_count : settings_basic_count,
            setting_field == SET_SENSE && app->settings.values[SET_SENSE] ? gate : 0, app->audio.voice_level);
        lv_obj_clear_flag(setting_minus, LV_OBJ_FLAG_HIDDEN);
        lv_obj_clear_flag(setting_plus, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(measure_button, LV_OBJ_FLAG_HIDDEN);
        Ui_Text(&view->value, "%s", settings[setting_field]);
        if (setting_field == SET_EMPTY_MV || setting_field == SET_FULL_MV) {
            unsigned mv = app->settings.values[setting_field];
            Ui_Text(&view->detail, "%u,%02u В", mv / 1000, mv % 1000 / 10);
        }
        else if (setting_field == SET_DETAIL)
            Ui_Text(&view->detail, "%s", app->settings.values[SET_DETAIL] ? "Да" : "Нет");
        else if (setting_field == SET_MIC_FLIP)
            Ui_Text(&view->detail, "%s", app->settings.values[SET_MIC_FLIP] ? "Зеркально" : "Обычно");
        else if (setting_field == SET_SOUNDS)
            Ui_Text(&view->detail, "%s", app->settings.values[SET_SOUNDS] ? "Включены" : "Выключены");
        else if (setting_field == SET_DND)
            Ui_Text(&view->detail, "%s", app->settings.dnd ? "Вкл." : "Выкл.");
        else if (setting_field == SET_TEMPERAMENT)
            Ui_Text(&view->detail, "%s", temperament[app->settings.temperament]);
        else
            Ui_Text(&view->detail, "%u %s", Setting_Value(&app->settings, setting_field), setting_field == SET_SLEEP ? "мин" : "%");
        if (setting_field == SET_SENSE && app->settings.values[SET_SENSE] && gate) {
            // На шкале настройки текущий порог соответствует ее уставке.
            unsigned sense = app->settings.values[SET_SENSE];
            unsigned noise = LV_MIN(app->audio.voice_level, 2 * gate);
            unsigned level = (noise * sense * 10u + gate / 2) / gate;
            Ui_Text(&view->action, "%u,%u%%", level / 10, level % 10);
        }
        else if ((setting_field == SET_EMPTY_MV || setting_field == SET_FULL_MV) && app->sensors.battery_mv >= 0)
            Ui_Text(&view->action, "Сейчас %.2f В", app->sensors.battery_mv / 1000.0);
        else
            Ui_Text(&view->action, "");
        break;
    case DIAGNOSTICS: {
        if (device_has_personal != PersonalAvailable())
            ApplyUtilityStyle(DIAGNOSTICS);
        char temperature[16] = "---";
        if (isfinite(app->sensors.chip_c))
            snprintf(temperature, sizeof(temperature), "%.1f", app->sensors.chip_c);
        if (app->sensors.battery.mode == BAT_CONNECTED)
            Ui_Text(&view->value, "%d%%", app->sensors.battery.percent);
        else
            Ui_Text(&view->value, "%s", app->sensors.battery.mode == BAT_USB_ONLY ? "USB" : "-");
        Ui_Text(&device_version, "ПО %s", esp_app_get_description()->version);
        if (!lv_obj_has_state(view->root, LV_STATE_USER_1)) {
            Ui_Text(&view->detail, "Карта SD %s", app->audio.card ? "подключена" : "не вставлена");
            const unsigned hidden_memory[MEMORY_COUNT] = {0};
            DeviceArt_Update(view->root, app->sensors.battery.mode == BAT_CONNECTED ? app->sensors.battery.percent : -1, app->sensors.battery_mv,
                hidden_memory);
            break;
        }
        Ui_Text(&view->detail, "SD %s    Чип %s C", app->audio.card ? "есть" : "нет", temperature);
        static const unsigned caps[MEMORY_COUNT] = {MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT,
            MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA, MALLOC_CAP_SPIRAM};
        unsigned percent[MEMORY_COUNT];
        for (unsigned group = 0; group < MEMORY_COUNT; ++group) {
            unsigned available = heap_caps_get_free_size(caps[group]);
            unsigned total = heap_caps_get_total_size(caps[group]);
            percent[group] = total ? available * 100u / total : 0;
            if (total)
                Ui_Text(&free_memory[group], "%u КБ", available / 1024);
            else
                Ui_Text(&free_memory[group], "---");
        }
        DeviceArt_Update(view->root, app->sensors.battery.mode == BAT_CONNECTED ? app->sensors.battery.percent : -1,
            app->sensors.battery_mv, percent);
        if (profile)
            lv_obj_add_state(lv_obj_get_parent(view->action.object), LV_STATE_CHECKED);
        else
            lv_obj_clear_state(lv_obj_get_parent(view->action.object), LV_STATE_CHECKED);
        break;
    }
    default: break;
    }
}

/* Лицо, приборы и диагностика получают снимки с разными периодами */
void Ui_Update(void)
{
    AudioMessageDeletion_t deletion;
    if (Audio_TakeMessageDeletion(&deletion) && deletion.removed) {
        Messages_Forget(&app->messages, deletion.id);
        if (page == MESSAGE_HISTORY)
            MessageHistory_Refresh();
    }
    int64_t now = App_Now();
    AlarmScreen_Reminder(now < app->reminder_until_ms ? app->reminder_notice : 0);
    NetworkSetupScreen_Update();
    if (startup_profile_until_ms && now >= startup_profile_until_ms) {
        startup_profile_until_ms = 0;
        profile = false;
        Performance_Enable(profile);
    }

    static bool was_finished;
    static bool was_ringing;
    static bool was_music; // Предыдущий снимок воспроизведения
    if (app->finished && !was_finished)
        target = FACE;
    was_finished = app->finished;
    bool ringing = app->alarms.ringing != 0;
    bool music = app->audio.mode == AUDIO_MUSIC;
    bool manual_music = target == SPEECH_PAGE && !wake_speech && !app->message_composing &&
        App_SpeechStatus(app) == SPEECH_STATUS_APPLIED;
    if (music && !was_music && !ringing && (target == PLAYER || target == TRACKS_PAGE || manual_music))
        target = FACE;
    was_music = music;
    bool wake_finished = false; // Естественный возврат сохраняет короткий разговор
#ifdef PETBOX_FACE_GIFT
    if (welcome_close_setup && Network_Request(NETWORK_CANCEL_SETUP))
        welcome_close_setup = false;
    if (welcome_active && welcome_step == WELCOME_NETWORK && SetupPortal_Completed()) {
        NetworkSetupInfo_t info;
        if (Network_SetupInfo(&info) && !info.usb)
            PracticeWelcome();
    }
    if (welcome_active && !ringing && !app->finished && target == FACE)
        target = WELCOME_PAGE;
#endif
    if (ringing != was_ringing) {
        if (ringing)
            target = FACE;
        int x, y;
        Gesture_Reset(&touch, Services_Touch(&x, &y, NULL));
        AlarmScreen_Notice();
        was_ringing = ringing;
    }
    bool button_dialogue = app->music_dialogue_requested;
    app->music_dialogue_requested = false;
    bool wake = Audio_TakeWake() && Ui_FaceVisible();
    if ((wake || button_dialogue) && !ringing && !app->finished && App_BeginWakeSpeech(app, true, button_dialogue)) {
        speech_return = FACE;
        target = SPEECH_PAGE;
        wake_speech = true;
        wake_next_ms = 0;
        wake_reconnect_until_ms = 0;
        next_frame = 0;
    } else if (button_dialogue)
        App_Audio(app, AUDIO_MUSIC_STOP);
    if (app->voice_view != VOICE_VIEW_NONE) {
        static const Page_t voice_pages[] = { // Штатный экран по значению VoiceView_t
            [VOICE_VIEW_CLOCK] = CLOCK,
            [VOICE_VIEW_TIMER] = TIMER,
            [VOICE_VIEW_ALARMS] = ALARMS,
            [VOICE_VIEW_RECORDER] = RECORDER,
            [VOICE_VIEW_PLAYER] = PLAYER,
            [VOICE_VIEW_MESSAGES] = MESSAGE_HISTORY,
            [VOICE_VIEW_SETTINGS] = SETTINGS,
            [VOICE_VIEW_GAMES] = GAME_LIST,
            [VOICE_VIEW_WEATHER] = WEATHER_PAGE
        };
        if (target == SPEECH_PAGE && !app->message_composing) {
            target = voice_pages[app->voice_view];
            wake_finished = true;
        }
        app->voice_view = VOICE_VIEW_NONE;
    }
    if (wake_speech && app->message_composing) {
        // Ручное подтверждение сообщения заменяет автоматическое продолжение диалога.
        wake_speech = false;
        wake_next_ms = 0;
        wake_reconnect_until_ms = 0;
    }
    if (wake_speech && page == SPEECH_PAGE && target == SPEECH_PAGE) {
        SpeechStatus_t status = App_SpeechStatus(app);
        bool music_pending = status == SPEECH_STATUS_APPLIED && HostedMusic_Status() == HOSTED_MUSIC_PENDING;
        bool busy = app->speech_auto_send || status == SPEECH_STATUS_WAITING || status == SPEECH_STATUS_ACTIVE ||
            app->speech_pending || app->audio.speech_reply || app->audio.speech_playing || music_pending;
        // Пока сеть восстанавливается, токен диалога остается у шлюза.
        bool followup = app->audio.mode == AUDIO_QUIET && (status == SPEECH_STATUS_ANSWER ||
            status == SPEECH_STATUS_APPLIED || status == SPEECH_STATUS_OFFLINE ||
            status == SPEECH_STATUS_GATEWAY_ERROR || status == SPEECH_STATUS_TIMEOUT);
        NetworkStatus_t network = {0};
        if (!busy && followup)
            Network_Status(&network);
        if (!busy && music && status == SPEECH_STATUS_APPLIED) {
            wake_finished = true;
            target = FACE;
        }
        else if (!busy && followup && network.phase != NETWORK_ONLINE) {
            if (!wake_reconnect_until_ms)
                wake_reconnect_until_ms = now + 60000;
            wake_next_ms = 0;
            if (now >= wake_reconnect_until_ms)
                target = FACE;
        }
        else if (busy)
            wake_next_ms = 0;
        else if (!wake_next_ms)
            wake_next_ms = now + (followup ? 450 : 1600);
        else if (now >= wake_next_ms) {
            if (followup && App_BeginWakeSpeech(app, false, false)) {
                wake_next_ms = 0;
                wake_reconnect_until_ms = 0;
            }
            else {
                wake_finished = status == SPEECH_STATUS_ANSWER || status == SPEECH_STATUS_APPLIED ||
                    status == SPEECH_STATUS_EMPTY;
                target = FACE;
            }
        }
    }
    if (target == PERSONAL_PAGE && !PersonalAvailable()) {
        if (page == PERSONAL_PAGE)
            PersonalScreen_Update(&(PersonalScreenSnapshot_t){0});
        target = DIAGNOSTICS;
    }
    if (target != page) {
        lv_obj_t *previous_root = pages[page].root;
        if (page == NETWORK_PAGE)
            NetworkScreen_Leave();
        if (page == NETWORK_SETUP_PAGE)
            NetworkSetupScreen_Leave();
        if (page == WEATHER_PAGE)
            WeatherScreen_Leave();
        if (page == ARCHIVE_PAGE)
            RecordingsScreen_Leave();
        if (page == MESSAGE_HISTORY)
            MessageHistory_Leave();
        if (page == SPEECH_PAGE) {
            bool cue = wake_speech && !ringing && !app->finished && !music;
            wake_speech = false;
            wake_reconnect_until_ms = 0;
            SpeechScreen_Visible(false);
            Face_Speech(false, false, false, 0);
            if (wake_finished)
                App_FinishWakeSpeech(app, cue);
            else
                App_LeaveSpeech(app, cue);
        }
        if (page == PERSONAL_PAGE)
            App_Audio(app, AUDIO_PERSONAL_STOP);
        screen_loading = true;
        Gesture_Reset(&touch, true);
        App_ReleaseTouch(app, now, true);
        lv_scr_load_anim_t transition = LV_SCR_LOAD_ANIM_FADE_ON;
        if ((page == FACE && IsUtility(target)) || (page == GAME_LIST && target == FACE))
            transition = LV_SCR_LOAD_ANIM_MOVE_RIGHT;
        else if (target == FACE || (page == FACE && target == GAME_LIST))
            transition = LV_SCR_LOAD_ANIM_MOVE_LEFT;
        else if (IsUtility(page) && IsUtility(target))
            transition = target == NextUtility(page, 1) ? LV_SCR_LOAD_ANIM_MOVE_TOP : LV_SCR_LOAD_ANIM_MOVE_BOTTOM;
        bool discard = page == GAME_LIST || page == GAME_PLAY;
        if (discard)
            pages[page].root = NULL;
        page = target;
        if (IsUtility(page))
            last_utility = page;
        if (!pages[page].root) {
            pages[page] = (View_t){0};
            Build(page);
        }
        if (page == SPEECH_PAGE) {
            Visible(face_track.object, false);
            SpeechScreen_Visible(true);
        }
        if (page == MESSAGE_HISTORY)
            MessageHistory_Enter();
        if (page != FACE) {
            Face_Messages(false, 0, false, false, false, false, false);
            if (previous_root == pages[FACE].root && page != SPEECH_PAGE)
                Face_Speech(false, false, false, 0);
        }
        if (IsUtility(page) || page == DIAGNOSTICS)
            ApplyUtilityStyle(page);
        if (page == UTILITY_PREFS)
            RefreshUtilityPrefs();
        if (page == CLOCK) {
            clock_slide_started_ms = now;
            clock_weather_focus = clock_weather_target = false;
            ClockFace_ResetTransition();
        }
        if (page == WEATHER_PAGE)
            WeatherScreen_SetCompact((app->settings.utility_flags & UTILITY_WEATHER_COMPACT) != 0);
        if (page == PALETTE) {
            Settings_GetPalette(&app->settings, draft_colors);
            ShowPalette();
        }
        if (page == GAME_PLAY)
            GameScreen_Start(now);
        if (page == PACE_METER) {
            measuring = false;
            short_sample = false;
        }
        if (page == ALARMS)
            AlarmScreen_Open();
        if (page == PET_NAME_PAGE)
            PetNameScreen_Open(app->settings.pet_name);
        if (page == NIGHT_PAGE)
            NightScreen_Open(app->settings.night_start, app->settings.night_end);
        if (page == BACKUP_PAGE)
            App_BackupOpen(app);
        if (page == TRACKS_PAGE)
            OpenTracks();
        if (page == EDITOR) {
            editor = app->sensors.clock_valid ? app->sensors.date :
                (struct tm){ .tm_year = 126, .tm_mon = 0, .tm_mday = 1 };
            editor_zone = Setting_ClockZone(&app->settings);
            editor_auto = Setting_ClockAuto(&app->settings);
            editor_by_city = Setting_ClockZoneByCity(&app->settings);
            editor_time_changed = false;
            date_field = DATE_YEAR;
        }
        if (pages[page].root != previous_root)
            lv_scr_load_anim(pages[page].root, transition, 170, 0, discard);
        else
            screen_loading = false;
        next_frame = 0;
    }
#ifdef PETBOX_FACE_GIFT
    if (page == CLOCK) {
        if (welcome_active && !practice_hint) {
            practice_hint = Ui_Label(pages[CLOCK].root, 287, 224, "Смахните влево");
            Ui_ThemeStyle(practice_hint, UI_TONE_MUTED, LV_PART_MAIN);
        }
        if (practice_hint)
            Visible(practice_hint, welcome_active);
    }
#endif
    if (page == GAME_PLAY && !screen_loading)
        GameScreen_Update(now);
    bool show_sleep_clock = Ui_FaceVisible() && app->pet.mood == PET_SLEEP && !ringing && !app->finished &&
        now - app->pet.since_ms >= SLEEP_FACE_MS;
    if (show_sleep_clock != sleep_clock_visible) {
        sleep_clock_visible = show_sleep_clock;
        if (!sleep_clock_visible)
            ClockFace_ShowSleep(false, NULL, false);
        next_frame = 0;
    }
    if (sleep_clock_visible) {
        if (now >= next_frame) {
            ClockFace_ShowSleep(true, &app->sensors.date, app->sensors.clock_valid);
            next_frame = now + 500;
        }
        return;
    }
    if (now < next_frame && (page != FACE || drawn_mood == app->pet.mood))
        return;
    if (page == FACE) {
        const Message_t *next = Messages_Next(&app->messages);
        const Message_t *current = Messages_Current(&app->messages);
        bool talking = current && app->audio.message_status == AUDIO_MESSAGE_PLAYING &&
            app->audio.message_attempt == app->messages.attempt;
        Face_Speech(current != NULL, talking, current && current->type == SPEECH_MESSAGE_WISH,
            app->audio.speech_output_level);
        Face_Messages(!ringing, next ? Messages_Unheard(&app->messages) : 0,
            next && next->type == SPEECH_MESSAGE_WISH, current != NULL,
            app->message_actions && Messages_Last(&app->messages), App_MessageCanCompose(app, true), app->message_error);
        Face_Draw();
        bool show_track = app->pet.mood == PET_DANCE && app->audio.mode == AUDIO_MUSIC && *app->audio.title;
        Visible(face_track.object, show_track);
        if (show_track)
            Ui_Text(&face_track, "%s", app->audio.title);
        drawn_mood = app->pet.mood;
    }
#ifdef PETBOX_FACE_GIFT
    else if (page == WELCOME_PAGE) {
        NetworkSetupInfo_t info;
        bool connected = welcome_step == WELCOME_NETWORK && Network_SetupInfo(&info) && !info.usb;
        WelcomeScreen_Show(welcome_step, connected ? &info : NULL, now < welcome_setup_until, welcome_restart);
    }
#endif
    else if (page == NETWORK_PAGE)
        NetworkScreen_Refresh();
    else if (page == NETWORK_SETUP_PAGE)
        NetworkSetupScreen_Refresh();
    else if (page == WEATHER_PAGE)
        WeatherScreen_Refresh();
    else if (page == ARCHIVE_PAGE)
        RecordingsScreen_Refresh();
    else if (page == MESSAGE_HISTORY) {
        static AudioMessageHistory_t history; // Последняя полученная страница
        MessageHistory_Storage(app->audio.card_checked, app->audio.card);
        MessageHistory_Pair(MessageService_PairState());
        if (message_event_pending && app->audio.message_event_serial == message_event_serial) {
            message_event_pending = false;
            MessageHistory_EventResult(app->audio.message_event_saved);
        }
        if (Audio_TakeMessageHistory(&history)) {
            if (history.ready)
                MessageHistory_Show(history.before, history.entries, history.count, history.has_older);
            else
                MessageHistory_Error(history.before);
        }
    }
    else if (page == TRACKS_PAGE)
        RefreshTracks();
    else if (page == UTILITY_PREFS && prefs_owner == PLAYER)
        RefreshMusicPrefs();
    else if (page == BACKUP_PAGE)
        SettingsBackupScreen_Show(app->backup_status, app->audio.card);
    else if (page == PERSONAL_PAGE) {
        PersonalScreenSnapshot_t snapshot = { .text = Audio_PersonalNote(),
            .voice_available = app->audio.personal_audio, .playing = app->audio.personal_playing,
            .playback_allowed = app->audio.ready && app->audio.mode == AUDIO_QUIET && !app->alarms.ringing };
        PersonalScreen_Update(&snapshot);
    }
    else if (page == SPEECH_PAGE) {
        SpeechMessageKind_t kind = app->speech_reply_kind == SPEECH_MESSAGE_AUTO ?
            app->speech_kind : app->speech_reply_kind;
        bool talking = app->audio.speech_reply || app->audio.speech_playing;
        if (wake_speech && talking && app->pet.mood == PET_LOVE && app->pet.touch_expression != PET_TOUCH_NONE)
            Pet_React(&app->pet, PET_IDLE, now, false);
        Face_Speech(true, talking, kind == SPEECH_MESSAGE_WISH, app->audio.speech_output_level);
        Face_Draw();
        SpeechScreen_Show(App_SpeechStatus(app), app->audio.speech_playing,
            App_CanSendSpeech(app), app->audio.speech_reply, app->speech_answer, app->speech_kind, wake_speech,
            app->audio.voice_level, app->audio.speech_output_level);
    }
    else
        Refresh(&pages[page], now);
    bool animated = page == SPEECH_PAGE || (page == CLOCK && ClockFace_Animating());
    next_frame = now + (page == FACE ? 16 : animated ? 25 : page == DIAGNOSTICS ? 500 : 80);
}
