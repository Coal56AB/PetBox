#include "ui.h"
#include <limits.h>
#include "input/gesture.h"
#include "pet/face.h"
#include "pet/name_screen.h"
#include "pet/night_screen.h"
#include "pet/personal_screen.h"
#include "palette_picker.h"
#include "widgets.h"
#include "value_wheel.h"
#include "audio/player_backdrop.h"
#include "carousel_cache.h"
#include "clock_face.h"
#include "utility_art.h"
#include "welcome_screen.h"
#include "startup_ring.h"
#include "app/alarm_screen.h"
#include "app/settings_backup_screen.h"
#include "audio/recordings_screen.h"
#include "audio/speech_screen.h"
#include "message_history.h"
#include "message_transition.h"
#include "motion.h"
#include "network/message_service.h"
#include "network/setup_portal.h"
#include "audio/tracks_screen.h"
#include "network/network.h"
#include "network/remote_settings.h"
#include "network/hosted_music.h"
#include "network/network_screen.h"
#include "network/music_login_screen.h"
#include "network/weather_screen.h"
#include "network/weather_service.h"
#include "network/ota_update.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "esp_app_desc.h"
#include "esp_random.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "lvgl.h"
#include "src/draw/sw/lv_draw_sw.h"
#include "src/draw/sw/lv_draw_sw_blend.h"
#include "diagnostics/performance.h"
#include "display/display_port.h"
#ifdef PETBOX_AUDIO_DIAG
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#endif

LV_FONT_DECLARE(petbox_font);
LV_FONT_DECLARE(lv_font_montserrat_48);
/* Номера экранов служат индексами, порядок карусели определен отдельно. */
typedef enum { FACE, CLOCK, TIMER, RECORDER, PLAYER, SETTINGS, CONNECTIONS, DIAGNOSTICS, EDITOR, ALARMS, PALETTE,
    SOUND_LOCATOR, PACE_METER, NETWORK_PAGE, NETWORK_SETUP_PAGE, ARCHIVE_PAGE, TRACKS_PAGE,
    SPEECH_PAGE, PET_NAME_PAGE, NIGHT_PAGE, BACKUP_PAGE, UTILITY_PREFS, PERSONAL_PAGE, MESSAGE_HISTORY, WEATHER_PAGE,
    WELCOME_PAGE, SETTINGS_HOME, SETTINGS_PET, SETTINGS_SOUND, SETTINGS_DEVICE, PLAYER_SOUND, CLOCK_PREFS_PAGE, CLOCK_MODE_PAGE, CLOCK_INTERVAL_PAGE,
    MUSIC_LOGIN_PAGE, REMOTE_ACCESS_PAGE, PAGE_COUNT } Page_t;
typedef enum { GO_SETTINGS, GO_EDIT, GO_PALETTE, GO_LOCATOR, GO_MEASURE, GO_ALARMS, GO_NETWORK, GO_RECORDINGS,
    GO_TRACKS, GO_PET_NAME, GO_NIGHT, GO_BACKUP, GO_DEVICE, GO_NETWORK_SETUP, GO_PERSONAL, GO_SPEECH, GO_HISTORY, LESS, MORE, ACTION, SECONDARY, NEXT, PREVIOUS, PERF,
    DEVICE_DETAILS, PICK_EYES, PICK_EXPRESSION, PICK_CHEEKS, PICK_BACKGROUND, PICK_BROWS,
    PALETTE_RESET, CLOCK_AUTO, CLOCK_ZONE_CITY, CLOCK_ZONE_MANUAL, MUSIC_SHUFFLE, MUSIC_REPEAT,
    CLOCK_WEATHER_LOCATION, SETTINGS_MORE, MUSIC_LOCAL, MUSIC_YANDEX, MUSIC_VK,
    OPEN_UTILITY_PREFS, REPLAY_WELCOME, GO_ADVANCED, OPEN_TIMER, OPEN_COUNTDOWN, OPEN_STOPWATCH,
    OPEN_PET, OPEN_SOUND, OPEN_CONNECTION, OPEN_DEVICE, OPEN_DND, OPEN_SOUNDS, OPEN_SLEEP, OPEN_CHARACTER, OPEN_GENDER,
    OPEN_CLOCK_MODES, SELECT_CLOCK_TIME, SELECT_CLOCK_WEATHER, SELECT_CLOCK_ALTERNATE, CYCLE_PLAYER_SOURCE,
    TOGGLE_PLAYER_BACKDROP, GO_MUSIC_LOGIN, GO_REMOTE_ACCESS } Action_t;
typedef enum { DATE_DAY, DATE_MONTH, DATE_YEAR, DATE_HOUR, DATE_MINUTE, DATE_FIELDS } DateField_t;
typedef struct {
    lv_obj_t *root;         // Постоянный экран
    lv_obj_t *screen;       // Отдельная оболочка перемещаемой вкладки
    Label_t value, detail;  // Значение и пояснение
    Label_t action;         // Изменяемая подпись главной кнопки
} View_t;
static View_t *pages;
static App_t *app;
static TouchGesture_t touch;
static bool screen_loading;
static Page_t leaving_page = PAGE_COUNT; // Скрытая после перехода страница, ожидающая очистки
static lv_obj_t *firmware_panel, *firmware_ring; // Экран установки и кольцо прогресса
static Label_t firmware_percent; // Процент записи образа
static bool display_slide; // Входящий экран движется поверх уже выведенного предыдущего
static bool face_control_touch; // Начавшееся на кнопке касание остается у LVGL
static PetColor_t color_role;
static uint32_t draft_colors[PET_COLOR_COUNT];   // RGB888 по детали лица
static lv_color_t preview_colors[PET_COLOR_COUNT]; // Видимые цвета миниатюры по детали лица
static lv_color_t preview_pupil;
static lv_obj_t *role_buttons[PET_COLOR_COUNT];  // Кнопка выбора детали по PetColor_t
static lv_obj_t *palette_preview;
static Label_t palette_title; // Подсказка выхода из палитры во время знакомства
static lv_obj_t *sound_ring;
static SoundBearing_t ring_projection = BEARING_UNKNOWN;

static int64_t startup_profile_until_ms;
static lv_obj_t *startup_panel; // Кольцо подготовки по краю круглого экрана
static int64_t startup_at_ms, startup_frame_ms, startup_wake_ms; // Начало ожидания, кадр и пробуждение, мс
static AppStartupPhase_t startup_phase;
static bool startup_skip; // Касание начинает пробуждение, не ждёт сеть
static bool startup_curiosity; // Однократная звуковая реакция при выглядывании
enum { STARTUP_REVEAL_MS = 6000, STARTUP_LIGHT_MS = 650, STARTUP_WAKE_MS = 2000,
    STARTUP_NETWORK_MAX_MS = 17000, STARTUP_MAX_MS = 30000, STARTUP_FRAME_MS = 16, STARTUP_PROFILE_TAIL_MS = 4000,
    STARTUP_RING_REVEAL_MS = 1400, STARTUP_RING_SPAN = 100,
    STARTUP_RING_TURN_MS = 1800, STARTUP_RING_FILL_MS = 450, STARTUP_RING_HOLD_MS = 120,
    STARTUP_RING_FADE_MS = 400, STARTUP_FRACTION = 1000 };
static StartupRing_t startup_ring_wake; // Кадр начала замыкания

/* Плавные границы перехода имеют нулевую скорость. */
static unsigned StartupSmooth(unsigned elapsed, unsigned duration)
{
    unsigned t = LV_MIN(elapsed, duration) * STARTUP_FRACTION / duration;
    return t * t * (3 * STARTUP_FRACTION - 2 * t) / (STARTUP_FRACTION * STARTUP_FRACTION);
}

/* Быстрое раскрытие замедляется к завершению. */
static unsigned StartupEaseOut(unsigned elapsed, unsigned duration)
{
    unsigned t = STARTUP_FRACTION - LV_MIN(elapsed, duration) * STARTUP_FRACTION / duration;
    return STARTUP_FRACTION - t * t * t / (STARTUP_FRACTION * STARTUP_FRACTION);
}
static bool welcome_name_request; // Ожидается результат голосового ввода имени
static int64_t welcome_name_until; // Срок ожидания произнесённого имени, мс
static char welcome_name_candidate[PET_NAME_BYTES]; // Предложенное имя до подтверждения по байту UTF-8
static bool welcome_name_retry; // Предыдущая попытка не дала подходящего имени
static bool welcome_active; // Пользователь выполняет шаги знакомства
static bool welcome_restart; // Новые подключения применяются после перезапуска
static bool welcome_close_setup; // Сетевой задаче еще нужна команда закрытия
static bool welcome_open_setup; // Сетевой задаче ещё нужна команда запуска
static bool welcome_setup_seen; // Зафиксировано начало нового сеанса телефона
static int64_t welcome_setup_until; // Ожидаемый срок запуска точки, мс
static WelcomeStep_t welcome_step; // Текущий шаг знакомства
static int64_t welcome_since; // Начало текущего шага, мс
static bool welcome_wifi_ready; // Радость при первом успешном подключении
static bool welcome_spoken; // Реплика передана аудиозадаче
static bool welcome_voice_requested; // Ожидается результат принятой озвучки
static int64_t welcome_voice_request_at; // Момент принятия новой реплики, мс
static char welcome_reveal_text[256]; // Полная текущая подсказка, байты UTF-8
static unsigned welcome_visible_symbols; // Число раскрытых символов
static int64_t welcome_next_symbol; // Следующий знак при печати без голоса, мс
static bool welcome_message_requested; // Локальное сообщение передано владельцу карты
static bool welcome_message_opened; // Приветствие открыто на рабочем экране
static bool welcome_answered; // Получен реальный ответ голосового диалога
static bool welcome_transition_pending; // Выполненное действие ждёт окончания реплики
static WelcomeStep_t welcome_pending_step; // Следующее упражнение
static Page_t welcome_pending_page; // Вкладка следующего упражнения
static bool welcome_touch_done; // Серия поглаживаний или щекотка завершена
static bool welcome_contact_recognized; // Текущий контакт уже распознан в нужном упражнении
static bool welcome_contact_audible; // Звуковая реакция уже прозвучала во время жеста
static float welcome_contact_distance; // Суммарный путь подходящих движений, пиксели
static float welcome_contact_last; // Учтённый путь текущего контакта, пиксели
static unsigned welcome_tap_reactions; // Число распознанных быстрых касаний после начала смеха
static int64_t welcome_reaction_at; // Начало звукового отклика, мс
static bool welcome_play_pending; // Нажатие на воспроизведение ожидает конца реплики
static int64_t welcome_music_requested_at; // Момент отправки запроса пуска, мс
static int64_t welcome_music_audible_since; // Начало непрерывного воспроизведения, мс
static uint32_t welcome_music_finished_serial; // Номер конца очереди до упражнения
static bool welcome_pause_requested; // Пользователь нажал паузу в упражнении
static bool welcome_read_pending; // Открытие письма ожидает конца реплики
static MessageArchiveEntry_t welcome_read_entry; // Выбранное письмо
static bool welcome_resume; // Вкладка сохранённого упражнения откроется после заставки
enum { WELCOME_EXPLORE_IDLE_MS = 8000, WELCOME_REMIND_MS = 18000,
    WELCOME_RETURN_NOTICE_MS = 1500 }; // Сроки показа и повторения подсказок, мс
static bool welcome_exploring; // Пользователь открыл экран вне текущего упражнения
static bool welcome_returning; // Питомец объявляет возврат к упражнению
static int64_t welcome_remind_at; // Срок повторения задания без действий, мс
static Page_t welcome_resume_page; // Вкладка, к которой привязан сохранённый шаг
static char welcome_message_id[MESSAGE_ID_BYTES]; // ID приветствия текущего знакомства
static lv_obj_t *settings_welcome; // Повтор знакомства в дополнительных настройках

/* Владелец карты может восстановить удалённое учебное письмо под следующим ID. */
static bool WelcomeMessageResolved(void)
{
    return welcome_message_requested && !strcmp(app->audio.welcome_message_request_id, welcome_message_id);
}

static const char *WelcomeMessageActualId(void)
{
    return WelcomeMessageResolved() && app->audio.welcome_message_saved ? app->audio.welcome_message_id : welcome_message_id;
}

static void WelcomeMessageEnsure(void)
{
    if (!welcome_message_requested && app->audio.card_checked && app->audio.card)
        welcome_message_requested = Audio_WelcomeMessage(welcome_message_id);
}

static Page_t page, target;
static Page_t last_carousel_page = CLOCK; // Последняя вкладка после выхода к питомцу
enum {
    CLOCK_PUSH_DISTANCE_PX = 96, // Горизонтальное смещение до подготовки кадра, пиксели
    CLOCK_MORPH_MS = UI_MOTION_PAGE_MS, // Длительность смены часов и погоды, мс
};
static struct {
    int64_t contact_ms;  // Начало жеста, мс
    Page_t origin;       // Страница в начале жеста
    Page_t destination;  // Страница в ожидаемом направлении
    unsigned minute;     // Минута от начала года
    unsigned color;      // Цвет темы RGB565
    uint16_t flags;      // Выбранный режим часов
    int64_t weather_utc; // Время получения прогноза, с UTC
    uint32_t place;      // Версия выбранного места
    bool queued;         // Ожидается обновление экрана
    bool ready;          // Растр доступен
    bool released;       // Жест завершился в ожидаемом направлении
} clock_push;
/* Этапы настройки используют лицо, а упражнения — штатные страницы. */
static bool WelcomePractice(void)
{
    return welcome_active && (welcome_step == WELCOME_PET_TOUCH || welcome_step == WELCOME_PET_LAUGH || welcome_step == WELCOME_CLOCK ||
        welcome_step == WELCOME_CLOCK_HOLD || welcome_step == WELCOME_CLOCK_BACK ||
        welcome_step == WELCOME_MUSIC || welcome_step == WELCOME_MUSIC_PLAY ||
        welcome_step == WELCOME_MUSIC_PAUSE || welcome_step == WELCOME_MUSIC_HOLD ||
        welcome_step == WELCOME_MUSIC_BACK || welcome_step == WELCOME_SETTINGS ||
        welcome_step == WELCOME_FACE_BACK || welcome_step == WELCOME_MESSAGE ||
        welcome_step == WELCOME_MESSAGE_READ || welcome_step == WELCOME_MESSAGE_BACK ||
        welcome_step == WELCOME_CALL || welcome_step == WELCOME_TALK);
}

static Page_t WelcomeExercisePage(void);

static bool WelcomeGreeting(void)
{
    return welcome_active && !WelcomePractice() && welcome_step != WELCOME_NETWORK;
}

/* Ключ прогресса сохраняет этап, вложенный экран открывается повторно по желанию. */
static bool WelcomeNeutralVoice(WelcomeStep_t step)
{
    return step == WELCOME_START || step == WELCOME_NETWORK ||
        step == WELCOME_CITY_DONE || step == WELCOME_NAME || step == WELCOME_NAMED || step == WELCOME_GENDER;
}

static bool WelcomeVoicePending(int64_t now)
{
    return welcome_voice_requested && (app->audio.welcome_voice_busy || now - welcome_voice_request_at <= 300);
}

/* Короткий щелчок подтверждает распознанное действие в паузе речи. */
static void WelcomeAcknowledge(void)
{
    if (!app->audio.welcome_voice_playing && app->audio.mode != AUDIO_MUSIC && !app->settings.dnd)
        Audio_Command(AUDIO_CHIME, SOUND_WHEEL_TICK);
}

static void WelcomeStep(WelcomeStep_t step, Page_t destination)
{
    int64_t now = App_Now();
    bool preview = step == WELCOME_CHARACTER && (!welcome_since || step != welcome_step);
    if (welcome_active && welcome_since && step != welcome_step && !welcome_transition_pending && !welcome_touch_done &&
        welcome_step != WELCOME_MUSIC_PLAY && welcome_step != WELCOME_MUSIC_PAUSE)
        WelcomeAcknowledge();
    if (WelcomeVoicePending(now)) {
        welcome_transition_pending = true;
        welcome_pending_step = step;
        welcome_pending_page = destination;
        return;
    }
    welcome_transition_pending = false;
    welcome_touch_done = false;
    welcome_contact_recognized = welcome_contact_audible = false;
    welcome_contact_distance = welcome_contact_last = 0;
    welcome_tap_reactions = 0;
    welcome_reaction_at = 0;
    welcome_play_pending = welcome_read_pending = false;
    welcome_music_requested_at = welcome_music_audible_since = 0;
    welcome_pause_requested = false;
    if (step == WELCOME_MUSIC_PLAY)
        welcome_music_finished_serial = app->audio.music_finished_serial;
    welcome_step = step;
    welcome_exploring = false;
    welcome_returning = false;
    welcome_remind_at = now + WELCOME_REMIND_MS;
    if (WelcomeNeutralVoice(step))
        Audio_SetPetVoiceStyle(0);
    welcome_since = App_Now();
    welcome_spoken = false;
    welcome_voice_requested = false;
    welcome_reveal_text[0] = 0;
    welcome_visible_symbols = 0;
    welcome_next_symbol = 0;
    target = destination;
    Services_SaveWelcomeProgress(step, false);
    if (preview)
        App_PreviewTemperament(app);
}

/* Первый запуск и повтор используют одну последовательность экранов. */
static void StartWelcome(void)
{
    welcome_active = true;
    welcome_since = 0;
    if (app->audio.mode == AUDIO_MUSIC)
        App_Audio(app, AUDIO_MUSIC_PAUSE);
    welcome_voice_requested = false;
    welcome_restart = false;
    welcome_close_setup = welcome_open_setup = welcome_setup_seen = false;
    welcome_wifi_ready = false;
    welcome_setup_until = 0;
    welcome_message_requested = welcome_message_opened = welcome_answered = false;
    bool first = Services_WelcomePending();
    uint32_t run = first ? Services_WelcomeRun() : esp_random();
    snprintf(welcome_message_id, sizeof(welcome_message_id), "petbox-welcome-%08lx", (unsigned long)run);
    WelcomeStep_t saved = first ? Services_WelcomeProgress() : WELCOME_START;
    welcome_resume = false;
    welcome_resume_page = FACE;
    switch (saved) {
    case WELCOME_NAME: case WELCOME_GENDER: case WELCOME_CHARACTER: case WELCOME_VOICE:
    case WELCOME_PALETTE: case WELCOME_SERVICES: case WELCOME_REMOTE: case WELCOME_INTRO:
    case WELCOME_NAMED: case WELCOME_REMOTE_DONE: case WELCOME_PALETTE_DONE: case WELCOME_CITY_DONE:
    case WELCOME_DONE: case WELCOME_PET_TOUCH: case WELCOME_PET_LAUGH: case WELCOME_CLOCK: case WELCOME_MESSAGE:
    case WELCOME_CALL: break;
    case WELCOME_CITY: saved = WELCOME_CITY_DONE; break;
    case WELCOME_CLOCK_BACK: saved = WELCOME_CLOCK_HOLD; /* Возврат к упражнению удержания. */
        /* fall through */
    case WELCOME_CLOCK_HOLD: case WELCOME_MUSIC:
        welcome_resume_page = CLOCK; break;
    case WELCOME_MUSIC_PAUSE: saved = WELCOME_MUSIC_PLAY; /* Музыка после загрузки на паузе. */
        /* fall through */
    case WELCOME_MUSIC_PLAY: case WELCOME_MUSIC_HOLD: case WELCOME_SETTINGS:
        welcome_resume_page = PLAYER; break;
    case WELCOME_MUSIC_BACK: saved = WELCOME_MUSIC_HOLD; welcome_resume_page = PLAYER; break;
    case WELCOME_FACE_BACK: welcome_resume_page = SETTINGS_HOME; break;
    case WELCOME_MESSAGE_READ: welcome_resume_page = MESSAGE_HISTORY; break;
    case WELCOME_MESSAGE_BACK: case WELCOME_TALK: saved = WELCOME_CALL; break;
    default: saved = WELCOME_START; break;
    }
    welcome_resume = welcome_resume_page != FACE;
    WelcomeStep(saved, FACE);
    Audio_SetPetVoiceStyle(WelcomeNeutralVoice(saved) ? 0 : app->settings.pet_male ? -1 : 1);
    Face_Greeting(true);
}

/* Команда запускает временную сеть, а повтор доступен после отказа. */
static void StartWelcomeSetup(void)
{
    welcome_setup_seen = false;
    welcome_wifi_ready = false;
    welcome_open_setup = true;
    welcome_setup_until = App_Now() + 5000;
}

/* Настройки сети закрываются перед первым голосовым запросом. */
static void OfferWelcomePet(void)
{
    welcome_restart |= SetupPortal_RestartNeeded();
    welcome_close_setup = true;
    WelcomeScreen_CloseQr();
    WeatherStatus_t weather;
    Weather_Status(&weather);
    if (weather.configured)
        App_ClockZone(app, Setting_ClockZone(&app->settings), true, true);
    WelcomeStep(WELCOME_CITY_DONE, FACE);
    if (welcome_restart) {
        Services_SaveWelcomeProgress(WELCOME_CITY_DONE, true);
        welcome_restart = false;
    }
}

/* Возврат по линейным шагам сохраняет выбранные значения и штатные вложенные экраны. */
static void WelcomeBackLinear(void)
{
    switch (welcome_step) {
    case WELCOME_NETWORK:
        WelcomeScreen_CloseQr();
        welcome_open_setup = false;
        welcome_close_setup = true;
        WelcomeStep(WELCOME_START, FACE);
        break;
    case WELCOME_CITY_DONE:
        WelcomeStep(WELCOME_NETWORK, WELCOME_PAGE);
        StartWelcomeSetup();
        break;
    case WELCOME_NAME:
        if (welcome_name_request)
            App_CancelSpeech(app);
        welcome_name_request = 0;
        welcome_name_candidate[0] = 0;
        welcome_name_retry = false;
        WelcomeStep(WELCOME_CITY_DONE, FACE);
        break;
    case WELCOME_NAMED: WelcomeStep(WELCOME_NAME, FACE); break;
    case WELCOME_GENDER: WelcomeStep(WELCOME_NAMED, FACE); break;
    case WELCOME_CHARACTER: WelcomeStep(WELCOME_GENDER, FACE); break;
    case WELCOME_VOICE: WelcomeStep(WELCOME_CHARACTER, FACE); break;
    case WELCOME_PALETTE: WelcomeStep(WELCOME_VOICE, FACE); break;
    case WELCOME_PALETTE_DONE: WelcomeStep(WELCOME_PALETTE, FACE); break;
    case WELCOME_SERVICES: WelcomeStep(WELCOME_PALETTE_DONE, FACE); break;
    case WELCOME_REMOTE: WelcomeStep(WELCOME_SERVICES, FACE); break;
    case WELCOME_REMOTE_DONE: WelcomeStep(WELCOME_REMOTE, FACE); break;
    case WELCOME_INTRO:
        WelcomeStep(RemoteSettings_PairStatus(NULL) == REMOTE_PAIR_BOUND ? WELCOME_REMOTE_DONE : WELCOME_REMOTE, FACE);
        break;
    default: break;
    }
}

static void OfferWelcomeServices(void)
{
    WelcomeStep(WELCOME_SERVICES, FACE);
}

/* Завершение выбора сервисов возвращает питомца. */
static void PracticeWelcome(void)
{
    if (welcome_active && welcome_step == WELCOME_SERVICES && target == MUSIC_LOGIN_PAGE &&
        !screen_loading && !touch.skip_click)
        WelcomeStep(WELCOME_REMOTE, FACE);
}

static void FinishWelcome(void)
{
    Audio_WelcomeCancel();
    Services_FinishWelcome(welcome_restart);
    Audio_SetPetVoiceStyle(app->settings.pet_male ? -1 : 1);
    welcome_active = false;
    target = FACE;
    WelcomeScreen_ShowGreeting(false);
    WelcomeScreen_Practice(NULL, NULL, 0, NULL);
}

/* Завершение знакомства с удалённым доступом ведёт к практике. */
static void ContinueWelcomeRemote(void)
{
    if (welcome_active && welcome_step == WELCOME_REMOTE && target == REMOTE_ACCESS_PAGE &&
        !screen_loading && !touch.skip_click)
        WelcomeStep(WELCOME_INTRO, FACE);
}

/* Кнопка завершает текущий шаг или запускает штатный редактор. */
static void ChooseWelcome(WelcomeAction_t action)
{
    if (!welcome_active || screen_loading || touch.skip_click || target != page)
        return;
    if (WelcomePractice()) {
        if (action == WELCOME_SKIP) {
            if (welcome_exploring) {
                target = WelcomeExercisePage();
                return;
            }
            // «Далее» доступна при недоступности конкретной возможности.
            switch (welcome_step) {
            case WELCOME_MUSIC_PLAY: WelcomeStep(WELCOME_SETTINGS, PLAYER); break;
            case WELCOME_MESSAGE: case WELCOME_MESSAGE_READ: WelcomeStep(WELCOME_CALL, FACE); break;
            case WELCOME_CALL: WelcomeStep(WELCOME_DONE, FACE); break;
            default: break;
            }
        }
        return;
    }
    switch (welcome_step) {
    case WELCOME_START:
        if (action == WELCOME_OPEN) {
            WelcomeStep(WELCOME_NETWORK, WELCOME_PAGE);
            StartWelcomeSetup();
        }
        break;
    case WELCOME_NETWORK:
        if (action == WELCOME_OPEN) {
            NetworkSetupInfo_t info;
            if (Network_SetupInfo(&info) && !info.usb)
                WelcomeScreen_WifiQr(&info);
            else
                StartWelcomeSetup();
        }
        break;
    case WELCOME_CITY_DONE:
        WelcomeStep(WELCOME_NAME, FACE);
        break;
    case WELCOME_NAME:
        if (action == WELCOME_NEXT) {
            if (welcome_name_request)
                App_CancelSpeech(app);
            welcome_name_request = 0;
            welcome_name_candidate[0] = 0;
            target = PET_NAME_PAGE;
        } else if (action == WELCOME_OPEN && welcome_name_candidate[0]) {
            if (App_SetPetName(app, welcome_name_candidate, NULL)) {
                welcome_name_candidate[0] = 0;
                welcome_name_retry = false;
                WelcomeStep(WELCOME_NAMED, FACE);
                App_Contact(app, PET_HAPPY, SOUND_JOY);
            }
        } else {
            welcome_name_candidate[0] = 0;
            welcome_name_request = App_BeginNameInput(app);
            welcome_name_until = App_Now() + 40000;
            welcome_name_retry = !welcome_name_request;
        }
        break;
    case WELCOME_NAMED:
        WelcomeStep(WELCOME_GENDER, FACE);
        break;
    case WELCOME_GENDER:
        if (action == WELCOME_OPEN)
            App_SetPetMale(app, !app->settings.pet_male);
        else if (action == WELCOME_NEXT) {
            Audio_SetPetVoiceStyle(app->settings.pet_male ? -1 : 1);
            WelcomeStep(WELCOME_CHARACTER, FACE);
        } else
            WelcomeBackLinear();
        break;
    case WELCOME_CHARACTER:
        if (action == WELCOME_OPEN) {
            unsigned current = Setting_Value(&app->settings, SET_TEMPERAMENT);
            App_Adjust(app, SET_TEMPERAMENT, current + 1 == TEMPERAMENT_COUNT ? -(int)current : 1);
            App_PreviewTemperament(app);
        } else if (action == WELCOME_NEXT) {
            WelcomeStep(WELCOME_VOICE, FACE);
            App_Contact(app, PET_SURPRISED, SOUND_NONE);
        } else
            WelcomeBackLinear();
        break;
    case WELCOME_VOICE:
        if (action == WELCOME_OPEN) {
            welcome_spoken = false;
            welcome_voice_requested = false;
            welcome_reveal_text[0] = 0;
            welcome_visible_symbols = 0;
            welcome_next_symbol = 0;
            welcome_since = App_Now();
        } else
            WelcomeStep(WELCOME_PALETTE, FACE);
        break;
    case WELCOME_PALETTE:
        if (action == WELCOME_OPEN)
            target = PALETTE;
        break;
    case WELCOME_PALETTE_DONE:
        OfferWelcomeServices();
        break;
    case WELCOME_SERVICES:
        if (action == WELCOME_OPEN)
            target = MUSIC_LOGIN_PAGE;
        break;
    case WELCOME_REMOTE:
        if (action == WELCOME_OPEN)
            target = REMOTE_ACCESS_PAGE;
        else if (page == REMOTE_ACCESS_PAGE)
            WelcomeStep(WELCOME_INTRO, FACE);
        break;
    case WELCOME_REMOTE_DONE:
        WelcomeStep(WELCOME_INTRO, FACE);
        break;
    case WELCOME_INTRO:
        WelcomeStep(WELCOME_PET_TOUCH, FACE);
        break;
    case WELCOME_DONE:
        FinishWelcome();
        break;
    default: break;
    }
}
LV_FONT_DECLARE(petbox_ui_font);
LV_FONT_DECLARE(petbox_ui_title_font);
LV_FONT_DECLARE(petbox_ui_number_font);
LV_FONT_DECLARE(lv_font_montserrat_20);
LV_FONT_DECLARE(lv_font_montserrat_38);

#include "carousel_digits.h"
#include "media_layout.h"
#include "carousel_art.inc"
#include "player_source_art.inc"

static Page_t prefs_owner = CLOCK;
static Label_t prefs_title, prefs_primary, prefs_second, prefs_value;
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
static bool clock_weather_target; // Вид прогноза на экране и цель перехода
static Page_t timer_return = CLOCK; // Экран под уведомлением таймера
static Page_t speech_return = RECORDER; // Экран, с которого открыли запись
static bool speech_from_compose_menu; // Запись начата из выбора сообщения
static bool restore_compose_menu; // Отмена записи возвращает к выбору
static bool page_back_swipe; // Обратный сдвиг по жесту текущего экрана
static bool wake_speech; // Открытый голосовой разговор с главного экрана
static int64_t wake_next_ms; // Момент повторного захвата или возврата, мс
static int64_t wake_reconnect_until_ms; // Крайний срок ожидания сети в разговоре, мс
static bool sleep_clock_visible; // Часы замещают мимику после засыпания
static int64_t sleep_clock_at_ms; // Момент смены экрана после приглушения, мс
static bool sleep_face_return; // Касание во сне возвращает лицо без анимации меню
enum { SLEEP_FACE_MS = 45000 }; // Лицо перед появлением часов, мс
enum { WAKE_DEFER_MS = 900 }; // Запас на окончание перехода или короткой реакции, мс

bool Ui_FaceVisible(void)
{
    return page == FACE && target == FACE && !screen_loading && !startup_panel &&
        (!firmware_panel || lv_obj_has_flag(firmware_panel, LV_OBJ_FLAG_HIDDEN));
}

bool Ui_SleepClockDimming(void)
{
    return sleep_clock_at_ms != 0 && (!firmware_panel || lv_obj_has_flag(firmware_panel, LV_OBJ_FLAG_HIDDEN));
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
static lv_obj_t *date_wheels[DATE_FIELDS]; // День, месяц, год, часы, минуты
static lv_obj_t *date_panel, *zone_panel;
static bool editor_show_zone;
static struct tm editor;
static int editor_zone;        // Смещение UTC в четвертях часа
static bool editor_auto, editor_by_city, editor_time_changed;
static lv_obj_t *clock_auto_button, *clock_city_button, *clock_manual_button, *clock_minus, *clock_plus;
static int64_t next_frame;
static PetMood_t drawn_mood; // Последняя отрисованная эмоция на лице
static Label_t replay_action, device_version;
static lv_obj_t *recorder_speech;
static lv_obj_t *recorder_archive;
static bool device_expanded;
static bool device_has_personal;
static TransportButton_t timer_control, timer_stop, player_control, record_control, replay_control;
static lv_obj_t *timer_reset;

static enum { TIMER_COUNTDOWN, TIMER_STOPWATCH, TIMER_MODE_COUNT } timer_view;
static lv_obj_t *timer_tabs[2], *timer_rolls[2], *timer_ring, *timer_separator, *timer_band;
static lv_obj_t *timer_units[2];
static lv_obj_t *memory_names[MEMORY_COUNT]; // Подпись пула по MemoryKind_t
static lv_obj_t *device_details, *device_backup, *device_personal;
static lv_obj_t *player_repeat_one;
static Label_t player_elapsed, player_duration;
enum { PLAYER_SEEK_IDLE_MS = 1000, PLAYER_SEEK_CONFIRM_MS = 2000,
    PLAYER_SEEK_CUE_WIDTH = 70, PLAYER_SEEK_STEP_S = 10 };
static lv_obj_t *player_seek_cue; // Сторона и накопленный шаг перемотки
static lv_obj_t *player_seek_previous_cue; // Предыдущее число на время перехода
static struct {
    int seconds; // Суммарная перемотка, с
    int64_t until_ms; // Срок завершения серии касаний, мс
    int64_t apply_until_ms; // Срок ожидания снимка отправленной перемотки, мс
    unsigned position_s; // Позиция отправленной перемотки, с
    bool applying; // Шкала показывает позицию до подтверждения аудиозадачей
    MusicOrigin_t origin; // Источник трека на первом касании серии
    unsigned number; // Номер композиции в локальном списке
    uint64_t cover; // Версия обложки выбранного трека
    char title[AUDIO_TRACK_TITLE_BYTES]; // Название исходного трека по байтам UTF-8
} player_seek;
static void PlayerSeekCancel(void);
static uint64_t player_backdrop_revision;
static bool player_backdrop_enabled; // Белые элементы сохраняются при загрузке обложки
static uint32_t player_backdrop_theme;
static TransportButton_t player_previous, player_next, player_shuffle, player_repeat;
static lv_obj_t *player_list;
static lv_obj_t *player_list_text; // Подпись входа в медиатеку
static lv_obj_t *clock_timer_button;
static lv_obj_t *clock_panels[2], *clock_digits[5], *timer_digits[5]; // Панели и знаки по позиции
static lv_obj_t *clock_weather_icons[2], *clock_morph_icon, *clock_morph_digits[5];
static Label_t clock_weather_values[2], clock_small_time, clock_morph_temp;
static int64_t clock_morph_started;
static int design_weather_code = -1, design_weather_morph_scale;
static lv_obj_t *timer_primary_icon, *timer_secondary_icon, *timer_badge, *timer_tab_track;
static lv_obj_t *player_action_icon;
static lv_obj_t *player_loading;
static lv_obj_t *settings_switch[2];
static Label_t pet_character_value, pet_sleep_value, pet_gender_value;
static lv_obj_t *clock_intervals[2]; // 0: clock, 1: weather
static lv_obj_t *clock_options_preview, *clock_options_mode, *clock_new_location;
static Label_t clock_preview_value, clock_preview_temp, clock_mode_value, clock_interval_value;
static lv_obj_t *clock_option_rows[3];
static Label_t clock_city, clock_condition, clock_apparent;
static lv_obj_t *sound_slider, *light_slider, *music_slider;
static bool light_drag; // Ползунок яркости показывает предварительное значение
static lv_obj_t *volume_drag; // Регулятор, который уже изменил громкость в текущем жесте
static Label_t player_source_value; // Название текущего сервиса
static lv_obj_t *player_source_icon; // Знак сервиса перед названием
static lv_obj_t *player_backdrop_switch; // Переключатель фона из обложки
static Label_t sound_value, light_value, music_value, connection_state, connection_name;


enum { PLAYER_COVER_WIDTH = 132 }; // Ширина обложки после масштабирования, пиксели
static lv_obj_t *player_progress; // Шкала показывает положение при известной длительности
static lv_obj_t *player_error_shade; // Затемнение и сообщение поверх плеера
static lv_obj_t *player_note, *player_cover; // Заглушка и обложка текущего трека
static lv_img_dsc_t player_cover_image; // Дескриптор и буфер принадлежат графическому потоку
static lv_img_dsc_t player_cover_raster; // Масштабированные цвет и прозрачность в PSRAM
static uint64_t player_cover_revision; // Номер загруженной в буфер обложки

static Label_t face_track, face_artist; // Название и исполнитель трека во время танца
typedef struct {
    unsigned total; // Число позиций
    uint32_t opened; // Момент получения первой страницы, мс
    char titles[HOSTED_MUSIC_TRACK_LIMIT][AUDIO_TRACK_TITLE_BYTES]; // Подпись по номеру строки минус один
} TrackCache_t;

static TrackCache_t *track_cache; // Избранное, плейлисты, открытый плейлист
static TrackCache_t *track_current;
static AudioMusicCatalog_t *local_tracks;
static MusicOrigin_t track_origin;
static unsigned track_playlist, track_cached_playlist, track_catalog_row;
static unsigned track_visible_first, track_visible_last;
static unsigned track_request_first, track_selected;
static uint32_t track_request_id, track_request_at;
static bool track_scroll_pending;
static const char *track_error;
static int64_t player_activity_ms; // Последний контакт с плеером или библиотекой
static Label_t free_memory[MEMORY_COUNT]; // Свободные КБ по MemoryKind_t

static bool IsUtility(Page_t id)
{
    return id == CLOCK || id == PLAYER || id == SETTINGS_HOME;
}

static lv_obj_t *PageScreen(Page_t id)
{
    return pages[id].screen ? pages[id].screen : pages[id].root;
}

/* При отказе захвата LVGL двигает те же две страницы с той же кривой. */
static void LoadPageAnimated(lv_obj_t *incoming, lv_scr_load_anim_t transition)
{
    lv_obj_t *outgoing = lv_scr_act();
    lv_scr_load_anim(incoming, transition, UI_MOTION_PAGE_MS, 0, false);
    lv_anim_t *animation = lv_anim_get(incoming, NULL);
    if (animation)
        lv_anim_set_path_cb(animation, lv_anim_path_ease_in_out);
    animation = lv_anim_get(outgoing, NULL);
    if (animation)
        lv_anim_set_path_cb(animation, lv_anim_path_ease_in_out);
}

static DisplayPushDirection_t PushDirection(lv_scr_load_anim_t transition)
{
    switch (transition) {
    case LV_SCR_LOAD_ANIM_MOVE_RIGHT: return DISPLAY_PUSH_RIGHT;
    case LV_SCR_LOAD_ANIM_MOVE_TOP: return DISPLAY_PUSH_UP;
    case LV_SCR_LOAD_ANIM_MOVE_BOTTOM: return DISPLAY_PUSH_DOWN;
    default: return DISPLAY_PUSH_LEFT;
    }
}

/* Кольцевой порядок дает доступ к настройкам и системе также от часов вниз */
static Page_t NextUtility(Page_t id, int step)
{
    static const Page_t order[] = { CLOCK, PLAYER, SETTINGS_HOME };
    unsigned index = id == CLOCK ? 0u : id == PLAYER ? 1u : 2u;
    return order[(index + (step > 0 ? 1u : 2u)) % 3u];
}

/* Число дней в колесе следует за выбранным месяцем и годом. */
static void SetDateDays(void)
{
    int days = Board_MonthDays(editor.tm_year + 1900, editor.tm_mon + 1);
    editor.tm_mday = LV_MIN(editor.tm_mday, days);
    if (lv_roller_get_option_cnt(date_wheels[DATE_DAY]) != days)
        ValueWheel_SetRange(date_wheels[DATE_DAY], 1, days, false);
    lv_roller_set_selected(date_wheels[DATE_DAY], editor.tm_mday - 1, LV_ANIM_OFF);
}

/* Выбранная строка меняет черновик до общего применения настроек. */
static void DateWheelChanged(lv_event_t *event)
{
    DateField_t field = (DateField_t)(uintptr_t)lv_event_get_user_data(event);
    unsigned value = lv_roller_get_selected(date_wheels[field]);
    editor_time_changed = true;
    switch (field) {
    case DATE_DAY: editor.tm_mday = value + 1; break;
    case DATE_MONTH: editor.tm_mon = value; SetDateDays(); break;
    case DATE_YEAR: editor.tm_year = 100 + value; SetDateDays(); break;
    case DATE_HOUR: editor.tm_hour = value; break;
    case DATE_MINUTE: editor.tm_min = value; break;
    default: break;
    }
}

static void RefreshUtilityPrefs(void);
static void Visible(lv_obj_t *object, bool visible);

/* Кнопка меняет положение общей шкалы на один шаг. */
static void AdjustVolumeLevel(int step)
{
    int current = Setting_Value(&app->settings, SET_VOLUME);
    int level = (int)Setting_VolumeLevel(current);
    int next = LV_CLAMP(0, level + step, VOLUME_LEVEL_MAX);
    if (level != next)
        App_Adjust(app, SET_VOLUME, next * VOLUME_LEVEL_STEP - current);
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
        else if (action == REPLAY_WELCOME && !app->alarms.ringing) {
            StartWelcome();
        }
        return;
    }
    uint16_t *flags = &app->settings.utility_flags;
    if (prefs_owner == PLAYER) {
        if (action == LESS || action == MORE)
            AdjustVolumeLevel(action == LESS ? -1 : 1);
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
        else if (*flags & UTILITY_CLOCK_SLIDESHOW) {
            int index = (*flags & UTILITY_CLOCK_PERIOD_MASK) >> UTILITY_CLOCK_PERIOD_SHIFT;
            int last = sizeof(clock_period_seconds) / sizeof(*clock_period_seconds) - 1;
            index = action == MORE ? LV_MIN(index + 1, last) : LV_MAX(index - 1, 0);
            *flags = (*flags & ~UTILITY_CLOCK_PERIOD_MASK) | (index << UTILITY_CLOCK_PERIOD_SHIFT);
        }
        Services_Save(&app->settings);
    }
    else if (prefs_owner == TIMER && action == ACTION) {
        unsigned mode = timer_view == TIMER_STOPWATCH ? TIMER_COUNTDOWN : TIMER_STOPWATCH;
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

static bool AlarmClickAllowed(void)
{
    return !screen_loading && target == ALARMS && !touch.shifted && !touch.skip_click && !touch.blocked;
}

static void CloseClockEditor(void)
{
    target = page == EDITOR ? SETTINGS_DEVICE : CLOCK;
}

/* Ручное смещение UTC меняется при коротком касании и удержании. */
static void DateStep(lv_event_t *event)
{
    if (page == EDITOR && target == page && editor_show_zone && !editor_by_city &&
        !screen_loading && !touch.skip_click && !touch.blocked) {
        Action_t action = (Action_t)(intptr_t)lv_event_get_user_data(event);
        editor_zone = LV_CLAMP(-CLOCK_ZONE_ZERO, editor_zone + (action == LESS ? -1 : 1),
            CLOCK_ZONE_MAX - CLOCK_ZONE_ZERO);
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

/* После уведомления запись снова доступна на том же экране. */
static void CloseTimer(void)
{
    if (app->finished)
        App_TimerReset(app);
    target = timer_return;
    timer_return = CLOCK;
}

/* Навигация откладывается до выхода из обработчика LVGL */
static void Click(lv_event_t *event)
{
    if (screen_loading || touch.skip_click || target != page)
        return;
    Action_t action = (Action_t)(intptr_t)lv_event_get_user_data(event);
    if (action == REPLAY_WELCOME && page == SETTINGS_DEVICE && !app->alarms.ringing) {
        StartWelcome();
        return;
    }
    if (page == UTILITY_PREFS) {
        ChangeUtilityPrefs(action);
        return;
    }
    if (action >= OPEN_TIMER && action <= OPEN_GENDER) {
        switch (action) {
        case OPEN_TIMER:
            timer_return = CLOCK;
            target = TIMER;
            break;
        case OPEN_COUNTDOWN: timer_view = TIMER_COUNTDOWN; break;
        case OPEN_STOPWATCH: timer_view = TIMER_STOPWATCH; break;
        case OPEN_PET: target = SETTINGS_PET; break;
        case OPEN_SOUND: target = SETTINGS_SOUND; break;
        case OPEN_CONNECTION: target = CONNECTIONS; break;
        case OPEN_DEVICE: target = SETTINGS_DEVICE; break;
        case OPEN_DND: App_Adjust(app, SET_DND, app->settings.dnd ? -1 : 1); break;
        case OPEN_SOUNDS: App_Adjust(app, SET_SOUNDS, Setting_Value(&app->settings, SET_SOUNDS) ? -1 : 1); break;
        case OPEN_SLEEP: {
            unsigned current = Setting_Value(&app->settings, SET_SLEEP);
            unsigned next = current == 0 ? 5 : current < 15 ? 15 : current < 30 ? 30 : 0;
            App_Adjust(app, SET_SLEEP, (int)next - (int)current);
            next_frame = 0;
            break;
        }
        case OPEN_GENDER:
            App_SetPetMale(app, !app->settings.pet_male);
            next_frame = 0;
            break;
        case OPEN_CHARACTER: {
            unsigned current = Setting_Value(&app->settings, SET_TEMPERAMENT);
            App_Adjust(app, SET_TEMPERAMENT, current + 1 == TEMPERAMENT_COUNT ? -(int)current : 1);
            next_frame = 0;
            break;
        }
        default: break;
        }
        if (action == OPEN_COUNTDOWN || action == OPEN_STOPWATCH) {
            app->settings.utility_flags = (app->settings.utility_flags & ~UTILITY_TIMER_MODE_MASK) |
                (timer_view << UTILITY_TIMER_MODE_SHIFT);
            Services_Save(&app->settings);
        }
        return;
    }
    if (page == CLOCK_INTERVAL_PAGE && action == ACTION) {
        bool changed = false;
        for (unsigned index = 0; index < 2; ++index)
            changed |= Settings_SetClockInterval(&app->settings, index != 0,
                CLOCK_INTERVAL_MIN + lv_roller_get_selected(clock_intervals[index]));
        if (changed)
            Services_Save(&app->settings);
        target = CLOCK_PREFS_PAGE;
        return;
    }
    if (page == CLOCK_PREFS_PAGE || page == CLOCK_MODE_PAGE) {
        uint16_t *flags = &app->settings.utility_flags;
        if (action == OPEN_CLOCK_MODES) {
            target = CLOCK_MODE_PAGE;
            return;
        }
        if (action == CLOCK_WEATHER_LOCATION) {
            target = WEATHER_PAGE;
            return;
        }
        if (action >= SELECT_CLOCK_TIME && action <= SELECT_CLOCK_ALTERNATE) {
            *flags &= ~(UTILITY_CLOCK_WEATHER_FOCUS | UTILITY_CLOCK_SLIDESHOW | UTILITY_CLOCK_NO_WEATHER);
            if (action == SELECT_CLOCK_WEATHER)
                *flags |= UTILITY_CLOCK_WEATHER_FOCUS;
            if (action == SELECT_CLOCK_ALTERNATE)
                *flags |= UTILITY_CLOCK_SLIDESHOW;
            target = CLOCK_PREFS_PAGE;
        } else if (action == MORE) {
            target = CLOCK_INTERVAL_PAGE;
            return;
        } else
            return;
        Services_Save(&app->settings);
        next_frame = 0;
        return;
    }
    if (action == OPEN_UTILITY_PREFS) {
        prefs_owner = page;
        target = page == PLAYER ? PLAYER_SOUND : page == CLOCK ? CLOCK_PREFS_PAGE : UTILITY_PREFS;
        return;
    }
    if (action == GO_MUSIC_LOGIN || action == GO_REMOTE_ACCESS) {
        target = action == GO_MUSIC_LOGIN ? MUSIC_LOGIN_PAGE : REMOTE_ACCESS_PAGE;
        return;
    }
    static const Page_t destination[] = { SETTINGS_HOME, EDITOR, PALETTE, SOUND_LOCATOR, PACE_METER, ALARMS, NETWORK_PAGE,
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
    if (page == PLAYER_SOUND) {
        if (action == CYCLE_PLAYER_SOURCE)
            App_SelectMusicOrigin(app, (MusicOrigin_t)((app->settings.music_origin + 1) % MUSIC_ORIGIN_COUNT));
        else if (action == TOGGLE_PLAYER_BACKDROP) {
            app->settings.utility_flags ^= UTILITY_PLAYER_PLAIN;
            Services_Save(&app->settings);
        }
        next_frame = 0;
        return;
    }
    int step = action == LESS ? -1 : 1;
    if (page == TIMER) {
        if (app->finished && action == SECONDARY)
            CloseTimer();
        else if (timer_view == TIMER_STOPWATCH) {
            if (action == ACTION)
                Stopwatch_Toggle(&app->stopwatch, App_Now());
            else if (action == SECONDARY)
                Stopwatch_Reset(&app->stopwatch);
        }
        else if (action == ACTION)
            App_TimerToggle(app);
        else if (action == SECONDARY)
            App_TimerReset(app);
    }
    else if (page == PLAYER) {
        /* Плеер ждёт упражнения воспроизведения, пока питомец объясняет настройки. */
        if (welcome_active && welcome_step != WELCOME_MUSIC_PLAY && welcome_step != WELCOME_MUSIC_PAUSE &&
            (action == ACTION || action == NEXT || action == PREVIOUS))
            return;
        if (action == ACTION) {
            if (welcome_active && welcome_step == WELCOME_MUSIC_PLAY) {
                int64_t now = App_Now();
                if (app->audio.mode == AUDIO_MUSIC || app->audio.music_buffering || welcome_play_pending)
                    return;
                WelcomeAcknowledge();
                welcome_music_requested_at = now;
                if (!welcome_spoken || WelcomeVoicePending(now))
                    welcome_play_pending = true;
                else
                    App_Audio(app, AUDIO_MUSIC_PLAY);
            } else if (welcome_active && welcome_step == WELCOME_MUSIC_PAUSE) {
                if (app->audio.mode != AUDIO_MUSIC && !app->audio.music_buffering)
                    return;
                welcome_pause_requested = true;
                WelcomeAcknowledge();
                App_Audio(app, AUDIO_MUSIC_PAUSE);
            } else
                App_Audio(app, app->audio.mode == AUDIO_MUSIC ? AUDIO_MUSIC_PAUSE : AUDIO_MUSIC_PLAY);
        }
        else if (action == NEXT || action == PREVIOUS) {
            PlayerSeekCancel();
            App_Audio(app, action == NEXT ? AUDIO_NEXT : AUDIO_PREVIOUS);
        }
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
        else if (advanced && (action == PREVIOUS || action == NEXT)) {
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
            if (setting_field == SET_VOLUME)
                AdjustVolumeLevel(step);
            else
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
            editor_show_zone = !editor_show_zone;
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
    lv_obj_add_event_cb(lv_obj_get_parent(label), Click, LV_EVENT_CLICKED, (void *)(intptr_t)action);
    return label;
}

/* LVGL пропускает опрос при анимации. Снимок сенсора учитывает палец на стыке экранов */
static void FaceTransitionBackgroundReset(void);
static void FinishPageLeave(void);

/* Переход учитывает еще не отпущенный контакт. */
static bool TouchDownAtTransition(void)
{
#ifdef PETBOX_AUDIO_DIAG
    if (Display_ProbeTouchDown())
        return true;
#endif
    int x, y;
    return Services_Touch(&x, &y, NULL);
}

static void ScreenLoaded(lv_event_t *event)
{
    if (lv_event_get_target(event) != PageScreen(page))
        return;
    FaceTransitionBackgroundReset();
    FinishPageLeave();
    Gesture_Reset(&touch, TouchDownAtTransition());
    screen_loading = false;
#ifdef PETBOX_AUDIO_DIAG
    Performance_ProbeMotion(false);
#endif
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

static bool TrackInput(void)
{
    return !screen_loading && !touch.shifted && !touch.skip_click && target == TRACKS_PAGE;
}

/* Кэш отдаёт только уже загруженные подписи. */
static const char *TrackTitle(unsigned number)
{
    if (!number)
        return NULL;
    if (track_origin == MUSIC_ORIGIN_LOCAL)
        return local_tracks && number <= local_tracks->count ? local_tracks->titles[number - 1] : NULL;
    return track_current && number <= track_current->total && track_current->titles[number - 1][0] ?
        track_current->titles[number - 1] : NULL;
}

static void TrackWindow(unsigned first, unsigned last)
{
    if (first) {
        track_visible_first = first;
        track_visible_last = last;
    }
}

static void RetryTrackList(void)
{
    if (!TrackInput())
        return;
    track_error = NULL;
    track_request_first = 0;
    track_request_id = 0;
    TracksScreen_Status("Загрузка");
}

static void ShowTrackView(TracksView_t view, unsigned playlist, unsigned first, const char *name, bool animate)
{
    unsigned bank = view == TRACKS_SAVED ? 0u : view == TRACKS_PLAYLISTS ? 1u : 2u;
    track_current = view == TRACKS_LOCAL || !track_cache ? NULL : &track_cache[bank];
    if (track_current && ((track_current->opened && lv_tick_elaps(track_current->opened) >= 60000) ||
        (view == TRACKS_PLAYLIST && playlist != track_cached_playlist)))
        memset(track_current, 0, sizeof(*track_current));
    if (view == TRACKS_PLAYLIST)
        track_cached_playlist = playlist;
    track_playlist = playlist;
    track_visible_first = first;
    track_visible_last = first + AUDIO_TRACK_PAGE_SIZE;
    track_scroll_pending = first > 1;
    track_request_first = 0;
    track_request_id = 0;
    track_selected = 0;
    track_error = NULL;
    TracksScreen_View(view, name, animate);
    TracksScreen_Show(0, 0, TrackTitle);
    TracksScreen_Status("Загрузка");
}

static void OpenTracks(void)
{
    MusicOrigin_t origin = app->audio.music_origin;
    if (origin != track_origin && track_cache)
        memset(track_cache, 0, 3 * sizeof(*track_cache));
    track_origin = origin;
    if (origin == MUSIC_ORIGIN_LOCAL && !local_tracks)
        local_tracks = heap_caps_calloc(1, sizeof(*local_tracks), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (origin != MUSIC_ORIGIN_LOCAL && !track_cache)
        track_cache = heap_caps_calloc(3, sizeof(*track_cache), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    track_catalog_row = 1;
    unsigned first = origin == MUSIC_ORIGIN_LOCAL && app->audio.track_number ? app->audio.track_number : 1;
    ShowTrackView(origin == MUSIC_ORIGIN_LOCAL ? TRACKS_LOCAL : TRACKS_SAVED, 0, first, "", false);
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
        ShowTrackView(TRACKS_PLAYLISTS, HOSTED_MUSIC_PLAYLISTS, track_catalog_row, "", true);
    else
        target = PLAYER;
}

static void ChooseTrack(unsigned number)
{
    const char *title = TrackTitle(number);
    if (!TrackInput() || !title)
        return;
    if (track_playlist == HOSTED_MUSIC_PLAYLISTS) {
        char name[AUDIO_TRACK_TITLE_BYTES];
        strlcpy(name, title, sizeof(name));
        track_catalog_row = track_visible_first;
        ShowTrackView(TRACKS_PLAYLIST, number, 1, name, true);
    } else if (track_origin == MUSIC_ORIGIN_LOCAL ? App_SelectTrack(app, number) :
        Audio_PlayHostedTrack(track_origin, number, track_playlist))
        target = PLAYER;
}

static void ToggleSpeechCapture(void)
{
    if (!screen_loading && !touch.skip_click && target == SPEECH_PAGE) {
        SpeechStatus_t status = App_SpeechStatus(app);
        if (app->message_composing && (status == SPEECH_STATUS_ACTIVE || status == SPEECH_STATUS_WAITING))
            App_Audio(app, AUDIO_SPEECH_FINISH);
        else if (app->audio.speech_reply || (wake_speech &&
                (status == SPEECH_STATUS_ACTIVE || status == SPEECH_STATUS_WAITING || status == SPEECH_STATUS_SENDING)))
            target = speech_return;
        else
            App_ToggleSpeech(app);
    }
}

static void ToggleSpeechReplay(void)
{
    if (!screen_loading && !touch.skip_click && target == SPEECH_PAGE)
        App_Audio(app, AUDIO_SPEECH_REPLAY);
}

static void SendSpeechClip(void)
{
    if (!screen_loading && !touch.skip_click && target == SPEECH_PAGE) {
        if (speech_from_compose_menu && App_CanSendSpeech(app))
            speech_from_compose_menu = false;
        App_SendSpeech(app);
    }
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
    target = MESSAGE_HISTORY;
}

static void StopFaceMessage(void)
{
    if (MessageControlsActive())
        App_MessageStop(app);
}

static void NewHistoryMessage(void)
{
    if (target == MESSAGE_HISTORY && !screen_loading && App_MessageCompose(app, false)) {
        speech_return = MESSAGE_HISTORY;
        speech_from_compose_menu = true;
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
    if (target == MESSAGE_HISTORY && !screen_loading) {
        if (welcome_active && welcome_step == WELCOME_MESSAGE_READ &&
            (!welcome_spoken || WelcomeVoicePending(App_Now()))) {
            welcome_read_entry = *entry;
            welcome_read_pending = true;
            WelcomeAcknowledge();
            return;
        }
        App_ClearMessagePlaybackError(app);
        if (App_MessagePlayArchive(app, entry) && welcome_active &&
            welcome_step == WELCOME_MESSAGE_READ && !strcmp(entry->message.id, WelcomeMessageActualId()))
            welcome_message_opened = true;
    }
}

/* Действия истории работают с той записью, которая видна на экране. */
static void StopHistoryVoice(void)
{
    if (!screen_loading && target == MESSAGE_HISTORY)
        App_MessageStop(app);
}

static void ReplyHistoryVoice(void)
{
    const char *id = MessageHistory_VoiceId();
    const Message_t *last = Messages_Last(&app->messages);
    if (!screen_loading && target == MESSAGE_HISTORY && id && last && !strcmp(id, last->id) &&
        App_MessageCompose(app, true)) {
        speech_return = MESSAGE_HISTORY;
        speech_from_compose_menu = false;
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
    if (welcome_active && welcome_step == WELCOME_NAME) {
        welcome_name_retry = false;
        WelcomeStep(WELCOME_NAMED, FACE);
        App_Contact(app, PET_HAPPY, SOUND_JOY);
    } else
        target = SETTINGS_PET;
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
    target = SETTINGS_SOUND;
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

/* Сначала запрашиваются видимые блоки, затем запас строк по ходу списка. */
static unsigned FindTrackRequest(void)
{
    if (!track_current->opened)
        return 1;
    unsigned first = (track_visible_first - 1) / AUDIO_TRACK_PAGE_SIZE * AUDIO_TRACK_PAGE_SIZE + 1;
    unsigned last = LV_MIN(track_current->total, track_visible_last + 2 * AUDIO_TRACK_PAGE_SIZE);
    for (unsigned index = first; index <= last; index += AUDIO_TRACK_PAGE_SIZE)
        if (!TrackTitle(index))
            return index;
    return first > 1 && !TrackTitle(first - AUDIO_TRACK_PAGE_SIZE) ? first - AUDIO_TRACK_PAGE_SIZE : 0;
}

static void ShowTracks(unsigned total, unsigned selected)
{
    TracksScreen_Show(total, selected, TrackTitle);
    if (track_scroll_pending && total) {
        track_scroll_pending = false;
        TracksScreen_ScrollTo(LV_MIN(track_visible_first, total));
    }
}

static void RefreshTracks(void)
{
    if (track_origin != app->audio.music_origin)
        OpenTracks();
    if (track_origin == MUSIC_ORIGIN_LOCAL) {
        if (local_tracks && Audio_MusicCatalog(local_tracks)) {
            ShowTracks(local_tracks->count, app->audio.track_number);
            TracksScreen_Status(local_tracks->count ? "" : "Нет треков");
        } else if (!local_tracks || !app->audio.ready)
            TracksScreen_Status("Нет треков");
        return;
    }
    bool connected;
    bool known = HostedMusic_Account(track_origin, &connected);
    if (!app->audio.music_service_configured || (known && !connected)) {
        TracksScreen_Status("Нет аккаунта");
        return;
    }
    if (!track_current) {
        TracksScreen_Status("Нет памяти");
        return;
    }

    AudioTrackPage_t result;
    unsigned selected;
    HostedTracksStatus_t status = HostedMusic_CopyTracks(&result, &selected, track_request_first, track_playlist,
        track_request_id);
    if (status == HOSTED_TRACKS_READY) {
        if (track_current->total != result.total)
            memset(track_current->titles, 0, sizeof(track_current->titles));
        track_current->total = result.total;
        if (!track_current->opened) {
            uint32_t now = lv_tick_get();
            track_current->opened = now ? now : 1;
        }
        for (unsigned index = 0; index < AUDIO_TRACK_PAGE_SIZE && result.first + index <= result.total; ++index)
            memcpy(track_current->titles[result.first + index - 1], result.titles[index], sizeof(result.titles[index]));
        track_selected = selected;
        track_request_id = 0;
        track_request_first = 0;
    } else if (status != HOSTED_TRACKS_PENDING || (track_request_first && lv_tick_elaps(track_request_at) >= 22000)) {
        track_error = status == HOSTED_TRACKS_OFFLINE ? "Нет сети" : "Список не загружен";
        track_request_first = 0;
        track_request_id = 0;
    }

    ShowTracks(track_current->total, track_playlist == HOSTED_MUSIC_PLAYLISTS ? 0 : track_selected);
    if (track_error) {
        TracksScreen_Error(track_error);
        return;
    }
    if (!track_request_first) {
        track_request_first = FindTrackRequest();
        track_request_at = lv_tick_get();
    }
    if (track_request_first && !track_request_id)
        HostedMusic_RequestTracks(track_request_first, track_playlist, &track_request_id);
    TracksScreen_Status(!track_current->opened ? "Загрузка" : track_current->total ? "" :
        track_playlist == HOSTED_MUSIC_PLAYLISTS ? "Нет плейлистов" : "Нет треков");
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
            lv_point_t end = {x + (6), y + (mode == TIMER_STOPWATCH ? 3 : 0)};
            PrefsStroke(context, top, center, UI_TONE_ACCENT);
            PrefsStroke(context, center, end, UI_TONE_ACCENT);
        }
    }
}

/* Геометрия и палитра меню взяты из согласованного макета 360 на 360. */
static lv_obj_t *DesignLabel(lv_obj_t *parent, int x, int y, int width, const char *text,
                            const lv_font_t *font, uint32_t color)
{
    lv_obj_t *object = lv_label_create(parent);
    lv_obj_clear_flag(object, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_width(object, width);
    lv_obj_set_style_text_align(object, LV_TEXT_ALIGN_CENTER, 0);
    MediaLabel(object, font, color);
    lv_label_set_long_mode(object, LV_LABEL_LONG_CLIP);
    lv_label_set_text_static(object, text);
    lv_obj_set_pos(object, x - width / 2, y - font->line_height / 2 - (font == &petbox_ui_title_font));
    return object;
}

static lv_obj_t *DesignClick(lv_obj_t *parent, int x, int y, int width, int height, int radius,
                            uint32_t color, Action_t action)
{
    lv_obj_t *object = MediaShape(parent, x, y, width, height, radius, color);
    lv_obj_add_flag(object, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(object, Click, LV_EVENT_CLICKED, (void *)(intptr_t)action);
    return object;
}

static lv_obj_t *DesignPill(lv_obj_t *parent, int x, int y, int width, Action_t action)
{
    lv_obj_t *target = DesignClick(parent, x - width / 2, y - 23, width, 46, 0, MEDIA_BACKGROUND, action);
    lv_obj_set_style_bg_opa(target, LV_OPA_TRANSP, 0);
    return MediaShape(target, 0, 5, width, 36, 18, MEDIA_SELECTED);
}

static lv_obj_t *DesignTextButton(lv_obj_t *parent, int x, int y, int width, const char *text, Action_t action)
{
    lv_obj_t *surface = DesignPill(parent, x, y, width, action);
    return DesignLabel(surface, width / 2, 18, width, text, &petbox_ui_font, MEDIA_TEXT);
}

static void DesignShortcut(lv_obj_t *parent, int x, int width, const lv_img_dsc_t *icon,
    const lv_img_dsc_t *text, Action_t action)
{
    lv_obj_t *surface = DesignPill(parent, x, 279, width, action);
    MediaMask(surface, 22, 18, icon, MEDIA_TEXT);
    MediaMask(surface, (width + 30) / 2, 18, text, MEDIA_TEXT);
}

static TransportButton_t DesignTransport(lv_obj_t *root, int x, int y, int size,
                                         const lv_img_dsc_t *icon, bool primary, Action_t action)
{
    lv_obj_t *button = DesignClick(root, x - size / 2, y - size / 2, size, size, size / 2,
        primary ? MEDIA_ACCENT : MEDIA_SURFACE, action);
    if (action == MUSIC_SHUFFLE || action == MUSIC_REPEAT)
        lv_obj_set_style_bg_opa(button, LV_OPA_TRANSP, LV_PART_MAIN);
    lv_obj_set_style_opa(button, 90, LV_STATE_DISABLED);
    MediaMask(button, size / 2, size / 2, icon, primary ? MEDIA_ON_ACCENT : MEDIA_TEXT);
    return (TransportButton_t){ .button = button };
}

static void DesignDigitsBuild(lv_obj_t *parent, lv_obj_t **digits)
{
    for (unsigned index = 0; index < 5; ++index)
        digits[index] = MediaMask(parent, 180, 90, petbox_carousel_digits[0], MEDIA_TEXT);
}

static void DesignDigitsScale(lv_obj_t **digits, int y, unsigned a, unsigned b, unsigned zoom)
{
    unsigned values[] = { a / 10u % 10u, a % 10u, 10u, b / 10u % 10u, b % 10u };
    int x = 180 - (int)(124u * zoom / 256u);
    for (unsigned index = 0; index < 5; ++index) {
        const lv_img_dsc_t *glyph = CarouselDigits_Source(values[index], zoom);
        unsigned width = glyph->header.w * zoom / 256u;
        if (lv_img_get_src(digits[index]) != glyph)
            lv_img_set_src(digits[index], glyph);
        if (lv_img_get_zoom(digits[index]) != zoom)
            lv_img_set_zoom(digits[index], zoom);
        lv_obj_set_pos(digits[index], x + (int)width / 2 - (int)glyph->header.w / 2, y - glyph->header.h / 2);
        x += width;
    }
}

static void DesignDigitsShow(lv_obj_t **digits, int y, unsigned a, unsigned b)
{
    DesignDigitsScale(digits, y, a, b, 256);
}

enum { CAROUSEL_HEIGHT = 360,
    CAROUSEL_DRAG_SLOP = 14, CAROUSEL_COMMIT_PX = CAROUSEL_HEIGHT / 3,
    CAROUSEL_FLING_MIN_PX = 46, CAROUSEL_FLING_PX_S = 580, CAROUSEL_SPEED_WINDOW_MS = 85 };
typedef struct {
    lv_color_t color; // Ровный цвет или запасной цвет при отсутствии растра
    const lv_img_dsc_t *raster; // Общий фон плеера с повторяющимся рисунком строки
} CarouselBackground_t;

static struct {
    Page_t next; // Соседняя вкладка на экране текущей
    int direction, distance; // Направление движения пальца и смещение, пиксели
    bool active, settling, commit; // Контакт, доводка и переход
    bool blend; // Экран рисует единый фон двух вкладок
    bool direct; // Драйвер дисплея выдаёт полосы карусели
    lv_opa_t opacity; // Доля фона входящей вкладки
    CarouselBackground_t backgrounds[2]; // Фоны по порядку от текущего к входящему
} carousel_drag;
static lv_obj_t *face_transition_roots[2]; // Прежний и входящий экран при сдвиге к питомцу
static bool face_player_direct; // Общий фон лица и плеера выдаёт графическая задача
static bool face_player_dots; // На время горизонтального сдвига точки рисует видимая часть плеера
static int face_player_edge; // Левая граница лица на последнем кадре, пиксели
enum { FACE_PLAYER_PARTS = 24 }; // Вместимость списка видимых ветвей на один кадр
typedef struct {
    lv_obj_t *object; // Видимая ветвь в порядке наложения
    lv_coord_t top, bottom; // Крайние видимые строки с учётом внешней области рисования, пиксели
} FacePlayerPart_t;
static const FacePlayerPart_t *face_player_parts; // Список на стеке синхронного вызова Display_DirectFrame
static unsigned face_player_part_count; // Число видимых ветвей в текущем кадре
#ifdef PETBOX_AUDIO_DIAG
static unsigned face_player_frames, face_player_list_frames; // Число кадров всего и с отсечением ветвей
static int64_t face_player_draw_us; // Суммарное время отрисовки лица по полосам, мкс
static int64_t carousel_text_us[2]; // Время текста плеера и лица, мкс
static unsigned carousel_text_hits[2], carousel_text_draws[2]; // Маски и все видимые полосы текста
#endif
static lv_obj_t *carousel_dots;
static lv_obj_t *carousel_glow[3]; // Свечение по номеру экрана в карусели

static void CarouselGlow(void *object, int32_t opacity)
{
    if (lv_obj_get_style_bg_opa(object, 0) != opacity)
        lv_obj_set_style_bg_opa(object, (lv_opa_t)opacity, 0);
}

static void CarouselDotsBuild(lv_obj_t *layer)
{
    carousel_dots = MediaShape(layer, 337, 162, 6, 36, 0, MEDIA_BACKGROUND);
    lv_obj_set_style_bg_opa(carousel_dots, LV_OPA_TRANSP, 0);
    for (unsigned index = 0; index < 3; ++index) {
        lv_obj_t *dot = MediaShape(carousel_dots, 0, 15 * index, 6, 6, 3, MEDIA_TRACK);
        carousel_glow[index] = MediaShape(dot, 0, 0, 6, 6, 3, MEDIA_ACCENT);
    }
    Visible(carousel_dots, false);
}

static void CarouselDotsSelect(Page_t destination, bool animate)
{
    bool shown = IsUtility(destination);
    Visible(carousel_dots, shown);
    if (!shown)
        return;

    unsigned active = destination == CLOCK ? 0u : destination == PLAYER ? 1u : 2u;
    for (unsigned index = 0; index < 3; ++index) {
        lv_obj_t *dot = carousel_glow[index];
        lv_anim_del(dot, CarouselGlow);
        lv_opa_t opacity = index == active ? LV_OPA_COVER : LV_OPA_TRANSP;
        if (!animate) {
            CarouselGlow(dot, opacity);
            continue;
        }
        lv_anim_t fade;
        lv_anim_init(&fade);
        lv_anim_set_var(&fade, dot);
        lv_anim_set_exec_cb(&fade, CarouselGlow);
        lv_anim_set_values(&fade, lv_obj_get_style_bg_opa(dot, 0), opacity);
        lv_anim_set_time(&fade, UI_MOTION_PAGE_MS);
        lv_anim_set_path_cb(&fade, lv_anim_path_ease_in_out);
        lv_anim_start(&fade);
    }
}

/* Позиции двух вкладок и яркость закреплённых точек связаны с одним смещением. */
static void CarouselDragPosition(void *context, int32_t distance)
{
    (void)context;
    if (carousel_drag.distance == distance)
        return;
    carousel_drag.distance = distance;
    int direction = carousel_drag.direction;
    // В прямом кадре часы целиком берутся из растра, их дерево не перемещается.
    // Плеер по-прежнему перемещает живую шкалу и подпись времени.
    if (!carousel_drag.direct || page == PLAYER)
        lv_obj_set_y(pages[page].root, direction * distance);
    if (!carousel_drag.direct || carousel_drag.next == PLAYER)
        lv_obj_set_y(pages[carousel_drag.next].root, direction * (distance - CAROUSEL_HEIGHT));
    unsigned opacity = LV_OPA_COVER * distance / CAROUSEL_HEIGHT;
    if (carousel_drag.blend && carousel_drag.opacity != opacity) {
        carousel_drag.opacity = opacity;
        lv_obj_invalidate(PageScreen(page));
    }
    unsigned from = page == CLOCK ? 0u : page == PLAYER ? 1u : 2u;
    unsigned to = carousel_drag.next == CLOCK ? 0u : carousel_drag.next == PLAYER ? 1u : 2u;
    CarouselGlow(carousel_glow[from], LV_OPA_COVER - opacity);
    CarouselGlow(carousel_glow[to], opacity);
}

static const lv_color_t *CarouselRow(const CarouselBackground_t *background, unsigned y)
{
    const lv_img_dsc_t *raster = background->raster;
    return raster ? (const lv_color_t *)raster->data + y * raster->header.w : NULL;
}

/* Градиент сам закрывает полосу, поэтому LVGL пропускает заливку дисплея под ним. */
static void CarouselBackgroundCover(lv_event_t *event)
{
    lv_cover_check_info_t *info = lv_event_get_param(event);
    if (info->res != LV_COVER_RES_MASKED)
        lv_event_set_cover_res(event, LV_COVER_RES_COVER);
}

/* Из четырех цветов растра получается повторяющийся узор готовой строки. */
static void CarouselBackgroundDraw(lv_event_t *event)
{
    // В прямом кадре полоса уже целиком заполнена общим фоном.
    if (face_player_direct)
        return;
    lv_draw_ctx_t *context = lv_event_get_draw_ctx(event);
    lv_area_t bounds, line;
    lv_obj_get_coords(lv_event_get_target(event), &bounds);
    if (!_lv_area_intersect(&line, &bounds, context->clip_area))
        return;

    const CarouselBackground_t *from = &carousel_drag.backgrounds[0];
    const CarouselBackground_t *to = &carousel_drag.backgrounds[1];
    lv_obj_t *incoming = lv_event_get_user_data(event);
    lv_opa_t opacity = carousel_drag.opacity;
    if (incoming) {
        lv_area_t moving;
        lv_obj_get_coords(incoming, &moving);
        unsigned distance = CAROUSEL_HEIGHT - LV_MIN(abs(moving.x1), CAROUSEL_HEIGHT);
        opacity = LV_OPA_COVER * distance / CAROUSEL_HEIGHT;
    }
    lv_draw_sw_blend_dsc_t draw = { .blend_area = &line, .opa = LV_OPA_COVER };
    if (!from->raster && !to->raster) {
        draw.color = lv_color_mix(to->color, from->color, opacity);
        lv_draw_sw_blend(context, &draw);
        return;
    }

    /* Фон экранов непрозрачен. Узор сразу заполняет полосу программного RGB565. */
    lv_color_t *pixels = context->buf;
    unsigned stride = lv_area_get_width(context->buf_area);
    pixels += (line.y1 - context->buf_area->y1) * stride + line.x1 - context->buf_area->x1;
    unsigned width = lv_area_get_width(&line);
    unsigned seed = LV_MIN(width, PLAYER_BACKDROP_REPEAT);
    unsigned phase = (incoming ? line.x1 : line.x1 - bounds.x1) % PLAYER_BACKDROP_REPEAT;
    lv_color_t row[CAROUSEL_HEIGHT]; // Временная строка без повторного чтения из буфера кадра
    for (int y = line.y1; y <= line.y2; ++y, pixels += stride) {
        const lv_color_t *a = CarouselRow(from, y - bounds.y1);
        const lv_color_t *b = CarouselRow(to, y - bounds.y1);
        for (unsigned x = 0; x < seed; ++x) {
            unsigned index = (x + phase) % PLAYER_BACKDROP_REPEAT;
            row[x] = lv_color_mix(b ? b[index] : to->color, a ? a[index] : from->color, opacity);
        }
        for (unsigned filled = seed, count; filled < width; filled += count) {
            count = LV_MIN(filled, width - filled);
            memcpy(row + filled, row, count * sizeof(*row));
        }
        memcpy(pixels, row, width * sizeof(*row));
    }
}

/* При горизонтальном сдвиге оба экрана рисуют видимую часть одного фона. */
static void FaceTransitionBackgroundBegin(lv_obj_t *from, lv_obj_t *to)
{
    CarouselBackground_t background = { lv_obj_get_style_bg_color(from, 0), PlayerBackdrop_RasterSource(from) };
    CarouselBackground_t destination = { lv_obj_get_style_bg_color(to, 0), PlayerBackdrop_RasterSource(to) };
    if (!background.raster && !destination.raster && background.color.full == destination.color.full)
        return;
    carousel_drag.backgrounds[0] = background;
    carousel_drag.backgrounds[1] = destination;
    face_transition_roots[0] = from;
    face_transition_roots[1] = to;
    for (unsigned index = 0; index < 2; ++index) {
        lv_obj_t *root = face_transition_roots[index];
        lv_obj_add_event_cb(root, CarouselBackgroundDraw, LV_EVENT_DRAW_MAIN, to);
        lv_obj_set_style_bg_opa(root, LV_OPA_TRANSP, 0);
        lv_obj_set_style_bg_img_opa(root, LV_OPA_TRANSP, 0);
    }
}

static void FacePlayerStop(void)
{
    if (face_player_direct) {
        face_player_direct = false;
        Display_DirectEnd();
#ifdef PETBOX_AUDIO_DIAG
        printf("PETFACEPARTS frames=%u listed=%u face_draw_us=%lld face_text_us=%lld player_text_us=%lld"
            " face_masks=%u/%u player_masks=%u/%u\n", face_player_frames, face_player_list_frames,
            (long long)face_player_draw_us, (long long)carousel_text_us[1], (long long)carousel_text_us[0],
            carousel_text_hits[1], carousel_text_draws[1], carousel_text_hits[0], carousel_text_draws[0]);
#endif
    }
}

/* В обычной анимации плеер рисует закреплённый индикатор после своих виджетов. */
static void FacePlayerDotsDraw(lv_event_t *event)
{
    lv_area_t bounds;
    lv_obj_get_coords(lv_event_get_target(event), &bounds);
    Display_DrawPushDots(lv_event_get_draw_ctx(event), carousel_dots, bounds.x2 + 1);
}

static void FaceTransitionBackgroundReset(void)
{
    FacePlayerStop();
    if (face_player_dots) {
        lv_obj_remove_event_cb(pages[PLAYER].root, FacePlayerDotsDraw);
        Visible(carousel_dots, IsUtility(page));
        face_player_dots = false;
    }
    if (!face_transition_roots[0])
        return;
    for (unsigned index = 0; index < 2; ++index) {
        lv_obj_t *root = face_transition_roots[index];
        lv_obj_remove_event_cb(root, CarouselBackgroundDraw);
        lv_obj_set_style_bg_opa(root, LV_OPA_COVER, 0);
        lv_obj_set_style_bg_img_opa(root, LV_OPA_COVER, 0);
        face_transition_roots[index] = NULL;
    }
}

/* Виджеты движутся поверх единственного непрозрачного смешанного фона. */
static void CarouselBlendBuild(bool direct_pair)
{
    lv_obj_t *screen = PageScreen(page);
    lv_obj_t *current = pages[page].root;
    lv_obj_t *adjacent = pages[carousel_drag.next].root;
    CarouselBackground_t from = { lv_obj_get_style_bg_color(current, 0), PlayerBackdrop_RasterSource(current) };
    CarouselBackground_t to = { lv_obj_get_style_bg_color(adjacent, 0), PlayerBackdrop_RasterSource(adjacent) };
    if (!direct_pair && !from.raster && !to.raster && from.color.full == to.color.full)
        return;
    carousel_drag.backgrounds[0] = from;
    carousel_drag.backgrounds[1] = to;
    carousel_drag.opacity = LV_OPA_TRANSP;
    carousel_drag.blend = true;
    lv_obj_add_event_cb(screen, CarouselBackgroundDraw, LV_EVENT_DRAW_MAIN, NULL);
    lv_obj_add_event_cb(screen, CarouselBackgroundCover, LV_EVENT_COVER_CHECK, NULL);
    lv_obj_set_style_bg_opa(screen, LV_OPA_TRANSP, 0);
    lv_obj_set_style_bg_opa(current, LV_OPA_TRANSP, 0);
    lv_obj_set_style_bg_img_opa(current, LV_OPA_TRANSP, 0);
    lv_obj_set_style_bg_opa(adjacent, LV_OPA_TRANSP, 0);
    lv_obj_set_style_bg_img_opa(adjacent, LV_OPA_TRANSP, 0);
}

static void Refresh(Page_t id, int64_t now, bool first_frame);
static bool PlayerProgress(void);
static void RefreshPlayerCover(uint64_t revision, bool first_frame);
static void Build(Page_t id);

typedef struct {
    struct tm date;              // Минута, показанная на сохранённых часах
    uint16_t flags;              // Параметры экранов приборов
    uint32_t color;              // Цвет оформления RGB888
    bool clock_weather;          // Неподвижная фаза часов или погоды
    uint64_t selection, cover;   // Редакции выбора трека и запрошенной обложки
    uint64_t loaded_cover;       // Редакция обложки, фактически видимой в снимке
    uint32_t elapsed, duration;  // Положение и длительность, с
    int64_t elapsed_at;          // Время последней проверки положения, мс
    unsigned order, origin;      // Порядок воспроизведения и источник музыки
    unsigned track, total;       // Номер дорожки и число дорожек
    AudioMode_t mode;            // Режим аудиозадачи
    HostedMusicStatus_t hosted_status; // Состояние удалённого плеера
    bool audio_ready, paused, seekable; // Готовность звука, пауза и перемотка
    bool shuffle;                // Случайный порядок в каталоге
    bool configured, selected;   // Состояние музыкального сервиса
    char title[AUDIO_TRACK_TITLE_BYTES]; // Метаданные сохранённой дорожки
    int64_t weather_utc;         // Время поступления прогноза, с UTC
    uint32_t weather_place;      // Редакция места прогноза
    WeatherData_t forecast;      // Значения, показанные на часах
    bool weather_available;      // Наличие прогноза на сохранённых часах
    char place[WEATHER_PLACE_BYTES]; // Название места на сохранённых часах
    bool valid;                   // Снимок имеет сохранённые метаданные
} CarouselRasterSnapshot_t;

static struct {
    CarouselRasterSnapshot_t snapshots[CAROUSEL_CACHE_PAGE_COUNT]; // Состояние каждого растра
    bool preparing;              // Выполняется первичный снимок или обновление
    int preparing_page;          // Индекс обновляемой страницы, -1 при первичном снимке
    int distance;               // Последнее выведенное смещение, пиксели
    int64_t retry_at;            // Ближайшая повторная подготовка, мс
    int64_t cover_check_at;      // Ближайшая проверка сетевой обложки скрытого плеера, мс
    lv_obj_t *scrolling[2];      // Живые строки текущего снимка: название и исполнитель
    lv_coord_t text_x[2];        // Последнее смещение этих строк в прямом кадре, пиксели
} carousel_raster;

static unsigned CarouselRasterPageIndex(Page_t id);

/* Снимок отдельной страницы ждёт только те данные, которые она показывает. */
static bool CarouselRasterPageAllowed(Page_t id, int64_t now)
{
    bool raster_page = id == FACE || id == CLOCK || id == PLAYER || id == SETTINGS_HOME;
    if (!raster_page || target != page || (screen_loading && !(id == PLAYER && face_player_direct)) ||
        display_slide || welcome_active ||
        sleep_clock_visible || app->alarms.ringing || app->finished || now < app->reminder_until_ms ||
        (id == CLOCK && !app->sensors.clock_valid))
        return false;
    if (id == CLOCK && clock_morph_started && now - clock_morph_started < CLOCK_MORPH_MS)
        return false;
    if (id != PLAYER)
        return true;
    if (app->audio.music_buffering || app->audio.music_seeking || app->audio.music_track_error ||
        app->audio.error || player_seek.applying || player_seek.seconds)
        return false;
    bool idle = app->audio.mode == AUDIO_QUIET;
    bool playing = app->audio.ready && app->audio.mode == AUDIO_MUSIC && !app->audio.music_paused &&
        app->audio.music_origin != MUSIC_ORIGIN_LOCAL && app->audio.music_duration_s && *app->audio.title;
    if (!idle && !playing)
        return false;
    if (idle || app->audio.music_origin == MUSIC_ORIGIN_LOCAL)
        return true;
    bool connected = false;
    return HostedMusic_Status() == HOSTED_MUSIC_IDLE &&
        HostedMusic_Account(app->audio.music_origin, &connected) && connected;
}

/* Начальная подготовка запускается только при стабильном состоянии всей карусели. */
static bool CarouselRasterAllowed(int64_t now)
{
    return CarouselRasterPageAllowed(page, now);
}

/* Метаданные проверяются только у страниц, участвующих в паре перехода. */
static bool CarouselRasterPageMatches(Page_t id, int64_t now, bool allow_clock_focus_pending)
{
    unsigned index = CarouselRasterPageIndex(id);
    CarouselRasterSnapshot_t *snapshot = &carousel_raster.snapshots[index];
    if (!snapshot->valid || !CarouselCache_PageReady(index) || !CarouselRasterPageAllowed(id, now))
        return false;
    if (snapshot->flags != app->settings.utility_flags ||
        snapshot->color != Settings_Color(&app->settings, COLOR_BACKGROUND))
        return false;

    if (id == CLOCK) {
        const struct tm *date = &app->sensors.date, *saved = &snapshot->date;
        WeatherStatus_t weather;
        Weather_Status(&weather);
        const WeatherData_t *current = &weather.forecast, *saved_forecast = &snapshot->forecast;
        bool focus_matches = snapshot->clock_weather == clock_weather_target ||
            (allow_clock_focus_pending && page == CLOCK && target == CLOCK &&
             (app->settings.utility_flags & UTILITY_CLOCK_WEATHER_FOCUS) && snapshot->clock_weather &&
             !clock_weather_target);
        // Цифры движутся вместе со снимком до отпускания пальца и окончания доводки.
        bool same_minute = date->tm_year == saved->tm_year && date->tm_yday == saved->tm_yday &&
            date->tm_hour == saved->tm_hour && date->tm_min == saved->tm_min;
        return (same_minute || (carousel_drag.active && carousel_drag.direct)) && focus_matches &&
            snapshot->weather_utc == weather.received_utc && snapshot->weather_place == weather.location_serial &&
            snapshot->weather_available == weather.available && !strcmp(snapshot->place, weather.place) &&
            current->current_unix == saved_forecast->current_unix && current->utc_offset_seconds == saved_forecast->utc_offset_seconds &&
            current->current_deci_c == saved_forecast->current_deci_c && current->code == saved_forecast->code &&
            current->apparent_valid == saved_forecast->apparent_valid &&
            current->apparent_deci_c == saved_forecast->apparent_deci_c;
    }

    if (id == PLAYER) {
        const AudioStatus_t *audio = &app->audio;
        uint32_t elapsed = audio->music_elapsed_s;
        if (elapsed < snapshot->elapsed ||
            (uint64_t)elapsed - snapshot->elapsed > (uint64_t)LV_MAX(0, now - snapshot->elapsed_at) / 1000 + 2)
            return false;
        bool matches = snapshot->audio_ready == audio->ready && snapshot->hosted_status == HostedMusic_Status() &&
            snapshot->selection == audio->music_selection_revision && snapshot->cover == audio->music_cover_revision &&
            snapshot->loaded_cover == (player_cover_revision == audio->music_cover_revision ? player_cover_revision : 0) &&
            snapshot->duration == audio->music_duration_s && snapshot->mode == audio->mode &&
            snapshot->paused == audio->music_paused && snapshot->seekable == audio->music_seekable &&
            snapshot->order == audio->play_order && snapshot->origin == audio->music_origin &&
            snapshot->track == audio->track_number && snapshot->total == audio->track_total &&
            snapshot->shuffle == audio->music_shuffle && snapshot->configured == audio->music_service_configured &&
            snapshot->selected == audio->music_service_selected && !strcmp(snapshot->title, audio->title);
        if (matches && elapsed != snapshot->elapsed) {
            snapshot->elapsed = elapsed;
            snapshot->elapsed_at = now;
        }
        return matches;
    }
    return true;
}

static bool CarouselRasterMatches(int64_t now, bool allow_clock_focus_pending)
{
    if (!CarouselCache_Initialized())
        return false;
    if (!CarouselRasterPageMatches(page, now, allow_clock_focus_pending))
        return false;
    return !carousel_drag.active || CarouselRasterPageMatches(carousel_drag.next, now, allow_clock_focus_pending);
}

#ifdef PETBOX_AUDIO_DIAG
/* Уточняет причину отказа отдельно для каждой страницы пары. */
static void CarouselRasterReportMiss(bool start, int64_t now, uint64_t before)
{
    unsigned from = CarouselRasterPageIndex(page), to = CarouselRasterPageIndex(carousel_drag.next);
    const CarouselRasterSnapshot_t *player = &carousel_raster.snapshots[CarouselRasterPageIndex(PLAYER)];
    printf("PETRASTERMISS phase=%s from=%u to=%u match=%u/%u allowed=%u/%u valid=%u/%u ready=%u/%u"
        " cover_requested=%llu cover_saved=%llu loaded_before=%llu loaded_now=%llu loaded_saved=%llu\n",
        start ? "start" : "motion", (unsigned)page, (unsigned)carousel_drag.next,
        (unsigned)CarouselRasterPageMatches(page, now, !start),
        (unsigned)CarouselRasterPageMatches(carousel_drag.next, now, !start),
        (unsigned)CarouselRasterPageAllowed(page, now), (unsigned)CarouselRasterPageAllowed(carousel_drag.next, now),
        (unsigned)carousel_raster.snapshots[from].valid, (unsigned)carousel_raster.snapshots[to].valid,
        (unsigned)CarouselCache_PageReady(from), (unsigned)CarouselCache_PageReady(to),
        (unsigned long long)app->audio.music_cover_revision, (unsigned long long)player->cover,
        (unsigned long long)before, (unsigned long long)player_cover_revision, (unsigned long long)player->loaded_cover);
}
#endif

/* Запоминает только данные, которые определяют снимок указанной страницы. */
static void CarouselRasterSave(Page_t id, int64_t now)
{
    CarouselRasterSnapshot_t *snapshot = &carousel_raster.snapshots[CarouselRasterPageIndex(id)];
    snapshot->flags = app->settings.utility_flags;
    snapshot->color = Settings_Color(&app->settings, COLOR_BACKGROUND);
    if (id == CLOCK) {
        WeatherStatus_t weather;
        Weather_Status(&weather);
        snapshot->date = app->sensors.date;
        snapshot->clock_weather = clock_weather_target;
        snapshot->weather_utc = weather.received_utc;
        snapshot->weather_place = weather.location_serial;
        snapshot->forecast = weather.forecast;
        snapshot->weather_available = weather.available;
        strlcpy(snapshot->place, weather.place, sizeof(snapshot->place));
    } else if (id == PLAYER) {
        const AudioStatus_t *audio = &app->audio;
        snapshot->selection = audio->music_selection_revision;
        snapshot->cover = audio->music_cover_revision;
        snapshot->loaded_cover = player_cover_revision == audio->music_cover_revision ? player_cover_revision : 0;
        snapshot->elapsed = audio->music_elapsed_s;
        snapshot->elapsed_at = now;
        snapshot->duration = audio->music_duration_s;
        snapshot->mode = audio->mode;
        snapshot->audio_ready = audio->ready;
        snapshot->hosted_status = HostedMusic_Status();
        snapshot->paused = audio->music_paused;
        snapshot->seekable = audio->music_seekable;
        snapshot->order = audio->play_order;
        snapshot->origin = audio->music_origin;
        snapshot->track = audio->track_number;
        snapshot->total = audio->track_total;
        snapshot->shuffle = audio->music_shuffle;
        snapshot->configured = audio->music_service_configured;
        snapshot->selected = audio->music_service_selected;
        strlcpy(snapshot->title, audio->title, sizeof(snapshot->title));
    }
    snapshot->valid = true;
}

/* Бегущие строки остаются на обычной отрисовке, снимки содержат только неподвижный текст. */
static void CarouselRasterNormalizeClock(int64_t now)
{
    if (page == PLAYER) {
        // Вход на часы начинает чередование с часов, как и штатная загрузка вкладки.
        clock_slide_started_ms = now;
        clock_morph_started = 0;
        clock_weather_target = (app->settings.utility_flags & UTILITY_CLOCK_WEATHER_FOCUS) != 0;
    }
    else if (page == FACE || page == SETTINGS_HOME) {
        // На лице или в настройках готовится начальное состояние часов после входа.
        clock_slide_started_ms = now;
        clock_morph_started = 0;
        clock_weather_target = (app->settings.utility_flags & UTILITY_CLOCK_WEATHER_FOCUS) != 0;
    }
}

/* В снимок входят неподвижные строки, а длинные остаются под управлением анимации LVGL. */
static CarouselCachePage_t CarouselRasterPage(Page_t id)
{
    CarouselCachePage_t spec = {.root = pages[id].root};
    if (id != PLAYER)
        return spec;
    spec.live[0] = player_progress;
    spec.live[1] = player_elapsed.object;
    lv_obj_t *labels[] = {pages[PLAYER].value.object, pages[PLAYER].detail.object};
    lv_obj_update_layout(spec.root);
    for (unsigned index = 0; index < sizeof(labels) / sizeof(*labels); ++index) {
        lv_point_t text;
        const lv_obj_t *label = labels[index];
        lv_txt_get_size(&text, lv_label_get_text(label), lv_obj_get_style_text_font(label, 0),
            lv_obj_get_style_text_letter_space(label, 0), lv_obj_get_style_text_line_space(label, 0),
            LV_COORD_MAX, LV_TEXT_FLAG_NONE);
        if (text.x > lv_obj_get_width(label))
            spec.live[2 + index] = labels[index];
    }
    return spec;
}

static bool CarouselRasterPrepare(int64_t now)
{
    CarouselRasterNormalizeClock(now);
    Refresh(CLOCK, now, false);
    if (!CarouselRasterAllowed(now))
        return false;
    Refresh(PLAYER, now, false);
    Refresh(SETTINGS_HOME, now, false);
    const CarouselCachePage_t cache_pages[CAROUSEL_CACHE_PAGE_COUNT] = {
        CarouselRasterPage(CLOCK), CarouselRasterPage(PLAYER), CarouselRasterPage(SETTINGS_HOME),
    };
    if (!CarouselCache_Begin(cache_pages))
        return false;
    memcpy(carousel_raster.scrolling, &cache_pages[CarouselRasterPageIndex(PLAYER)].live[2],
        sizeof(carousel_raster.scrolling));
    for (unsigned index = 0; index < CAROUSEL_CACHE_PAGE_COUNT; ++index) {
        Page_t id = index == 0 ? CLOCK : index == 1 ? PLAYER : SETTINGS_HOME;
        carousel_raster.snapshots[index].valid = CarouselRasterPageAllowed(id, now);
        if (carousel_raster.snapshots[index].valid)
            CarouselRasterSave(id, now);
    }
    return true;
}

/* Обновляет только изменившуюся страницу и сохраняет остальные готовые снимки. */
static bool CarouselRasterRefreshPage(Page_t id, int64_t now)
{
    if (!CarouselRasterPageAllowed(id, now))
        return false;
    if (id == CLOCK)
        CarouselRasterNormalizeClock(now);
    Refresh(id, now, false);
    if (!CarouselRasterPageAllowed(id, now))
        return false;
    CarouselCachePage_t cache_page = CarouselRasterPage(id);
    unsigned index = CarouselRasterPageIndex(id);
    if (!CarouselCache_RefreshBegin(index, &cache_page))
        return false;
    if (id == PLAYER)
        memcpy(carousel_raster.scrolling, &cache_page.live[2], sizeof(carousel_raster.scrolling));
    CarouselRasterSave(id, now);
    carousel_raster.preparing = true;
    carousel_raster.preparing_page = (int)index;
    return true;
}

/* Индекс снимка совпадает с порядком трёх вкладок карусели. */
static unsigned CarouselRasterPageIndex(Page_t id)
{
    return id == CLOCK ? 0u : id == PLAYER ? 1u : 2u;
}

/* Узор строки начинается у левого края дисплея при обоих направлениях движения. */
static inline void CarouselRasterBackground(unsigned y, lv_color_t *pixels, lv_opa_t opacity)
{
    const CarouselBackground_t *a = &carousel_drag.backgrounds[0], *b = &carousel_drag.backgrounds[1];
    const lv_color_t *ar = CarouselRow(a, y), *br = CarouselRow(b, y);
    _Static_assert(sizeof(lv_color_t) == 2 && PLAYER_BACKDROP_REPEAT == 4 && CAROUSEL_HEIGHT % 8 == 0,
        "Direct rows contain complete RGB565 patterns");
    uint32_t pair[2]; // Две пары соседних пикселей узора в порядке байтов дисплея
    if (ar || br) {
        lv_color_t pattern[PLAYER_BACKDROP_REPEAT]; // Цвет каждого столбца узора
        for (unsigned x = 0; x < PLAYER_BACKDROP_REPEAT; ++x)
            pattern[x] = lv_color_mix(br ? br[x] : b->color, ar ? ar[x] : a->color, opacity);
        memcpy(pair, pattern, sizeof(pair));
    } else {
        uint32_t color = lv_color_mix(b->color, a->color, opacity).full;
        pair[0] = pair[1] = color | (color << 16);
    }
    // Буфер дисплея выровнен, смещение каждой следующей строки кратно четырём байтам.
    typedef uint32_t PixelPair_t __attribute__((__may_alias__));
    PixelPair_t *out = (PixelPair_t *)pixels;
    for (unsigned x = 0; x < CAROUSEL_HEIGHT / 2; x += 4) {
        out[x] = pair[0];
        out[x + 1] = pair[1];
        out[x + 2] = pair[0];
        out[x + 3] = pair[1];
    }
}

/* Один градиент закрывает всю полосу. Неподвижные элементы накладываются в координатах своей вкладки. */
static void CarouselRasterFill(int y, unsigned rows, lv_color_t *pixels)
{
    unsigned from = CarouselRasterPageIndex(page);
    unsigned to = CarouselRasterPageIndex(carousel_drag.next);
    int first_y = carousel_drag.direction * carousel_drag.distance;
    int next_y = carousel_drag.direction * (carousel_drag.distance - CAROUSEL_HEIGHT);
    for (unsigned row = 0; row < rows; ++row, pixels += CAROUSEL_HEIGHT, ++y) {
        CarouselRasterBackground(y, pixels, carousel_drag.opacity);
        int local = y - first_y;
        if (local >= 0 && local < CAROUSEL_HEIGHT)
            CarouselCache_BlendRow(from, local, pixels);
        else {
            local = y - next_y;
            if (local >= 0 && local < CAROUSEL_HEIGHT)
                CarouselCache_BlendRow(to, local, pixels);
        }
    }
}

/* Плеер раскрывается слева, лицо занимает остаток той же строки. */
static void FacePlayerFill(int y, unsigned rows, lv_color_t *pixels)
{
    unsigned distance = page == PLAYER ? face_player_edge : CAROUSEL_HEIGHT - face_player_edge;
    lv_opa_t opacity = LV_OPA_COVER * distance / CAROUSEL_HEIGHT;
    for (unsigned row = 0; row < rows; ++row, ++y, pixels += CAROUSEL_HEIGHT) {
        CarouselRasterBackground(y, pixels, opacity);
        CarouselCache_BlendRowFrom(CarouselRasterPageIndex(PLAYER), y, CAROUSEL_HEIGHT - face_player_edge, pixels);
    }
}

/* Не вызывает LVGL для объекта вне текущей полосы дисплея. */
static void CarouselRasterRedrawVisible(lv_draw_ctx_t *context, lv_obj_t *object, const lv_area_t *stripe)
{
    if (!object || lv_obj_has_flag(object, LV_OBJ_FLAG_HIDDEN))
        return;
    lv_area_t bounds, intersection;
    lv_obj_get_coords(object, &bounds);
    if (_lv_area_intersect(&intersection, stripe, &bounds))
        lv_obj_redraw(context, object);
}

/* Выбирает штатный текст при первом жесте после смены трека или при нехватке памяти. */
static void CarouselDrawText(lv_draw_ctx_t *context, lv_obj_t *object, unsigned slot)
{
    if (!object || lv_obj_has_flag(object, LV_OBJ_FLAG_HIDDEN))
        return;
    lv_area_t bounds, intersection;
    lv_obj_get_coords(object, &bounds);
    if (!_lv_area_intersect(&intersection, context->clip_area, &bounds))
        return;
#ifdef PETBOX_AUDIO_DIAG
    int64_t start = esp_timer_get_time();
#endif
    bool cached = CarouselCache_DrawLabel(slot, object, context);
    if (!cached)
        lv_obj_redraw(context, object);
#ifdef PETBOX_AUDIO_DIAG
    unsigned side = slot / 2;
    carousel_text_us[side] += esp_timer_get_time() - start;
    ++carousel_text_draws[side];
    carousel_text_hits[side] += cached;
#endif
}

/* Порядок детей и их внешние границы считываются один раз после обновления позы лица. */
static void FacePlayerList(FacePlayerPart_t *parts)
{
    lv_obj_t *root = pages[FACE].root;
    unsigned children = lv_obj_get_child_cnt(root);
    face_player_parts = NULL;
    face_player_part_count = 0;
    lv_area_t visible = {face_player_edge, 0, CAROUSEL_HEIGHT - 1, CAROUSEL_HEIGHT - 1};
    for (unsigned index = 0; index < children && visible.x1 <= visible.x2; ++index) {
        lv_obj_t *object = lv_obj_get_child(root, index);
        if (lv_obj_has_flag(object, LV_OBJ_FLAG_HIDDEN))
            continue;
        // Для слоя и выхода детей за границы нужен обычный обход LVGL с его масками.
        if (_lv_obj_get_layer_type(object) != LV_LAYER_TYPE_NONE ||
            lv_obj_has_flag(object, LV_OBJ_FLAG_OVERFLOW_VISIBLE))
            return;
        lv_area_t bounds, clipped;
        lv_obj_get_coords(object, &bounds);
        lv_coord_t ext = _lv_obj_get_ext_draw_size(object);
        lv_area_increase(&bounds, ext, ext);
        if (!_lv_area_intersect(&clipped, &visible, &bounds))
            continue;
        if (face_player_part_count == FACE_PLAYER_PARTS)
            return;
        parts[face_player_part_count++] = (FacePlayerPart_t){object, clipped.y1, clipped.y2};
    }
    face_player_parts = parts;
}

/* Прозрачный корень лица не рисует фон. Край полосы обрезает детей так же, как при обходе корня. */
static void FacePlayerOverlay(lv_draw_ctx_t *context, const lv_area_t *stripe)
{
    if (!face_player_parts) {
        CarouselRasterRedrawVisible(context, pages[FACE].root, stripe);
        return;
    }
    if (!face_player_part_count)
        return;
    lv_area_t clip = *stripe;
    clip.x1 = face_player_edge;
    const lv_area_t *saved = context->clip_area;
    context->clip_area = &clip;
    for (unsigned index = 0; index < face_player_part_count; ++index) {
        const FacePlayerPart_t *part = &face_player_parts[index];
        if (part->bottom < clip.y1 || part->top > clip.y2)
            continue;
        if (part->object == face_track.object || part->object == face_artist.object)
            CarouselDrawText(context, part->object, part->object == face_track.object ? 2 : 3);
        else
            lv_obj_redraw(context, part->object);
    }
    context->clip_area = saved;
}

/* Удержание пальца оставляет действующую фазу прокрутки текста и шкалу плеера. */
static bool CarouselRasterPlayerChanged(void)
{
    bool changed = PlayerProgress();
    for (unsigned index = 0; index < 2; ++index) {
        const lv_label_t *label = (const lv_label_t *)carousel_raster.scrolling[index];
        if (label && label->offset.x != carousel_raster.text_x[index]) {
            carousel_raster.text_x[index] = label->offset.x;
            changed = true;
        }
    }
    return changed;
}

/* Позиция, время и длинные строки плеера меняются в движении. Точки закреплены на экране. */
static void CarouselRasterOverlay(lv_draw_ctx_t *context, const lv_area_t *stripe)
{
    // Display_DirectFrame ждёт завершения отрисовки перед заменой контекста полосы.
    if (face_player_direct) {
#ifdef PETBOX_AUDIO_DIAG
        int64_t start = esp_timer_get_time();
#endif
        FacePlayerOverlay(context, stripe);
#ifdef PETBOX_AUDIO_DIAG
        face_player_draw_us += esp_timer_get_time() - start;
#endif
    }
    if (face_player_direct || page == PLAYER || carousel_drag.next == PLAYER) {
        for (unsigned index = 0; index < 2; ++index)
            CarouselDrawText(context, carousel_raster.scrolling[index], index);
        CarouselRasterRedrawVisible(context, player_progress, stripe);
        CarouselRasterRedrawVisible(context, player_elapsed.object, stripe);
    }
    if (face_player_direct)
        Display_DrawPushDots(context, carousel_dots, face_player_edge);
    else
        CarouselRasterRedrawVisible(context, carousel_dots, stripe);
}

/* Геометрию обеих страниц задаёт штатная анимация LVGL. После смены данных она продолжает отрисовку. */
static void FacePlayerPoll(int64_t now)
{
    if (!face_player_direct)
        return;
    if (!CarouselRasterPageMatches(PLAYER, now, false)) {
        FacePlayerStop();
        return;
    }
    bool progress = CarouselRasterPlayerChanged();
    lv_obj_update_layout(PageScreen(PLAYER));
    lv_obj_update_layout(PageScreen(FACE));
    lv_area_t face, player;
    lv_obj_get_coords(pages[FACE].root, &face);
    lv_obj_get_coords(pages[PLAYER].root, &player);
    if (face.x1 < 0 || face.x1 > CAROUSEL_HEIGHT || player.x2 + 1 != face.x1 || face.y1 || player.y1) {
        FacePlayerStop();
        return;
    }
    if (face_player_edge != face.x1 || progress || Display_DirectPending()) {
        face_player_edge = face.x1;
        FacePlayerPart_t parts[FACE_PLAYER_PARTS]; // Список ветвей на время выдачи всех полос
        FacePlayerList(parts);
#ifdef PETBOX_AUDIO_DIAG
        ++face_player_frames;
        if (face_player_parts)
            ++face_player_list_frames;
#endif
        if (!Display_DirectFrame(FacePlayerFill, CarouselRasterOverlay))
            FacePlayerStop();
        face_player_parts = NULL;
    }
}

static void CarouselRasterStop(void)
{
    if (carousel_drag.direct) {
        // При прерывании прямой выдачи LVGL сразу получает полную геометрию текущего жеста.
        if (carousel_drag.distance >= 0) {
            int direction = carousel_drag.direction;
            lv_obj_set_y(pages[page].root, direction * carousel_drag.distance);
            lv_obj_set_y(pages[carousel_drag.next].root, direction * (carousel_drag.distance - CAROUSEL_HEIGHT));
        }
        Display_DirectEnd();
#ifdef PETBOX_AUDIO_DIAG
        if (carousel_text_draws[0])
            printf("PETRASTERTEXT player_text_us=%lld player_masks=%u/%u\n", (long long)carousel_text_us[0],
                carousel_text_hits[0], carousel_text_draws[0]);
#endif
        carousel_drag.direct = false;
    }
}

/* Подготовка уступает касанию и не освобождает большие буферы посреди жеста. */
static void CarouselRasterPoll(int64_t now)
{
    bool moving_to_raster = page == FACE && IsUtility(target);
    bool moving_between_rasters = (target != page || screen_loading) &&
        ((IsUtility(page) && IsUtility(target)) || moving_to_raster) &&
        !sleep_clock_visible && !app->alarms.ringing && !app->finished && now >= app->reminder_until_ms;
    if (carousel_drag.direct && (!carousel_drag.active || moving_between_rasters))
        CarouselRasterStop();
    // Снимки переживают вход с лица и штатные смены вкладок, затем снова проверяются.
    if (moving_between_rasters)
        return;
    if (carousel_drag.direct && carousel_drag.active) {
        if (!CarouselRasterMatches(now, true)) {
#ifdef PETBOX_AUDIO_DIAG
            CarouselRasterReportMiss(false, now, player_cover_revision);
#endif
            CarouselRasterStop();
            return;
        }
        bool progress = (page == PLAYER || carousel_drag.next == PLAYER) && CarouselRasterPlayerChanged();
        if (progress || carousel_raster.distance != carousel_drag.distance || Display_DirectPending()) {
            lv_obj_update_layout(PageScreen(page));
            if (Display_DirectFrame(CarouselRasterFill, CarouselRasterOverlay))
                carousel_raster.distance = carousel_drag.distance;
            else
                CarouselRasterStop();
        }
        return;
    }
    if (touch.down || carousel_drag.active || screen_loading)
        return;
    if (carousel_raster.preparing) {
        bool more = CarouselCache_Step();
        if (carousel_raster.preparing_page < 0)
            carousel_raster.preparing = more && !CarouselCache_Ready();
        else
            carousel_raster.preparing = more && !CarouselCache_PageReady((unsigned)carousel_raster.preparing_page);
        if (!carousel_raster.preparing) {
            carousel_raster.retry_at = now + 1000;
            carousel_raster.preparing_page = -1;
        }
        return;
    }
    if (!CarouselCache_Initialized() && now >= carousel_raster.retry_at && CarouselRasterAllowed(now)) {
        // Все три снимка готовятся до первого вертикального жеста.
        // Новый экран создаётся отдельным шагом, снимок не увеличивает эту паузу.
        if (!pages[CLOCK].root) {
            Build(CLOCK);
            carousel_raster.retry_at = now + 100;
            return;
        }
        if (!pages[PLAYER].root) {
            Build(PLAYER);
            carousel_raster.retry_at = now + 100;
            return;
        }
        if (!pages[SETTINGS_HOME].root) {
            Build(SETTINGS_HOME);
            carousel_raster.retry_at = now + 100;
            return;
        }
        carousel_raster.retry_at = now + 5000;
        carousel_raster.preparing = CarouselRasterPrepare(now);
        carousel_raster.preparing_page = -1;
        return;
    }
    if (!CarouselCache_Initialized())
        return;
    // Полученная обложка обновляет снимок плеера до следующего касания.
    uint64_t cover = app->audio.music_cover_revision;
    const CarouselRasterSnapshot_t *player = &carousel_raster.snapshots[CarouselRasterPageIndex(PLAYER)];
    if (pages[PLAYER].root && cover && player->valid && player->cover == cover &&
        player->loaded_cover != cover && now >= carousel_raster.cover_check_at &&
        CarouselRasterAllowed(now) && CarouselRasterPageAllowed(PLAYER, now)) {
        carousel_raster.cover_check_at = now + 500;
        RefreshPlayerCover(cover, false);
        if (player_cover_revision == cover) {
            carousel_raster.retry_at = now + 5000;
            if (!CarouselRasterRefreshPage(PLAYER, now)) {
                carousel_raster.preparing = false;
                carousel_raster.retry_at = now + 1000;
            }
            return;
        }
    }
    // В свободном цикле готовится максимум одна маска. Изменённый текст до её готовности рисует LVGL.
    static int64_t next_text_check;
    if (now >= next_text_check && !sleep_clock_visible && (page == FACE || IsUtility(page))) {
        next_text_check = now + 100;
        lv_obj_t *objects[] = {carousel_raster.scrolling[0], carousel_raster.scrolling[1],
            face_track.object, face_artist.object};
        for (unsigned index = 0; index < CAROUSEL_CACHE_LABEL_COUNT; ++index)
            if (CarouselCache_PrepareLabel(index, objects[index]))
                return;
    }
    if (now < carousel_raster.retry_at || !CarouselRasterAllowed(now))
        return;

    // Сначала обновляется текущая страница, затем остальные растр-страницы по одной.
    const Page_t order[] = {page, CLOCK, PLAYER, SETTINGS_HOME};
    for (unsigned item = 0; item < sizeof(order) / sizeof(*order); ++item) {
        Page_t id = order[item];
        if (!IsUtility(id) || !CarouselRasterPageAllowed(id, now) || CarouselRasterPageMatches(id, now, true))
            continue;
        carousel_raster.retry_at = now + 5000;
        if (!CarouselRasterRefreshPage(id, now)) {
            carousel_raster.preparing = false;
            carousel_raster.retry_at = now + 1000;
        }
        return;
    }
}

/* Обе вкладки возвращаются в свои оболочки перед штатной сменой экрана. */
static void CarouselDragReset(void)
{
    if (!carousel_drag.active)
        return;
    CarouselRasterStop();
    lv_anim_del(&carousel_drag, CarouselDragPosition);
    Page_t adjacent = carousel_drag.next;
    lv_obj_t *current_root = pages[page].root;
    lv_obj_t *adjacent_root = pages[adjacent].root;
    if (carousel_drag.blend) {
        lv_obj_set_style_bg_opa(current_root, LV_OPA_COVER, 0);
        lv_obj_set_style_bg_img_opa(current_root, LV_OPA_COVER, 0);
        lv_obj_set_style_bg_opa(adjacent_root, LV_OPA_COVER, 0);
        lv_obj_set_style_bg_img_opa(adjacent_root, LV_OPA_COVER, 0);
        carousel_drag.blend = false;
        lv_obj_t *screen = PageScreen(page);
        lv_obj_remove_event_cb(screen, CarouselBackgroundDraw);
        lv_obj_remove_event_cb(screen, CarouselBackgroundCover);
        lv_obj_set_style_bg_opa(screen, LV_OPA_COVER, 0);
    }
    lv_obj_set_parent(adjacent_root, PageScreen(adjacent));
    lv_obj_set_y(adjacent_root, 0);
    lv_obj_set_y(current_root, 0);
    carousel_drag.active = carousel_drag.settling = carousel_drag.commit = false;
#ifdef PETBOX_AUDIO_DIAG
    Performance_ProbeMotion(false);
#endif
    CarouselDotsSelect(page, false);
}

static void CarouselDragSettled(lv_anim_t *animation)
{
    (void)animation;
    if (carousel_drag.commit)
        target = carousel_drag.next;
    else {
        CarouselDragReset();
        if (page == CLOCK)
            Refresh(CLOCK, App_Now(), false);
    }
}

static bool CarouselFastRelease(const TouchGesture_t *trace, int direction, uint32_t now)
{
    return Gesture_ReleaseSpeedY(trace, now, CAROUSEL_SPEED_WINDOW_MS) * direction >= CAROUSEL_FLING_PX_S;
}

static void WeatherShape(lv_draw_ctx_t *context, int x, int y, int width, int height,
                         int radius, uint32_t color, unsigned scale)
{
    lv_draw_rect_dsc_t fill;
    lv_draw_rect_dsc_init(&fill);
    fill.bg_color = MediaTone(color);
    fill.bg_opa = LV_OPA_COVER;
    fill.radius = radius * scale / 100u;
    lv_area_t area = {x, y, x + width * scale / 100u - 1, y + height * scale / 100u - 1};
    lv_draw_rect(context, &fill, &area);
}

static void DrawPartlyCloudy(lv_draw_ctx_t *context, lv_point_t center, unsigned scale)
{
    const int left = center.x - 32 * (int)scale / 100;
    const int top = center.y - 26 * (int)scale / 100;
    static const int rays[][4] = { {38, 4, 38, 10}, {55, 24, 62, 24}, {52, 11, 57, 6} }; // Начало и конец луча
    lv_draw_line_dsc_t line;
    lv_draw_line_dsc_init(&line);
    line.color = MediaTone(MEDIA_HUG);
    line.width = 3 * scale / 100u;
    line.round_start = line.round_end = true;
    for (unsigned index = 0; index < sizeof(rays) / sizeof(*rays); ++index) {
        lv_point_t from = {left + rays[index][0] * scale / 100u, top + rays[index][1] * scale / 100u};
        lv_point_t to = {left + rays[index][2] * scale / 100u, top + rays[index][3] * scale / 100u};
        lv_draw_line(context, &line, &from, &to);
    }
    static const struct {
        unsigned x, y, width, height, radius;
        uint32_t color;
    } layers[] = {
        {25, 13, 26, 26, 13, MEDIA_HUG}, {3, 27, 38, 21, 11, MEDIA_TEXT},
        {11, 19, 23, 23, 12, MEDIA_TEXT}, {6, 30, 32, 15, 8, MEDIA_BACKGROUND},
        {14, 22, 17, 18, 9, MEDIA_BACKGROUND}
    }; // Солнце, контур облака и его внутренняя часть
    for (unsigned index = 0; index < sizeof(layers) / sizeof(*layers); ++index)
        WeatherShape(context, left + layers[index].x * scale / 100u, top + layers[index].y * scale / 100u,
            layers[index].width, layers[index].height, layers[index].radius, layers[index].color, scale);
}

static void DrawDesignWeather(lv_event_t *event)
{
    lv_area_t box;
    lv_obj_get_coords(lv_event_get_target(event), &box);
    lv_point_t center = {(box.x1 + box.x2 + 1) / 2, (box.y1 + box.y2 + 1) / 2};
    unsigned scale = (unsigned)(uintptr_t)lv_event_get_user_data(event);
    if (!scale)
        scale = design_weather_morph_scale;
    if (design_weather_code == 2)
        DrawPartlyCloudy(lv_event_get_draw_ctx(event), center, scale);
    else
        WeatherScreen_DrawIcon(lv_event_get_draw_ctx(event), center, design_weather_code, scale * 4 / 5u);
}

static lv_obj_t *DesignWeather(lv_obj_t *parent, int x, int y, int size, unsigned scale)
{
    lv_obj_t *icon = MediaShape(parent, x - size / 2, y - size / 2, size, size, 0, MEDIA_BACKGROUND);
    lv_obj_set_style_bg_opa(icon, LV_OPA_TRANSP, 0);
    lv_obj_add_event_cb(icon, DrawDesignWeather, LV_EVENT_DRAW_MAIN_END, (void *)(uintptr_t)scale);
    return icon;
}

static void BuildDesignedClock(View_t *view)
{
    for (unsigned index = 0; index < 2; ++index) {
        clock_panels[index] = MediaShape(view->root, 0, 0, 360, 251, 0, MEDIA_BACKGROUND);
        lv_obj_set_style_bg_opa(clock_panels[index], LV_OPA_TRANSP, 0);
    }
    lv_obj_t *clock = clock_panels[0], *weather = clock_panels[1];
    view->detail.object = DesignLabel(clock, 180, 64, 250, "", &petbox_ui_title_font, MEDIA_TEXT);
    DesignDigitsBuild(clock, clock_digits);
    view->value.object = DesignLabel(clock, 180, 145, 260, "", &petbox_ui_title_font, MEDIA_TEXT);
    clock_weather_icons[0] = DesignWeather(clock, 145, 218, 66, 100);
    clock_weather_values[0].object = DesignLabel(clock, 222, 220, 102, "", &petbox_ui_temperature_font, MEDIA_TEXT);

    clock_small_time.object = DesignLabel(weather, 180, 59, 116, "", &petbox_ui_title_font, MEDIA_TEXT);
    clock_city.object = DesignLabel(weather, 180, 95, 282, "", &petbox_ui_font, MEDIA_MUTED);
    lv_obj_set_height(clock_city.object, petbox_ui_font.line_height);
    lv_label_set_long_mode(clock_city.object, LV_LABEL_LONG_DOT);
    clock_weather_icons[1] = DesignWeather(weather, 120, 149, 94, 142);
    clock_weather_values[1].object = DesignLabel(weather, 218, 150, 156, "", &petbox_ui_weather_font, MEDIA_TEXT);
    clock_condition.object = DesignLabel(weather, 180, 199, 282, "", &petbox_ui_font, MEDIA_MUTED);
    clock_apparent.object = DesignLabel(weather, 180, 231, 248, "", &petbox_ui_font, MEDIA_TEXT);
    lv_obj_set_style_opa(weather, LV_OPA_TRANSP, 0);
    Visible(weather, false);
    clock_morph_icon = DesignWeather(view->root, 145, 218, 94, 0);
    clock_morph_temp.object = DesignLabel(view->root, 220, 220, 156, "", &petbox_ui_number_font, MEDIA_TEXT);
    DesignDigitsBuild(view->root, clock_morph_digits);
    Visible(clock_morph_icon, false);
    Visible(clock_morph_temp.object, false);
    for (unsigned index = 0; index < 5; ++index)
        Visible(clock_morph_digits[index], false);

    DesignShortcut(view->root, 122, 140, &alarm_icon, &alarm_text, GO_ALARMS);
    DesignShortcut(view->root, 256, 110, &timer_icon, &timer_text, OPEN_TIMER);
    clock_alarm_button = lv_obj_get_child(view->root, -2);
    clock_timer_button = lv_obj_get_child(view->root, -1);
}

static lv_obj_t *ClockOption(View_t *view, int y, const char *name, Label_t *value, Action_t action)
{
    lv_obj_t *row = DesignClick(view->root, 68, y - 22, 224, 44, 18, MEDIA_SURFACE, action);
    DesignLabel(row, 52, 22, 100, name, &petbox_ui_font, MEDIA_MUTED);
    value->object = DesignLabel(row, 157, 22, 130, "", &petbox_ui_font, MEDIA_TEXT);
    return row;
}

static void BuildClockOptions(View_t *view, bool modes)
{
    DesignLabel(view->root, 180, 53, 230, modes ? "Режим часов" : "Вид часов", &petbox_ui_title_font, MEDIA_TEXT);
    if (modes) {
        static const lv_img_dsc_t *const names[] = { &clock_time_mode, &clock_weather_mode, &clock_alternate_mode };
        static const lv_img_dsc_t *const details[] = {
            &clock_mode_time_caption, &clock_mode_weather_caption, &clock_mode_alternate_caption
        };
        for (unsigned index = 0; index < 3; ++index) {
            lv_obj_t *row = DesignClick(view->root, 62, 95 + (int)index * 66, 236, 56, 19, MEDIA_SURFACE,
                (Action_t)(SELECT_CLOCK_TIME + index));
            clock_option_rows[index] = row;
            MediaStyle(row, MEDIA_SELECTED, LV_STYLE_BG_COLOR, LV_STATE_CHECKED);
            MediaMask(row, 118, 18, names[index], MEDIA_TEXT);
            MediaMask(row, 118, 39, details[index], MEDIA_MUTED);
            MediaMask(row, 215, 18, &selected_source_icon, MEDIA_ACCENT);
        }
        return;
    }
    clock_preview_value.object = DesignLabel(view->root, 180, 106, 180, "", &petbox_ui_counter_font, MEDIA_TEXT);
    clock_preview_temp.object = DesignLabel(view->root, 254, 108, 88, "", &petbox_ui_temperature_font, MEDIA_TEXT);
    clock_options_mode = ClockOption(view, 188, "Режим", &clock_mode_value, OPEN_CLOCK_MODES);
    clock_options_preview = ClockOption(view, 261, "Интервал", &clock_interval_value, MORE);
    clock_new_location = lv_obj_get_parent(lv_obj_get_parent(DesignTextButton(view->root, 180, 293, 192,
        "Место для погоды", CLOCK_WEATHER_LOCATION)));
}

/* Итоговая яркость сохраняется один раз при завершении жеста. */
static void FinishLightDrag(void)
{
    int delta = lv_slider_get_value(light_slider) - (int)Setting_Value(&app->settings, SET_LIGHT);
    light_drag = false;
    if (delta)
        App_Adjust(app, SET_LIGHT, delta);
}

unsigned Ui_BacklightLevel(void)
{
    unsigned level = light_drag ? (unsigned)lv_slider_get_value(light_slider) : Setting_Value(&app->settings, SET_LIGHT);
    if (startup_panel && level) {
        unsigned elapsed = (unsigned)LV_MAX(0, App_Now() - startup_at_ms);
        level = LV_MAX(1, level * StartupSmooth(elapsed, STARTUP_LIGHT_MS) / STARTUP_FRACTION);
    }
    return level;
}

static void LightSliderChange(lv_event_t *event)
{
    if (lv_event_get_code(event) == LV_EVENT_VALUE_CHANGED) {
        if (screen_loading)
            return;
        light_drag = true;
    } else if (light_drag)
        FinishLightDrag();
    next_frame = 0;
}

/* Итог жеста сохраняется при отпускании или при уходе с экрана. */
static void FinishVolumeDrag(void)
{
    int percent = lv_slider_get_value(volume_drag) * VOLUME_LEVEL_STEP;
    volume_drag = NULL;
    int delta = percent - (int)Setting_Value(&app->settings, SET_VOLUME);
    if (delta) {
        App_Adjust(app, SET_VOLUME, delta);
        Audio_Command(AUDIO_NOTICE, percent);
    }
}

/* Звук меняется на ходу. */
static void VolumeSliderChange(lv_event_t *event)
{
    lv_obj_t *slider = lv_event_get_target(event);
    if (lv_event_get_code(event) == LV_EVENT_VALUE_CHANGED) {
        if (screen_loading)
            return;
        volume_drag = slider;
        Audio_PreviewVolume(lv_slider_get_value(slider) * VOLUME_LEVEL_STEP);
    }
    else if (volume_drag == slider)
        FinishVolumeDrag();
    next_frame = 0;
}

static lv_obj_t *BuildLevel(View_t *view, Setting_t field, Label_t *value, int y)
{
    DesignLabel(view->root, 180, y, 180, field == SET_LIGHT ? "Яркость" : "Громкость",
        &petbox_ui_font, MEDIA_MUTED);
    value->object = DesignLabel(view->root, 180, y + 34, 160, "", &petbox_ui_number_font, MEDIA_TEXT);
    lv_obj_t *slider = lv_slider_create(view->root);
    lv_obj_remove_style_all(slider);
    /* Длинная шкала проходит около центра с запасом для ручки у краёв. */
    lv_obj_set_size(slider, 300, 8);
    lv_obj_set_pos(slider, 30, y + 74);
    lv_obj_set_ext_click_area(slider, 17);
    lv_obj_set_style_radius(slider, LV_RADIUS_CIRCLE, LV_PART_MAIN);
    lv_obj_set_style_radius(slider, LV_RADIUS_CIRCLE, LV_PART_INDICATOR);
    lv_obj_set_style_radius(slider, LV_RADIUS_CIRCLE, LV_PART_KNOB);
    lv_obj_set_style_pad_all(slider, 8, LV_PART_KNOB);
    MediaStyle(slider, MEDIA_TRACK, LV_STYLE_BG_COLOR, LV_PART_MAIN);
    MediaStyle(slider, MEDIA_ACCENT, LV_STYLE_BG_COLOR, LV_PART_INDICATOR);
    MediaStyle(slider, MEDIA_ACCENT, LV_STYLE_BG_COLOR, LV_PART_KNOB);
    lv_obj_set_style_bg_opa(slider, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_bg_opa(slider, LV_OPA_COVER, LV_PART_INDICATOR);
    lv_obj_set_style_bg_opa(slider, LV_OPA_COVER, LV_PART_KNOB);
    if (field == SET_VOLUME) {
        lv_slider_set_range(slider, 0, VOLUME_LEVEL_MAX);
        lv_obj_add_event_cb(slider, VolumeSliderChange, LV_EVENT_VALUE_CHANGED, NULL);
        lv_obj_add_event_cb(slider, VolumeSliderChange, LV_EVENT_RELEASED, NULL);
        lv_obj_add_event_cb(slider, VolumeSliderChange, LV_EVENT_PRESS_LOST, NULL);
    } else {
        lv_slider_set_range(slider, Setting_Min(field), Setting_Max(field));
        lv_obj_add_event_cb(slider, LightSliderChange, LV_EVENT_VALUE_CHANGED, NULL);
        lv_obj_add_event_cb(slider, LightSliderChange, LV_EVENT_RELEASED, NULL);
        lv_obj_add_event_cb(slider, LightSliderChange, LV_EVENT_PRESS_LOST, NULL);
    }
    return slider;
}

static lv_obj_t *DesignSettingSwitch(View_t *view, int y, const char *caption, Action_t action)
{
    DesignLabel(view->root, 136, y, 160, caption, &petbox_ui_font, MEDIA_TEXT);
    lv_obj_t *target = DesignClick(view->root, 223, y - 13, 46, 26, 13, MEDIA_TRACK, action);
    lv_obj_set_ext_click_area(target, 8);
    MediaStyle(target, MEDIA_ACCENT, LV_STYLE_BG_COLOR, LV_STATE_CHECKED);
    lv_obj_t *knob = MediaShape(target, 2, 3, 20, 20, 10, MEDIA_TEXT);
    MediaStyle(knob, MEDIA_ON_ACCENT, LV_STYLE_BG_COLOR, LV_STATE_CHECKED);
    return target;
}

static void RefreshSettingSwitch(lv_obj_t *target, bool active)
{
    lv_obj_t *knob = lv_obj_get_child(target, 0);
    if (active) {
        lv_obj_add_state(target, LV_STATE_CHECKED);
        lv_obj_add_state(knob, LV_STATE_CHECKED);
    } else {
        lv_obj_clear_state(target, LV_STATE_CHECKED);
        lv_obj_clear_state(knob, LV_STATE_CHECKED);
    }
    lv_obj_set_x(knob, active ? 24 : 2);
}

static Label_t DesignPetOption(View_t *view, int x, int y, const char *caption, Action_t action)
{
    lv_obj_t *card = DesignClick(view->root, x - 60, y - 29, 120, 59, 20, MEDIA_SELECTED, action);
    DesignLabel(card, 60, 18, 116, caption, &petbox_ui_font, MEDIA_TEXT);
    return (Label_t){ .object = DesignLabel(card, 60, 40, 116, "", &petbox_ui_caption_font, MEDIA_MUTED) };
}

static void RefreshLevel(lv_obj_t *slider, Label_t *value, Setting_t field)
{
    bool pressed = lv_obj_has_state(slider, LV_STATE_PRESSED);
    unsigned current = Setting_Value(&app->settings, field);
    if (field == SET_VOLUME)
        current = Setting_VolumeLevel(current);
    if (pressed)
        current = lv_slider_get_value(slider);
    else
        lv_slider_set_value(slider, current, LV_ANIM_OFF);
    Ui_Text(value, field == SET_VOLUME ? "%u" : "%u%%", current);
}

/* Входы в настройки размещены на двух широких хордах круга. */
static void DesignTemperature(Label_t *label, int deci_c, const char *prefix)
{
    unsigned magnitude = (abs(deci_c) + 5) / 10;
    Ui_Text(label, "%s%s%u°", prefix, deci_c < 0 && magnitude ? "−" : "", magnitude);
}

static void DesignMenuIcon(lv_obj_t *parent, UiMenuIcon_t icon, uint32_t color)
{
    lv_obj_t *image = Ui_MenuIcon(parent, icon, MediaTone(color));
    lv_obj_remove_local_style_prop(image, LV_STYLE_IMG_RECOLOR, 0);
    MediaStyle(image, color, LV_STYLE_IMG_RECOLOR, 0);
}

static void SettingsCategory(View_t *view, int x, int y, UiMenuIcon_t icon, const char *name, Action_t action)
{
    lv_obj_t *target = DesignClick(view->root, x - 68, y - 34, 136, 104, 0, MEDIA_BACKGROUND, action);
    lv_obj_set_style_bg_opa(target, LV_OPA_TRANSP, 0);
    lv_obj_t *circle = MediaShape(target, 34, 0, 68, 68, 34, MEDIA_SELECTED);
    DesignMenuIcon(circle, icon, MEDIA_TEXT);
    DesignLabel(target, 68, 82, 136, name, &petbox_ui_font, MEDIA_TEXT);
}

/* Таймер хранит секунды, колёса только меняют представление длительности. */
static void TimerWheelChanged(lv_event_t *event)
{
    (void)event;
    unsigned seconds = 60u * lv_roller_get_selected(timer_rolls[0]) + lv_roller_get_selected(timer_rolls[1]);
    App_DurationSeconds(app, LV_CLAMP(1u, seconds, 10800u));
    next_frame = 0;
}

static void BuildTimerWheel(lv_obj_t *root, unsigned index, int x, unsigned count)
{
    timer_rolls[index] = ValueWheel_Create(root, 0, count, x, 186, false);
    lv_obj_add_event_cb(timer_rolls[index], TimerWheelChanged, LV_EVENT_VALUE_CHANGED, NULL);
}

static void WheelTick(void)
{
    if (!app->settings.dnd)
        Audio_Command(AUDIO_CHIME, SOUND_WHEEL_TICK);
}

static void BuildClockIntervals(View_t *view)
{
    DesignLabel(view->root, 180, 53, 230, "Интервалы", &petbox_ui_title_font, MEDIA_TEXT);
    DesignLabel(view->root, 126, 111, 90, "Часы", &petbox_ui_font, MEDIA_TEXT);
    DesignLabel(view->root, 234, 111, 90, "Погода", &petbox_ui_font, MEDIA_TEXT);
    for (unsigned index = 0; index < 2; ++index) {
        int x = 126 + 108 * index;
        MediaShape(view->root, x - 42, 158, 84, 46, 22, MEDIA_SELECTED);
        clock_intervals[index] = ValueWheel_Create(view->root, CLOCK_INTERVAL_MIN,
            CLOCK_INTERVAL_MAX - CLOCK_INTERVAL_MIN + 1, x, 181, false);
    }
    DesignLabel(view->root, 180, 246, 122, "секунды", &petbox_ui_font, MEDIA_MUTED);
    lv_obj_t *done = DesignClick(view->root, 114, 272, 132, 44, 22, MEDIA_ACCENT, ACTION);
    DesignLabel(done, 66, 22, 126, "Готово", &petbox_ui_title_font, MEDIA_ON_ACCENT);
}

static lv_obj_t *ClockZoneStep(int x, int y, const char *text, Action_t action)
{
    lv_obj_t *button = MediaShape(zone_panel, x - 22, y - 20, 44, 40, 20, MEDIA_SURFACE);
    lv_obj_add_flag(button, LV_OBJ_FLAG_CLICKABLE);
    DesignLabel(button, 22, 20, 38, text, &petbox_ui_title_font, MEDIA_TEXT);
    lv_obj_add_event_cb(button, DateStep, LV_EVENT_SHORT_CLICKED, (void *)(intptr_t)action);
    lv_obj_add_event_cb(button, DateStep, LV_EVENT_LONG_PRESSED, (void *)(intptr_t)action);
    lv_obj_add_event_cb(button, DateStep, LV_EVENT_LONG_PRESSED_REPEAT, (void *)(intptr_t)action);
    return button;
}

static lv_obj_t *ClockZoneSegment(lv_obj_t *root, int x, const char *text, Action_t action)
{
    lv_obj_t *button = DesignClick(root, x, 3, 104, 32, 16, MEDIA_SURFACE, action);
    MediaStyle(button, MEDIA_SELECTED, LV_STYLE_BG_COLOR, LV_STATE_CHECKED);
    DesignLabel(button, 52, 16, 100, text, &petbox_ui_font, MEDIA_TEXT);
    return button;
}

static void ClockEditorLink(lv_obj_t *root, const char *text)
{
    lv_obj_t *button = DesignClick(root, 91, 254, 178, 32, 16, MEDIA_SURFACE, NEXT);
    DesignLabel(button, 89, 16, 174, text, &petbox_ui_font, MEDIA_TEXT);
}

static void BuildClockEditor(View_t *view)
{
    enum { DATE_Y = 109, TIME_Y = 207, WHEEL_HEIGHT = 96 };
    static const struct {
        int x, y, width;          // Центр и ширина колеса, пиксели
        unsigned minimum, count; // Первое значение и число строк
    } wheels[DATE_FIELDS] = {
        [DATE_DAY] = {90, DATE_Y, 68, 1, 31}, [DATE_MONTH] = {166, DATE_Y, 68, 1, 12},
        [DATE_YEAR] = {260, DATE_Y, 106, 2000, 100},
        [DATE_HOUR] = {132, TIME_Y, 78, 0, 24}, [DATE_MINUTE] = {228, TIME_Y, 78, 0, 60},
    };
    date_panel = MediaShape(view->root, 0, 0, 360, 360, 0, MEDIA_BACKGROUND);
    DesignLabel(date_panel, 180, 44, 192, "Дата и время", &petbox_ui_title_font, MEDIA_TEXT);
    for (unsigned index = 0; index < DATE_FIELDS; ++index) {
        int x = wheels[index].x, y = wheels[index].y, width = wheels[index].width;
        MediaShape(date_panel, x - width / 2, y - 22, width, 44, 20, MEDIA_SELECTED);
        lv_obj_t *wheel = date_wheels[index] = ValueWheel_Create(date_panel, wheels[index].minimum,
            wheels[index].count, x, y, false);
        lv_obj_set_size(wheel, width, WHEEL_HEIGHT);
        lv_obj_set_pos(wheel, x - width / 2, y - WHEEL_HEIGHT / 2);
        lv_obj_add_event_cb(wheel, DateWheelChanged, LV_EVENT_VALUE_CHANGED, (void *)(uintptr_t)index);
    }
    DesignLabel(date_panel, 128, DATE_Y, 8, ".", &petbox_ui_font, MEDIA_MUTED);
    DesignLabel(date_panel, 205, DATE_Y, 8, ".", &petbox_ui_font, MEDIA_MUTED);
    DesignLabel(date_panel, 180, TIME_Y, 12, ":", &petbox_ui_title_font, MEDIA_TEXT);
    ClockEditorLink(date_panel, "Часовой пояс");

    zone_panel = MediaShape(view->root, 0, 0, 360, 360, 0, MEDIA_BACKGROUND);
    DesignLabel(zone_panel, 180, 54, 210, "Часовой пояс", &petbox_ui_title_font, MEDIA_TEXT);
    lv_obj_t *segments = MediaShape(zone_panel, 72, 87, 216, 38, 19, MEDIA_SURFACE);
    clock_city_button = ClockZoneSegment(segments, 3, "По городу", CLOCK_ZONE_CITY);
    clock_manual_button = ClockZoneSegment(segments, 109, "Вручную", CLOCK_ZONE_MANUAL);
    view->value.object = DesignLabel(zone_panel, 180, 159, 148, "", &petbox_ui_title_font, MEDIA_TEXT);
    view->detail.object = DesignLabel(zone_panel, 180, 193, 196, "", &petbox_ui_font, MEDIA_MUTED);
    clock_minus = ClockZoneStep(77, 159, "-", LESS);
    clock_plus = ClockZoneStep(283, 159, "+", MORE);
    View_t zone_view = { .root = zone_panel };
    clock_auto_button = DesignSettingSwitch(&zone_view, 226, "Автовремя", CLOCK_AUTO);
    ClockEditorLink(zone_panel, "Дата и время");
    lv_obj_add_flag(zone_panel, LV_OBJ_FLAG_HIDDEN);

    lv_obj_t *apply = DesignClick(view->root, 101, 293, 158, 42, 21, MEDIA_ACCENT, ACTION);
    DesignLabel(apply, 79, 21, 148, "Применить", &petbox_ui_title_font, MEDIA_ON_ACCENT);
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
    if (IsUtility(id)) {
        view->screen = lv_obj_create(NULL);
        lv_obj_remove_style_all(view->screen);
        Ui_ThemeStyle(view->screen, UI_TONE_SCREEN, LV_PART_MAIN);
        lv_obj_set_style_bg_opa(view->screen, LV_OPA_COVER, 0);
    }
    view->root = lv_obj_create(view->screen);
    lv_obj_add_event_cb(PageScreen(id), ScreenLoaded, LV_EVENT_SCREEN_LOADED, NULL);
    lv_obj_remove_style_all(view->root);
    Ui_ThemeStyle(view->root, UI_TONE_SCREEN, LV_PART_MAIN);
    lv_obj_set_style_bg_opa(view->root, LV_OPA_COVER, 0);
    lv_obj_set_style_text_font(view->root, &petbox_font, 0);
    lv_obj_clear_flag(view->root, LV_OBJ_FLAG_SCROLLABLE);
    if (id == CLOCK || id == CLOCK_PREFS_PAGE || id == CLOCK_MODE_PAGE || id == CLOCK_INTERVAL_PAGE || id == TIMER ||
        id == PLAYER || id == PLAYER_SOUND || id == SETTINGS_HOME || id == SETTINGS_PET ||
        id == SETTINGS_SOUND || id == CONNECTIONS || id == SETTINGS_DEVICE) {
        lv_obj_remove_style_all(view->root);
        MediaStyle(view->root, MEDIA_BACKGROUND, LV_STYLE_BG_COLOR, 0);
        lv_obj_set_style_bg_opa(view->root, LV_OPA_COVER, 0);
        lv_obj_set_style_text_font(view->root, &petbox_ui_font, 0);
    }
    if (view->screen) {
        lv_obj_set_size(view->root, 360, CAROUSEL_HEIGHT);
        lv_obj_clear_flag(view->screen, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_clear_flag(view->root, LV_OBJ_FLAG_SCROLLABLE);
    }
    if (id == SETTINGS_HOME) {
        DesignLabel(view->root, 180, 52, 220, "Настройки", &petbox_ui_title_font, MEDIA_TEXT);
        SettingsCategory(view, 110, 112, UI_ICON_PET, "Питомец", OPEN_PET);
        SettingsCategory(view, 246, 112, UI_ICON_SOUND, "Звук", OPEN_SOUND);
        SettingsCategory(view, 110, 225, UI_ICON_WIFI, "Подключение", OPEN_CONNECTION);
        SettingsCategory(view, 246, 225, UI_ICON_DEVICE, "Устройство", OPEN_DEVICE);
        return;
    }
    if (id == SETTINGS_PET) {
        DesignLabel(view->root, 180, 53, 220, "Питомец", &petbox_ui_title_font, MEDIA_TEXT);
        /* Имя стоит на оси экрана, остальные настройки образуют два ровных ряда. */
        lv_obj_t *name = DesignClick(view->root, 74, 84, 212, 56, 22, MEDIA_SELECTED, GO_PET_NAME);
        DesignLabel(name, 106, 15, 196, "Имя", &petbox_ui_caption_font, MEDIA_MUTED);
        view->action.object = DesignLabel(name, 106, 36, 196, "", &petbox_ui_name_font, MEDIA_TEXT);
        lv_label_set_long_mode(view->action.object, LV_LABEL_LONG_SCROLL_CIRCULAR);
        lv_obj_t *palette = DesignClick(view->root, 53, 153, 120, 59, 20, MEDIA_SELECTED, GO_PALETTE);
        DesignLabel(palette, 60, 18, 116, "Палитра", &petbox_ui_font, MEDIA_TEXT);
        MediaMask(palette, 60, 40, &palette_icon, MEDIA_ACCENT);
        pet_gender_value = DesignPetOption(view, 247, 182, "Пол", OPEN_GENDER);
        pet_character_value = DesignPetOption(view, 113, 254, "Характер", OPEN_CHARACTER);
        pet_sleep_value = DesignPetOption(view, 247, 254, "Сон через", OPEN_SLEEP);
        return;
    }
    if (id == SETTINGS_SOUND) {
        DesignLabel(view->root, 180, 53, 220, "Звук", &petbox_ui_title_font, MEDIA_TEXT);
        sound_slider = BuildLevel(view, SET_VOLUME, &sound_value, 95);
        settings_switch[0] = DesignSettingSwitch(view, 215, "Звуки питомца", OPEN_SOUNDS);
        settings_switch[1] = DesignSettingSwitch(view, 255, "Не беспокоить", OPEN_DND);
        DesignTextButton(view->root, 180, 305, 154, "Тихие часы", GO_NIGHT);
        return;
    }
    if (id == SETTINGS_DEVICE) {
        DesignLabel(view->root, 180, 53, 220, "Устройство", &petbox_ui_title_font, MEDIA_TEXT);
        light_slider = BuildLevel(view, SET_LIGHT, &light_value, 90);
        DesignTextButton(view->root, 180, 217, 180, "Дата и время", GO_EDIT);
        DesignTextButton(view->root, 180, 260, 154, "Сведения", GO_DEVICE);
        DesignTextButton(view->root, 180, 305, 154, "Знакомство", REPLAY_WELCOME);
        return;
    }
    if (id == PLAYER_SOUND) {
        DesignLabel(view->root, 180, 53, 220, "Плеер", &petbox_ui_title_font, MEDIA_TEXT);
        music_slider = BuildLevel(view, SET_VOLUME, &music_value, 91);
        lv_obj_t *source = DesignClick(view->root, 59, 193, 242, 44, 18, MEDIA_SURFACE, CYCLE_PLAYER_SOURCE);
        lv_obj_t *source_content = lv_obj_create(source);
        lv_obj_remove_style_all(source_content);
        lv_obj_clear_flag(source_content, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_set_size(source_content, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
        lv_obj_set_flex_flow(source_content, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(source_content, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_set_style_pad_column(source_content, 9, LV_PART_MAIN);
        lv_obj_center(source_content);
        player_source_icon = lv_img_create(source_content);
        MediaStyle(player_source_icon, MEDIA_TEXT, LV_STYLE_IMG_RECOLOR, LV_PART_MAIN);
        player_source_value.object = lv_label_create(source_content);
        MediaLabel(player_source_value.object, &petbox_ui_font, MEDIA_TEXT);
        player_backdrop_switch = DesignSettingSwitch(view, 272, "Фон по обложке", TOGGLE_PLAYER_BACKDROP);
        return;
    }
    if (id == WELCOME_PAGE) {
        WelcomeScreen_Build(view->root, ChooseWelcome);
        return;
    }
    if (id == FACE)
        return;
    if (id == MESSAGE_HISTORY) {
        MessageHistory_Build(view->root, NewHistoryMessage, Audio_RequestMessageHistory, OpenHistoryEntry,
            DeleteHistoryEntry, MessageService_SetConsent, SendHistoryEvent);
        MessageHistory_VoiceActions(StopHistoryVoice, ReplyHistoryVoice);
        return;
    }
    static const char *const titles[] = { [TIMER] = "Таймер", [RECORDER] = "Диктофон",
        [SETTINGS] = "Настройки", [CONNECTIONS] = "Подключение", [DIAGNOSTICS] = "Устройство" };
    if (id == PALETTE) {
        BuildPalette(view);
        return;
    }
    if (id == ALARMS) {
        AlarmScreen_Build(view->root, app, AlarmClickAllowed);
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
        settings_welcome = lv_obj_get_parent(Button(view, 180, 262, 182, "Знакомство", REPLAY_WELCOME));
        lv_obj_set_height(settings_welcome, 37);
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
    if (id == MUSIC_LOGIN_PAGE) {
        MusicLoginScreen_Build(view->root);
        return;
    }
    if (id == REMOTE_ACCESS_PAGE) {
        RemoteAccessScreen_Build(view->root);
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
        TracksScreen_Build(view->root, TrackWindow, ChooseTrack, ChooseTrackTab, RetryTrackList);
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
        BuildDesignedClock(view);
        return;
    }
    if (id == CLOCK_PREFS_PAGE || id == CLOCK_MODE_PAGE) {
        BuildClockOptions(view, id == CLOCK_MODE_PAGE);
        return;
    }
    if (id == CLOCK_INTERVAL_PAGE) {
        BuildClockIntervals(view);
        return;
    }
    if (id == EDITOR) {
        BuildClockEditor(view);
        return;
    }
    if (id == TIMER) {
        timer_ring = lv_arc_create(view->root);
        lv_obj_remove_style_all(timer_ring);
        lv_obj_clear_flag(timer_ring, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_size(timer_ring, 336, 336);
        lv_obj_set_pos(timer_ring, 12, 12);
        lv_arc_set_rotation(timer_ring, 270);
        lv_arc_set_bg_angles(timer_ring, 0, 360);
        lv_arc_set_range(timer_ring, 0, 1000);
        lv_obj_set_style_arc_width(timer_ring, 4, LV_PART_MAIN);
        lv_obj_set_style_arc_width(timer_ring, 4, LV_PART_INDICATOR);
        MediaStyle(timer_ring, MEDIA_SELECTED, LV_STYLE_ARC_COLOR, LV_PART_MAIN);
        MediaStyle(timer_ring, MEDIA_ACCENT, LV_STYLE_ARC_COLOR, LV_PART_INDICATOR);
        lv_obj_set_style_arc_rounded(timer_ring, true, LV_PART_INDICATOR);
        view->detail.object = DesignLabel(view->root, 180, 53, 220, "", &petbox_ui_title_font, MEDIA_TEXT);
        view->value.object = DesignLabel(view->root, 180, 188, 280, "", &petbox_ui_number_font, MEDIA_TEXT);
        timer_badge = MediaShape(view->root, 154, 82, 52, 52, 26, MEDIA_SELECTED);
        MediaMask(timer_badge, 26, 26, &timer_icon, MEDIA_ACCENT);

        timer_tab_track = MediaShape(view->root, 66, 84, 228, 40, 20, MEDIA_SURFACE);
        timer_tabs[0] = DesignClick(timer_tab_track, 2, 2, 102, 36, 18, MEDIA_SELECTED, OPEN_COUNTDOWN);
        timer_tabs[1] = DesignClick(timer_tab_track, 104, 2, 122, 36, 18, MEDIA_SELECTED, OPEN_STOPWATCH);
        DesignLabel(timer_tabs[0], 51, 18, 102, "Таймер", &petbox_ui_font, MEDIA_TEXT);
        DesignLabel(timer_tabs[1], 61, 18, 122, "Секундомер", &petbox_ui_font, MEDIA_TEXT);

        timer_band = MediaShape(view->root, 96, 163, 168, 46, 22, MEDIA_SELECTED);
        BuildTimerWheel(view->root, 0, 137, 181);
        BuildTimerWheel(view->root, 1, 223, 60);
        timer_separator = DesignLabel(view->root, 180, 185, 22, ":", &petbox_ui_title_font, MEDIA_TEXT);
        timer_units[0] = DesignLabel(view->root, 137, 238, 54, "мин", &petbox_ui_font, MEDIA_MUTED);
        timer_units[1] = DesignLabel(view->root, 223, 238, 54, "сек", &petbox_ui_font, MEDIA_MUTED);
        DesignDigitsBuild(view->root, timer_digits);
        timer_control = DesignTransport(view->root, 180, 282, 60, &play_icon, true, ACTION);
        timer_stop = DesignTransport(view->root, 142, 282, 52, &stop_icon, false, SECONDARY);
        timer_primary_icon = lv_obj_get_child(timer_control.button, 0);
        timer_secondary_icon = lv_obj_get_child(timer_stop.button, 0);
        timer_reset = timer_stop.button;
        lv_obj_set_style_radius(timer_reset, LV_RADIUS_CIRCLE, 0);
        MediaStyle(timer_reset, MEDIA_ACCENT, LV_STYLE_BG_COLOR, LV_STATE_USER_1);
        MediaStyle(timer_secondary_icon, MEDIA_ON_ACCENT, LV_STYLE_IMG_RECOLOR, LV_STATE_USER_1);
        lv_obj_center(timer_secondary_icon);
        lv_obj_clear_flag(timer_secondary_icon, LV_OBJ_FLAG_CLICKABLE);
        return;
    }
    lv_obj_t *title = id == PLAYER || id == CONNECTIONS ? NULL : Ui_Label(view->root, id == RECORDER ? 50 : 40,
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
        recorder_speech = lv_obj_get_parent(Button(view, 270, 302, 54, "Речь", GO_SPEECH));
        lv_obj_add_flag(recorder_speech, LV_OBJ_FLAG_HIDDEN);
    }
    else if (id == PLAYER) {
        /* Строки и шкала используют широкую хорду с зазором до точек карусели. */
        const int content_inset = 32; // Отступ текста и шкалы слева и справа, пиксели
        const int content_width = 360 - 2 * content_inset; // Ширина текста и шкалы, пиксели
        view->value.object = DesignLabel(view->root, 180, 166, content_width, "", &petbox_ui_title_font, MEDIA_TEXT);
        lv_obj_set_height(view->value.object, petbox_ui_title_font.line_height);
        lv_label_set_long_mode(view->value.object, LV_LABEL_LONG_SCROLL);
        lv_obj_set_style_anim_speed(view->value.object, 20, LV_PART_MAIN);
        view->detail.object = DesignLabel(view->root, 180, 192, content_width, "", &petbox_ui_font, MEDIA_MUTED);
        lv_obj_set_height(view->detail.object, petbox_ui_font.line_height);
        lv_obj_set_style_anim_speed(view->detail.object, 20, LV_PART_MAIN);

        lv_obj_t *art = MediaShape(view->root, 114, 25, PLAYER_COVER_WIDTH, 124, 13, MEDIA_SELECTED);
        lv_obj_set_style_clip_corner(art, true, LV_PART_MAIN);
        player_note = DesignLabel(art, 66, 62, 132, LV_SYMBOL_AUDIO, &lv_font_montserrat_48, MEDIA_TEXT);
        player_cover = lv_img_create(art);
        lv_img_set_antialias(player_cover, true);
        lv_obj_center(player_cover);
        lv_obj_add_flag(player_cover, LV_OBJ_FLAG_HIDDEN);
        player_seek_cue = DesignLabel(view->root, 77, 87, PLAYER_SEEK_CUE_WIDTH, "",
            &petbox_ui_title_font, MEDIA_TEXT);
        Visible(player_seek_cue, false);
        player_seek_previous_cue = DesignLabel(view->root, 77, 87, PLAYER_SEEK_CUE_WIDTH, "",
            &petbox_ui_title_font, MEDIA_TEXT);
        Visible(player_seek_previous_cue, false);
        player_control = DesignTransport(view->root, 180, 255, 60, &play_icon, true, ACTION);
        /* При первом запуске кнопка может быть недоступна, кольцо остаётся контрастным. */
        lv_obj_set_style_opa(player_control.button, LV_OPA_COVER, LV_STATE_DISABLED | LV_STATE_USER_1);
        player_action_icon = lv_obj_get_child(player_control.button, 0);
        player_previous = DesignTransport(view->root, 116, 255, 50, &prev_icon, false, PREVIOUS);
        player_next = DesignTransport(view->root, 244, 255, 50, &next_icon, false, NEXT);
        player_shuffle = DesignTransport(view->root, 61, 255, 48, &shuffle_icon, false, MUSIC_SHUFFLE);
        player_repeat = DesignTransport(view->root, 299, 255, 48, &repeat_icon, false, MUSIC_REPEAT);
        player_repeat_one = MediaMask(player_repeat.button, 24, 24, &repeat_one_mark, MEDIA_TEXT);
        Visible(player_repeat_one, false);
        /* Шкала выступает за крайние кнопки, время выровнено по её краям. */
        const int time_width = 64; // Ширина подписи времени, пиксели
        player_elapsed.object = DesignLabel(view->root, content_inset + time_width / 2, 224, time_width,
            "", &petbox_ui_caption_font, MEDIA_MUTED);
        player_duration.object = DesignLabel(view->root, 360 - content_inset - time_width / 2, 224, time_width,
            "", &petbox_ui_caption_font, MEDIA_MUTED);
        lv_obj_set_style_text_align(player_elapsed.object, LV_TEXT_ALIGN_LEFT, 0);
        lv_obj_set_style_text_align(player_duration.object, LV_TEXT_ALIGN_RIGHT, 0);
        player_list_text = DesignTextButton(view->root, 180, 314, 112, "Треки", GO_TRACKS);
        player_list = lv_obj_get_parent(lv_obj_get_parent(player_list_text));

        player_progress = lv_bar_create(view->root);
        lv_obj_remove_style_all(player_progress);
        lv_obj_set_size(player_progress, content_width, 3);
        lv_obj_set_pos(player_progress, content_inset, 212);
        lv_obj_set_style_radius(player_progress, 2, LV_PART_MAIN);
        lv_obj_set_style_radius(player_progress, 2, LV_PART_INDICATOR);
        MediaStyle(player_progress, MEDIA_TRACK, LV_STYLE_BG_COLOR, LV_PART_MAIN);
        MediaStyle(player_progress, MEDIA_ACCENT, LV_STYLE_BG_COLOR, LV_PART_INDICATOR);
        lv_obj_set_style_bg_opa(player_progress, LV_OPA_COVER, LV_PART_MAIN);
        lv_obj_set_style_bg_opa(player_progress, LV_OPA_COVER, LV_PART_INDICATOR);
        lv_bar_set_range(player_progress, 0, 1000);

        /* Центральное окно лежит над всеми элементами плеера. */
        player_error_shade = MediaShape(view->root, 0, 0, 360, 360, 0, 0x000000);
        lv_obj_set_style_bg_opa(player_error_shade, LV_OPA_40, LV_PART_MAIN);
        lv_obj_t *notice = MediaShape(player_error_shade, 106, 154, 148, 52, 18, MEDIA_SELECTED);
        DesignLabel(notice, 74, 26, 132, "Ошибка", &petbox_ui_title_font, MEDIA_TEXT);
        Visible(player_error_shade, false);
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
        lv_obj_add_flag(lv_obj_get_parent(previous), LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(lv_obj_get_parent(next), LV_OBJ_FLAG_HIDDEN);
        settings_more.object = Button(view, 180, 274, 104, "Ещё", SETTINGS_MORE);
        lv_obj_add_flag(lv_obj_get_parent(settings_more.object), LV_OBJ_FLAG_HIDDEN);
    }
    else if (id == CONNECTIONS) {
        DesignLabel(view->root, 180, 53, 230, "Подключение", &petbox_ui_title_font, MEDIA_TEXT);
        connection_state.object = DesignLabel(view->root, 180, 82, 250, "", &petbox_ui_font, MEDIA_TEXT);
        connection_name.object = DesignLabel(view->root, 180, 106, 294, "", &petbox_ui_font, MEDIA_MUTED);
        lv_obj_set_height(connection_name.object, petbox_ui_font.line_height);
        lv_label_set_long_mode(connection_name.object, LV_LABEL_LONG_DOT);
        DesignTextButton(view->root, 180, 142, 228, "Wi-Fi", GO_NETWORK);
        DesignTextButton(view->root, 180, 190, 228, "Сервисы", GO_MUSIC_LOGIN);
        DesignTextButton(view->root, 180, 238, 228, "Удалённый доступ", GO_REMOTE_ACCESS);
        DesignTextButton(view->root, 180, 286, 238, "Локальное подключение", GO_NETWORK_SETUP);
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

/* Установка занимает весь экран, ход записи виден по кольцу и проценту. */
static void FirmwarePanelBuild(void)
{
    firmware_panel = lv_obj_create(lv_layer_top());
    lv_obj_remove_style_all(firmware_panel);
    lv_obj_set_size(firmware_panel, 360, 360);
    lv_obj_clear_flag(firmware_panel, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(firmware_panel, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_bg_opa(firmware_panel, LV_OPA_COVER, LV_PART_MAIN);
    Ui_ThemeStyle(firmware_panel, UI_TONE_SCREEN, LV_PART_MAIN);

    firmware_ring = lv_arc_create(firmware_panel);
    lv_obj_remove_style_all(firmware_ring);
    lv_obj_clear_flag(firmware_ring, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_size(firmware_ring, 324, 324);
    lv_obj_center(firmware_ring);
    lv_arc_set_rotation(firmware_ring, 270);
    lv_arc_set_bg_angles(firmware_ring, 0, 360);
    lv_arc_set_range(firmware_ring, 0, 100);
    lv_obj_set_style_arc_width(firmware_ring, 7, LV_PART_MAIN);
    lv_obj_set_style_arc_width(firmware_ring, 7, LV_PART_INDICATOR);
    lv_obj_set_style_arc_rounded(firmware_ring, true, LV_PART_INDICATOR);

    firmware_percent.object = Ui_Label(firmware_panel, 0, 240, "");
    lv_obj_set_style_text_font(firmware_percent.object, &lv_font_montserrat_48, LV_PART_MAIN);
    lv_obj_align(firmware_percent.object, LV_ALIGN_CENTER, 0, -18);
    Ui_ThemeStyle(firmware_percent.object, UI_TONE_TEXT, LV_PART_MAIN);
    lv_obj_t *caption = Ui_Label(firmware_panel, 0, 240, "Обновление");
    lv_obj_set_style_text_font(caption, &petbox_font, LV_PART_MAIN);
    lv_obj_align(caption, LV_ALIGN_CENTER, 0, 37);
    Ui_ThemeStyle(caption, UI_TONE_TEXT, LV_PART_MAIN);
    Visible(firmware_panel, false);
}

/* Только активная запись или перезапуск удерживают экран поверх страниц. */
static bool FirmwarePanelUpdate(void)
{
    OtaUpdateSnapshot_t update = OtaUpdate_Snapshot();
    bool active = update.status == OTA_DOWNLOADING || update.status == OTA_RESTARTING;
    bool was_active = !lv_obj_has_flag(firmware_panel, LV_OBJ_FLAG_HIDDEN);
    if (active && (screen_loading || display_slide))
        return false;
    if (active != was_active) {
        if (active)
            CarouselDragReset();
        Gesture_Reset(&touch, TouchDownAtTransition());
        Visible(firmware_panel, active);
        if (active) {
            lv_obj_move_foreground(firmware_panel);
            lv_obj_set_style_arc_color(firmware_ring, Ui_ThemeTone(UI_TONE_LINE), LV_PART_MAIN);
            lv_obj_set_style_arc_color(firmware_ring, Ui_ThemeTone(UI_TONE_ACCENT), LV_PART_INDICATOR);
        }
    }
    if (active) {
        unsigned progress = update.status == OTA_RESTARTING ? 100 : update.progress;
        if (lv_arc_get_value(firmware_ring) != progress)
            lv_arc_set_value(firmware_ring, progress);
        Ui_Text(&firmware_percent, "%u%%", progress);
    }
    return active;
}

/* Обновление допускается на неподвижных экранах без незавершенного редактирования. */
bool Ui_FirmwareIdle(void)
{
    bool idle_page = page == FACE || page == CLOCK || page == PLAYER || page == TIMER ||
        page == RECORDER || page == WEATHER_PAGE || page == DIAGNOSTICS || page == TRACKS_PAGE;
    return idle_page && page == target && !screen_loading && !display_slide &&
        !startup_panel && !welcome_active && !carousel_drag.active && !touch.down &&
        !TouchDownAtTransition();
}

/* Новый текст начинает прокрутку с первого символа и останавливается на краях. */
static void RefreshScrollingText(Label_t *label, const char *text)
{
    if (!strcmp(label->text, text))
        return;
    lv_label_set_long_mode(label->object, LV_LABEL_LONG_CLIP);
    Ui_Text(label, "%s", text);
    lv_label_set_long_mode(label->object, LV_LABEL_LONG_SCROLL);
    lv_anim_t *scroll = lv_anim_get(label->object, NULL);
    if (scroll) {
        lv_anim_set_path_cb(scroll, lv_anim_path_ease_in_out);
        lv_anim_set_delay(scroll, 700);
        lv_anim_set_playback_delay(scroll, 900);
        lv_anim_set_repeat_delay(scroll, 900);
    }
}

/* Источники передают исполнителя перед названием через разделитель. */
static const char *SplitTrackTitle(const char *source, char artist[AUDIO_TRACK_TITLE_BYTES])
{
    const char *separator = strstr(source, " - ");
    artist[0] = 0;
    if (!separator || separator == source || !separator[3])
        return source;
    snprintf(artist, AUDIO_TRACK_TITLE_BYTES, "%.*s", (int)(separator - source), source);
    return separator + 3;
}

/* На сплошной белой кнопке дуги используют тот же чёрный цвет, что и значок. */
static void PlayerLoadingBackdrop(bool visible)
{
    const lv_style_selector_t parts[] = {LV_PART_MAIN, LV_PART_INDICATOR}; // Дорожка и движущаяся дуга
    for (unsigned index = 0; index < sizeof(parts) / sizeof(*parts); ++index) {
        if (visible)
            lv_obj_set_style_arc_color(player_loading, lv_color_black(), parts[index]);
        else
            lv_obj_remove_local_style_prop(player_loading, LV_STYLE_ARC_COLOR, parts[index]);
    }
}

/* На затемнённом фоне сохраняется читаемость подписей и акцентов. */
static void PlayerBackdropStyle(bool visible)
{
    lv_obj_t *labels[] = { pages[PLAYER].value.object, pages[PLAYER].detail.object,
        player_elapsed.object, player_duration.object, player_list_text, player_seek_cue,
        player_seek_previous_cue, player_note };
    for (unsigned index = 0; index < sizeof(labels) / sizeof(*labels); ++index) {
        if (visible)
            lv_obj_set_style_text_color(labels[index], lv_color_white(), LV_PART_MAIN);
        else
            lv_obj_remove_local_style_prop(labels[index], LV_STYLE_TEXT_COLOR, LV_PART_MAIN);
    }
    lv_obj_t *pill = lv_obj_get_parent(player_list_text);
    lv_obj_t *secondary[] = { player_previous.button, player_next.button, pill, lv_obj_get_parent(player_note) };
    if (visible) {
        lv_color_t white = lv_color_white();
        for (unsigned index = 0; index < sizeof(secondary) / sizeof(*secondary); ++index) {
            lv_obj_set_style_bg_color(secondary[index], white, LV_PART_MAIN);
            lv_obj_set_style_bg_opa(secondary[index], LV_OPA_20, LV_PART_MAIN);
        }
        lv_obj_set_style_img_recolor(lv_obj_get_child(player_previous.button, 0), white, LV_PART_MAIN);
        lv_obj_set_style_img_recolor(lv_obj_get_child(player_next.button, 0), white, LV_PART_MAIN);
        lv_obj_set_style_bg_color(player_progress, lv_color_hex(0x747474), LV_PART_MAIN);
        lv_obj_set_style_bg_color(player_progress, white, LV_PART_INDICATOR);
        lv_obj_set_style_bg_color(player_control.button, white, LV_PART_MAIN);
        lv_obj_set_style_img_recolor(player_action_icon, lv_color_black(), LV_PART_MAIN);
        lv_obj_set_style_img_recolor(player_repeat_one, white, LV_PART_MAIN);
    } else {
        for (unsigned index = 0; index < sizeof(secondary) / sizeof(*secondary); ++index) {
            lv_obj_remove_local_style_prop(secondary[index], LV_STYLE_BG_COLOR, LV_PART_MAIN);
            lv_obj_set_style_bg_opa(secondary[index], LV_OPA_COVER, LV_PART_MAIN);
        }
        lv_obj_remove_local_style_prop(lv_obj_get_child(player_previous.button, 0), LV_STYLE_IMG_RECOLOR, LV_PART_MAIN);
        lv_obj_remove_local_style_prop(lv_obj_get_child(player_next.button, 0), LV_STYLE_IMG_RECOLOR, LV_PART_MAIN);
        lv_obj_remove_local_style_prop(player_progress, LV_STYLE_BG_COLOR, LV_PART_MAIN);
        lv_obj_remove_local_style_prop(player_progress, LV_STYLE_BG_COLOR, LV_PART_INDICATOR);
        lv_obj_remove_local_style_prop(player_control.button, LV_STYLE_BG_COLOR, LV_PART_MAIN);
        lv_obj_remove_local_style_prop(player_action_icon, LV_STYLE_IMG_RECOLOR, LV_PART_MAIN);
        lv_obj_remove_local_style_prop(player_repeat_one, LV_STYLE_IMG_RECOLOR, LV_PART_MAIN);
    }
    if (player_loading)
        PlayerLoadingBackdrop(visible);
}

/* Обложка масштабируется при загрузке, а сдвиг использует готовые пиксели. */
static void SetPlayerCover(void)
{
    const unsigned size = HOSTED_MUSIC_COVER_SIZE; // Ширина и высота исходной обложки, пиксели
    lv_draw_img_dsc_t draw;
    lv_draw_img_dsc_init(&draw);
    draw.zoom = PLAYER_COVER_WIDTH * LV_IMG_ZOOM_NONE / size;
    draw.pivot = (lv_point_t){ size / 2, size / 2 };
    draw.antialias = 1;
    lv_area_t bounds;
    _lv_img_buf_get_transformed_area(&bounds, size, size, 0, draw.zoom, &draw.pivot);
    size_t count = (size_t)lv_area_get_width(&bounds) * lv_area_get_height(&bounds);
    if (!player_cover_raster.data) {
        size_t bytes = count * (sizeof(lv_color_t) + sizeof(lv_opa_t)); // Цвет и альфа, байты
        player_cover_raster.data = heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        player_cover_raster.data_size = bytes;
        player_cover_raster.header.cf = LV_IMG_CF_RGB565A8;
        player_cover_raster.header.w = lv_area_get_width(&bounds);
        player_cover_raster.header.h = lv_area_get_height(&bounds);
    }
    if (player_cover_raster.data) {
        lv_color_t *colors = (lv_color_t *)player_cover_raster.data;
        lv_opa_t *alpha = (lv_opa_t *)(colors + count);
        lv_draw_sw_transform(NULL, &bounds, player_cover_image.data, size, size, size, &draw,
            LV_IMG_CF_TRUE_COLOR, colors, alpha);
        lv_img_cache_invalidate_src(&player_cover_raster);
        lv_img_set_zoom(player_cover, LV_IMG_ZOOM_NONE);
        lv_img_set_src(player_cover, &player_cover_raster);
    } else {
        lv_img_cache_invalidate_src(&player_cover_image);
        lv_img_set_zoom(player_cover, draw.zoom);
        lv_img_set_src(player_cover, &player_cover_image);
    }
    lv_obj_center(player_cover);
    lv_obj_invalidate(player_cover);
}

/* Новая композиция сразу скрывает прежнюю обложку до получения своей. */
static void RefreshPlayerCover(uint64_t revision, bool first_frame)
{
    // Поздняя обложка появляется после текущего движения, сохраняя согласованность снимка и фона.
    bool moving = carousel_drag.active || target != page || screen_loading || display_slide;
    if (revision && revision != player_cover_revision && (!moving || first_frame)) {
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
            SetPlayerCover();
            carousel_raster.retry_at = App_Now();
        }
    }
    bool show_cover = revision && revision == player_cover_revision;
    uint32_t theme = Settings_Color(&app->settings, COLOR_BACKGROUND);
    bool enabled = !(app->settings.utility_flags & UTILITY_PLAYER_PLAIN);
    uint64_t backdrop = show_cover && enabled ? revision : 0;
    bool style_changed = player_backdrop_enabled != enabled || player_backdrop_theme != theme;
    if (style_changed || player_backdrop_revision != backdrop) {
        PlayerBackdrop_Set(pages[PLAYER].root, enabled,
            backdrop ? (const uint16_t *)player_cover_image.data : NULL,
            HOSTED_MUSIC_COVER_SIZE, HOSTED_MUSIC_COVER_SIZE);
        if (style_changed)
            PlayerBackdropStyle(enabled);
        player_backdrop_enabled = enabled;
        player_backdrop_revision = backdrop;
        player_backdrop_theme = theme;
    }
    Visible(player_cover, show_cover);
    Visible(player_note, !show_cover);
}

static void PlayerTime(Label_t *label, unsigned seconds)
{
    if (seconds >= 3600)
        Ui_Text(label, "%u:%02u:%02u", seconds / 3600, seconds / 60 % 60, seconds % 60);
    else
        Ui_Text(label, "%u:%02u", seconds / 60, seconds % 60);
}

/* Кольцо занимает место значка и вращается только во время ожидания. */
static void PlayerLoading(bool waiting)
{
    if (waiting && !player_loading) {
        player_loading = lv_spinner_create(player_control.button, 900, 85);
        lv_obj_set_size(player_loading, 26, 26);
        lv_obj_center(player_loading);
        lv_obj_clear_flag(player_loading, LV_OBJ_FLAG_CLICKABLE);
        MediaStyle(player_loading, MEDIA_ON_ACCENT, LV_STYLE_ARC_COLOR, LV_PART_MAIN);
        MediaStyle(player_loading, MEDIA_ON_ACCENT, LV_STYLE_ARC_COLOR, LV_PART_INDICATOR);
        if (player_backdrop_enabled)
            PlayerLoadingBackdrop(true);
        lv_obj_set_style_arc_opa(player_loading, LV_OPA_20, LV_PART_MAIN);
        lv_obj_set_style_arc_width(player_loading, 3, LV_PART_MAIN);
        lv_obj_set_style_arc_width(player_loading, 3, LV_PART_INDICATOR);
        lv_obj_add_state(player_control.button, LV_STATE_USER_1);
    } else if (!waiting && player_loading) {
        lv_obj_del(player_loading);
        player_loading = NULL;
        lv_obj_clear_state(player_control.button, LV_STATE_USER_1);
    }
    Visible(player_action_icon, !waiting);
}

/* Активный режим меняет яркость пиктограммы. */
static void PlayerToggle(lv_obj_t *button, bool enabled)
{
    lv_obj_t *icon = lv_obj_get_child(button, 0);
    lv_opa_t opacity = enabled ? LV_OPA_COVER : LV_OPA_60;
    if (lv_obj_get_style_img_opa(icon, LV_PART_MAIN) != opacity)
        lv_obj_set_style_img_opa(icon, opacity, LV_PART_MAIN);
    lv_color_t color = player_backdrop_enabled ? lv_color_white() : MediaTone(MEDIA_TEXT);
    if (lv_obj_get_style_img_recolor(icon, LV_PART_MAIN).full != color.full)
        lv_obj_set_style_img_recolor(icon, color, LV_PART_MAIN);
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
    Ui_Text(&prefs_value, "Звук %u", Setting_VolumeLevel(volume));
}

/* Образцы и переключатели показывают текущее значение параметра. */
static void RefreshUtilityPrefs(void)
{
    static const char *const titles[] = {
        [CLOCK] = "Вид часов", [TIMER] = "Таймер", [RECORDER] = "Диктофон", [PLAYER] = "Параметры музыки",
        [WEATHER_PAGE] = "Погода", [CONNECTIONS] = "Связь", [SETTINGS] = "Настройки"
    };
    static const char *const modes[] = { "Таймер", "Секундомер" };
    uint16_t flags = app->settings.utility_flags;
    Ui_Text(&prefs_title, "%s", titles[prefs_owner]);
    lv_obj_t *primary = lv_obj_get_parent(prefs_primary.object);
    lv_obj_t *second = lv_obj_get_parent(prefs_second.object);
    Visible(primary, prefs_owner != PLAYER && prefs_owner != SETTINGS);
    Visible(second, prefs_owner == CLOCK);
    bool slideshow = prefs_owner == CLOCK && (flags & UTILITY_CLOCK_SLIDESHOW);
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
    Visible(settings_welcome, prefs_owner == SETTINGS);
    lv_obj_set_style_text_font(prefs_primary.object, prefs_owner == CLOCK ? &lv_font_montserrat_48 : &petbox_font, 0);
    if (prefs_owner == TIMER || prefs_owner == WEATHER_PAGE)
        lv_obj_align(prefs_primary.object, LV_ALIGN_LEFT_MID, 59, 0);
    else
        lv_obj_center(prefs_primary.object);

    switch (prefs_owner) {
    case CLOCK:
        Ui_Text(&prefs_primary, flags & UTILITY_CLOCK_TEXT ? "12:34" : "");
        Ui_Text(&prefs_second, "%s", slideshow ? "Часы ↔ погода" :
            flags & UTILITY_CLOCK_WEATHER_FOCUS ? "Погода" : "Часы");
        if (slideshow) {
            Ui_Text(&clock_period_value, "%u с", clock_period_seconds[
                (flags & UTILITY_CLOCK_PERIOD_MASK) >> UTILITY_CLOCK_PERIOD_SHIFT]);
        }
        break;
    case WEATHER_PAGE:
        Ui_Text(&prefs_primary, flags & UTILITY_WEATHER_COMPACT ? "Кратко" : "Подробно");
        break;
    case TIMER:
        Ui_Text(&prefs_primary, "%s", modes[timer_view]);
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
    bool detailed = false;
    bool show_details = detailed || id == SETTINGS || (id == DIAGNOSTICS && device_expanded);
    if (show_details)
        lv_obj_add_state(view->root, LV_STATE_USER_1);
    else
        lv_obj_clear_state(view->root, LV_STATE_USER_1);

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
    palette_title.object = Ui_Label(view->root, 33, 176, "Палитра");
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

static StartupRing_t StartupRingPose(unsigned elapsed, unsigned wake, bool waking)
{
    if (!waking) {
        // Пока питомец выглядывает через край, кольцо ещё скрыто.
        unsigned ring_elapsed = elapsed > STARTUP_REVEAL_MS ? elapsed - STARTUP_REVEAL_MS : 0;
        unsigned reveal = StartupEaseOut(ring_elapsed, STARTUP_RING_REVEAL_MS);
        unsigned breath = Face_StartupBreath(elapsed);
        unsigned opacity = LV_OPA_40 + (LV_OPA_COVER - LV_OPA_40) * breath / STARTUP_FRACTION;
        return (StartupRing_t){ .angle = (270 + ring_elapsed % STARTUP_RING_TURN_MS * 360 / STARTUP_RING_TURN_MS) % 360,
            .span = STARTUP_RING_SPAN * reveal / STARTUP_FRACTION,
            .opacity = opacity * reveal / STARTUP_FRACTION };
    }
    if (wake < STARTUP_RING_FILL_MS) {
        unsigned progress = StartupEaseOut(wake, STARTUP_RING_FILL_MS);
        unsigned t = wake * STARTUP_FRACTION / STARTUP_RING_FILL_MS;
        unsigned travel = STARTUP_RING_FILL_MS * 360 / STARTUP_RING_TURN_MS *
            (2 * t - t * t / STARTUP_FRACTION) / (2 * STARTUP_FRACTION);
        return (StartupRing_t){ .angle = (startup_ring_wake.angle + travel) % 360,
            .span = startup_ring_wake.span + (360 - startup_ring_wake.span) * progress / STARTUP_FRACTION,
            .opacity = startup_ring_wake.opacity + (LV_OPA_COVER - startup_ring_wake.opacity) * progress / STARTUP_FRACTION };
    }
    unsigned fade = wake > STARTUP_RING_FILL_MS + STARTUP_RING_HOLD_MS ?
        wake - STARTUP_RING_FILL_MS - STARTUP_RING_HOLD_MS : 0;
    return (StartupRing_t){ .span = 360,
        .opacity = LV_OPA_COVER * (STARTUP_FRACTION - StartupSmooth(fade, STARTUP_RING_FADE_MS)) / STARTUP_FRACTION };
}

/* Мордочка занимает центр, кольцо проходит у края дисплея. */
static void StartupBuild(lv_obj_t *root)
{
    startup_panel = StartupRing_Create(root);
    startup_at_ms = App_Now();
    startup_wake_ms = 0;
    startup_curiosity = false;
    Audio_StartupActive(true);
    startup_phase = APP_STARTUP_LOCAL;
    Face_Startup(true);
    Pet_React(&app->pet, PET_IDLE, startup_at_ms, true);
#ifdef PETBOX_AUDIO_DIAG
    Performance_ProbeMotion(true);
#endif
}

/* Готовность освобождает экран, даже если сеть недоступна или её ожидание затянулось. */
static bool StartupUpdate(int64_t now)
{
    if (!startup_panel)
        return false;
    bool urgent = app->alarms.ringing || app->finished;
    if (now < startup_frame_ms && !(startup_skip && !startup_wake_ms) && !urgent)
        return true;
    AppStartupPhase_t phase = App_StartupPhase(app, welcome_active);
    int64_t limit = phase == APP_STARTUP_SERVICES ? STARTUP_MAX_MS : STARTUP_NETWORK_MAX_MS;
    unsigned elapsed = (unsigned)(now - startup_at_ms);
    /* При задержке инициализации звук сопровождает появление второго глаза. */
    if (!startup_curiosity && !startup_wake_ms && !urgent && !startup_skip &&
        ((elapsed >= 1300 && elapsed <= 2500) || (elapsed >= 2800 && elapsed <= 3600)))
        startup_curiosity = App_StartupCuriosity(app);
    if (!startup_wake_ms && (urgent || (elapsed >= STARTUP_REVEAL_MS &&
        (startup_skip || elapsed >= limit || phase == APP_STARTUP_READY)))) {
        startup_wake_ms = now;
        startup_phase = phase;
        startup_ring_wake = StartupRingPose(elapsed, 0, false);
        bool greet = !startup_skip && !urgent;
        App_StartupPresented(app, greet);
        ESP_LOGI("ui", "Startup wake at %u ms, phase=%u touch=%u", (unsigned)now,
            (unsigned)phase, (unsigned)startup_skip);
    }
    unsigned wake = startup_wake_ms ? (unsigned)(now - startup_wake_ms) : 0;
    bool waking = startup_wake_ms != 0;
    if (urgent || (waking && wake >= STARTUP_WAKE_MS)) {
        Face_StartupFrame(elapsed, STARTUP_WAKE_MS, true, 0);
        StartupRing_Destroy();
        startup_panel = NULL;
        Audio_StartupActive(false);
        Face_Startup(false);
        // Замеры запуска охватывают появление и исчезновение боковых подсказок.
        startup_profile_until_ms = now + STARTUP_PROFILE_TAIL_MS;
        next_frame = 0;
#ifdef PETBOX_AUDIO_DIAG
        Performance_ProbeMotion(false);
#endif
        // Касание загрузки целиком забирает face_control_touch, включая отпускание.
        Gesture_Reset(&touch, false);
        ESP_LOGI("ui", "Startup presented at %u ms, waited=%u ms, phase=%u touch=%u",
            (unsigned)now, elapsed, (unsigned)startup_phase, (unsigned)startup_skip);
        return false;
    }
    startup_frame_ms = now + STARTUP_FRAME_MS;
    StartupRing_t next_ring = StartupRingPose(elapsed, wake, waking);
    Face_StartupFrame(elapsed, wake, waking, (next_ring.angle + next_ring.span) % 360);
    StartupRing_Update(next_ring);
    return true;
}

bool Ui_Init(App_t *device)
{
    pages = heap_caps_calloc(PAGE_COUNT, sizeof(*pages), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!pages)
        return false;
    app = device;
    ValueWheel_SetTickCallback(WheelTick);
    Ui_ThemeSet(Settings_Color(&app->settings, COLOR_BACKGROUND));
    timer_view = ((app->settings.utility_flags & UTILITY_TIMER_MODE_MASK) >> UTILITY_TIMER_MODE_SHIFT) ==
        TIMER_STOPWATCH ? TIMER_STOPWATCH : TIMER_COUNTDOWN;
    NetworkScreen_AnimationEnabled((app->settings.utility_flags & UTILITY_CONNECTION_STATIC) == 0);
    Build(FACE);
    Face_Build(pages[FACE].root, device);
    /* Ниже центра хорда у исполнителя короче, чем у названия. */
    face_track.object = Ui_Label(pages[FACE].root, 281, 264, "");
    lv_obj_set_height(face_track.object, petbox_font.line_height);
    lv_obj_set_style_anim_speed(face_track.object, 20, LV_PART_MAIN);
    Ui_ThemeStyle(face_track.object, UI_TONE_TEXT, LV_PART_MAIN);
    Visible(face_track.object, false);
    face_artist.object = Ui_Label(pages[FACE].root, 307, 218, "");
    lv_obj_set_style_text_font(face_artist.object, &petbox_ui_caption_font, LV_PART_MAIN);
    lv_obj_set_height(face_artist.object, petbox_ui_caption_font.line_height);
    lv_label_set_long_mode(face_artist.object, LV_LABEL_LONG_DOT);
    Ui_ThemeStyle(face_artist.object, UI_TONE_MUTED, LV_PART_MAIN);
    Visible(face_artist.object, false);
    ClockFace_BuildSleep(pages[FACE].root);
    Face_MessageControls(OpenFaceMessage, StopFaceMessage);
    WelcomeScreen_BuildGreeting(pages[FACE].root, ChooseWelcome);
    AlarmScreen_BuildNotice(pages[FACE].root, device);
    CarouselDotsBuild(lv_layer_top());
    AlarmScreen_BuildReminder(lv_layer_top());
    FirmwarePanelBuild();
    if (Services_WelcomePending())
        StartWelcome();
    StartupBuild(pages[FACE].root);
    startup_profile_until_ms = App_Now() + STARTUP_PROFILE_TAIL_MS;
    profile = true;
    Performance_Enable(profile);
    lv_scr_load(pages[FACE].root);
    Face_StartupFrame(0, 0, false, 270);
    drawn_mood = app->pet.mood;
    return true;
}

/* Одно начало мимики и один звук на смену жеста */
static void TouchExpression(PetMood_t mood, Sound_t sound, bool down)
{
    App_Contact(app, mood, page == SPEECH_PAGE ? SOUND_NONE : sound);
    if (app->pet.mood == mood)
        app->pet.touch_expression = down ? PET_TOUCH_HELD : PET_TOUCH_BRIEF;
}

static void PlayerSeekCueOpacity(void *object, int32_t opacity)
{
    lv_obj_set_style_text_opa(object, (lv_opa_t)opacity, LV_PART_MAIN);
}

static void PlayerSeekCueDone(lv_anim_t *animation)
{
    Visible(animation->var, false);
}

static void PlayerSeekCueBlend(void *object, int32_t opacity)
{
    PlayerSeekCueOpacity(object, opacity);
    PlayerSeekCueOpacity(player_seek_previous_cue, LV_OPA_COVER - opacity);
}

static void PlayerSeekCueBlendDone(lv_anim_t *animation)
{
    (void)animation;
    Visible(player_seek_previous_cue, false);
}

static void PlayerSeekCueHide(void)
{
    lv_anim_del(player_seek_cue, PlayerSeekCueOpacity);
    lv_anim_del(player_seek_cue, PlayerSeekCueBlend);
    Visible(player_seek_cue, false);
    Visible(player_seek_previous_cue, false);
}

static void PlayerSeekCancel(void)
{
    player_seek.seconds = 0;
    player_seek.until_ms = 0;
    player_seek.apply_until_ms = 0;
    player_seek.applying = false;
    PlayerSeekCueHide();
}

static bool PlayerSeekSameTrack(void)
{
    const AudioStatus_t *audio = &app->audio;
    return player_seek.origin == audio->music_origin && player_seek.number == audio->track_number &&
        player_seek.cover == audio->music_cover_revision && !strcmp(player_seek.title, audio->title);
}

/* Граница сетевого трека оставляет время для открытия потока. */
static unsigned PlayerSeekPosition(unsigned elapsed, unsigned duration, bool service)
{
    int64_t preview = (int64_t)elapsed + player_seek.seconds;
    unsigned limit = duration ? duration - service : UINT_MAX;
    return LV_CLAMP(0, preview, limit);
}

/* Шкала и прошедшее время используют одну позицию в покое и при сдвиге. */
static bool PlayerProgress(void)
{
    static unsigned shown = UINT_MAX; // Положение в последней подписи, с
    static lv_obj_t *shown_label;      // Подпись с сохранённым положением
    unsigned duration = app->audio.music_duration_s;
    bool visible = duration > 0;
    bool changed = lv_obj_has_flag(player_progress, LV_OBJ_FLAG_HIDDEN) == visible ||
        lv_obj_has_flag(player_elapsed.object, LV_OBJ_FLAG_HIDDEN) == visible;
    Visible(player_progress, visible);
    Visible(player_elapsed.object, visible);
    if (!visible)
        return changed;

    unsigned elapsed = app->audio.music_elapsed_s;
    unsigned position = LV_MIN(elapsed, duration);
    if (player_seek.applying)
        position = PlayerSeekPosition(player_seek.position_s, duration, app->audio.music_origin != MUSIC_ORIGIN_LOCAL);
    else if (player_seek.seconds && PlayerSeekSameTrack())
        position = PlayerSeekPosition(elapsed, duration, app->audio.music_origin != MUSIC_ORIGIN_LOCAL);
    int32_t value = (1000ULL * position) / duration;
    if (lv_bar_get_value(player_progress) != value) {
        lv_bar_set_value(player_progress, value, LV_ANIM_OFF);
        changed = true;
    }
    if (shown_label != player_elapsed.object || shown != position) {
        PlayerTime(&player_elapsed, position);
        shown_label = player_elapsed.object;
        shown = position;
        changed = true;
    }
    return changed;
}

/* Новый шаг заменяет число коротким переходом и продлевает показ. */
static void PlayerSeekCueShow(bool continued)
{
    unsigned seconds = (unsigned)abs(player_seek.seconds);
    bool left = player_seek.seconds < 0;
    int x = (left ? 77 : 283) - PLAYER_SEEK_CUE_WIDTH / 2;
    lv_anim_del(player_seek_cue, PlayerSeekCueBlend);
    if (continued) {
        lv_obj_set_x(player_seek_previous_cue, x);
        lv_obj_set_style_text_font(player_seek_previous_cue,
            lv_obj_get_style_text_font(player_seek_cue, LV_PART_MAIN), LV_PART_MAIN);
        lv_label_set_text(player_seek_previous_cue, lv_label_get_text(player_seek_cue));
        Visible(player_seek_previous_cue, true);
    } else
        Visible(player_seek_previous_cue, false);
    lv_obj_set_x(player_seek_cue, x);
    lv_obj_set_style_text_font(player_seek_cue, seconds < 1000 ? &petbox_ui_title_font : &petbox_ui_font, LV_PART_MAIN);
    lv_label_set_text_fmt(player_seek_cue, "%s%u", left ? "−" : "+", seconds);
    Visible(player_seek_cue, true);
    lv_anim_t cue;
    lv_anim_init(&cue);
    lv_anim_set_var(&cue, player_seek_cue);
    lv_anim_set_exec_cb(&cue, PlayerSeekCueOpacity);
    lv_anim_set_ready_cb(&cue, PlayerSeekCueDone);
    lv_anim_set_path_cb(&cue, lv_anim_path_ease_in_out);
    if (continued) {
        lv_anim_set_values(&cue, LV_OPA_COVER, LV_OPA_TRANSP);
        lv_anim_set_delay(&cue, PLAYER_SEEK_IDLE_MS);
        lv_anim_set_time(&cue, UI_MOTION_FEEDBACK_MS);
        lv_anim_set_early_apply(&cue, false);
    } else {
        lv_anim_set_values(&cue, LV_OPA_TRANSP, LV_OPA_COVER);
        lv_anim_set_time(&cue, UI_MOTION_FEEDBACK_MS);
        lv_anim_set_playback_delay(&cue, PLAYER_SEEK_IDLE_MS - UI_MOTION_FEEDBACK_MS);
        lv_anim_set_playback_time(&cue, UI_MOTION_FEEDBACK_MS);
    }
    lv_anim_start(&cue);
    if (continued) {
        lv_anim_t blend;
        lv_anim_init(&blend);
        lv_anim_set_var(&blend, player_seek_cue);
        lv_anim_set_exec_cb(&blend, PlayerSeekCueBlend);
        lv_anim_set_values(&blend, LV_OPA_TRANSP, LV_OPA_COVER);
        lv_anim_set_time(&blend, UI_MOTION_FEEDBACK_MS);
        lv_anim_set_path_cb(&blend, lv_anim_path_ease_in_out);
        lv_anim_set_ready_cb(&blend, PlayerSeekCueBlendDone);
        lv_anim_start(&blend);
    }
}

/* Первые два касания открывают серию, остальные добавляют шаг на той же стороне. */
static void PlayerSeekTap(int x, int y, int64_t now)
{
    lv_area_t display;
    lv_obj_get_coords(pages[PLAYER].root, &display);
    lv_point_t first = { touch.origin_x, touch.origin_y }, last = { x, y };
    int radius = lv_area_get_width(&display) / 2;
    int middle = display.x1 + radius;
    int bottom = display.y1 + lv_area_get_height(&display) / 2;
    bool left = first.x < middle;
    if (touch.shifted || touch.skip_click || (!app->audio.music_seekable && !player_seek.applying) ||
        (player_seek.applying && !PlayerSeekSameTrack()) ||
        now - touch.start_ms >= TAP_BURST_INTERVAL_MS || left != (last.x < middle) ||
        first.y >= bottom || last.y >= bottom ||
        !_lv_area_is_point_on(&display, &first, radius) || !_lv_area_is_point_on(&display, &last, radius)) {
        touch.tap_ms = 0;
        return;
    }

    bool continued = player_seek.until_ms && (touch.start_ms < player_seek.until_ms || player_seek.applying) &&
        PlayerSeekSameTrack();
    if (player_seek.until_ms && !continued)
        PlayerSeekCancel();
    if (!continued && (!touch.tap_ms || touch.start_ms - touch.tap_ms >= PLAYER_SEEK_IDLE_MS ||
        left != (touch.tap_x < middle))) {
        touch.tap_ms = now;
        touch.tap_x = first.x;
        return;
    }
    touch.tap_ms = 0;
    if (!continued) {
        player_seek.origin = app->audio.music_origin;
        player_seek.number = app->audio.track_number;
        player_seek.cover = app->audio.music_cover_revision;
        strlcpy(player_seek.title, app->audio.title, sizeof(player_seek.title));
    }
    bool replace_cue = continued && player_seek.seconds;
    if (abs(player_seek.seconds) <= INT_MAX - PLAYER_SEEK_STEP_S)
        player_seek.seconds += left ? -PLAYER_SEEK_STEP_S : PLAYER_SEEK_STEP_S;
    player_seek.until_ms = now + PLAYER_SEEK_IDLE_MS;
    if (player_seek.seconds)
        PlayerSeekCueShow(replace_cue);
    else
        PlayerSeekCueHide();
    next_frame = 0;
}

/* Малый порог удерживает нажатие, а треть экрана подтверждает смену вкладки. */
static bool CarouselTouch(bool down, bool released, int x, int y, int64_t now)
{
    int dx = x - touch.origin_x;
    int dy = y - touch.origin_y;
    if (!carousel_drag.active) {
        if (!down || !touch.down || abs(dy) < CAROUSEL_DRAG_SLOP || 2 * abs(dy) < 3 * abs(dx))
            return false;
        carousel_drag.direction = dy < 0 ? -1 : 1;
        Page_t adjacent = NextUtility(page, -carousel_drag.direction);
        carousel_drag.next = adjacent;
        carousel_drag.active = true;
#ifdef PETBOX_AUDIO_DIAG
        Performance_ProbeMotion(true);
#endif
        carousel_drag.distance = -1;
        if (!pages[adjacent].root)
            Build(adjacent);
        ApplyUtilityStyle(adjacent);
        if (adjacent == CLOCK) {
            clock_slide_started_ms = now;
            clock_morph_started = 0;
            clock_weather_target = (app->settings.utility_flags & UTILITY_CLOCK_WEATHER_FOCUS) != 0;
        }
#ifdef PETBOX_AUDIO_DIAG
        uint64_t before_cover = player_cover_revision;
#endif
        Refresh(adjacent, now, true);
        lv_obj_set_parent(pages[adjacent].root, PageScreen(page));
        bool direct_pair = CarouselRasterMatches(now, false);
        CarouselBlendBuild(direct_pair);
        if (carousel_drag.blend && direct_pair) {
            carousel_drag.direct = Display_DirectBegin();
            carousel_raster.distance = -1;
#ifdef PETBOX_AUDIO_DIAG
            carousel_text_us[0] = carousel_text_hits[0] = carousel_text_draws[0] = 0;
#endif
        }
#ifdef PETBOX_AUDIO_DIAG
        if (!direct_pair)
            CarouselRasterReportMiss(true, now, before_cover);
        printf("PETRASTER from=%u to=%u flags=%u weather=%u ready=%u cache_ready=%u preparing=%u refresh_page=%d allowed=%u direct=%u\n",
            (unsigned)page, (unsigned)adjacent, (unsigned)app->settings.utility_flags,
            (unsigned)clock_weather_target, (unsigned)direct_pair, (unsigned)CarouselCache_Ready(),
            (unsigned)carousel_raster.preparing,
            carousel_raster.preparing_page, (unsigned)CarouselRasterAllowed(now), (unsigned)carousel_drag.direct);
#endif
        CarouselDotsSelect(page, false);
        lv_indev_wait_release(lv_indev_get_act());
    }

    touch.skip_click = true;
    int travel = dy * carousel_drag.direction;
    int distance = LV_CLAMP(0, travel - CAROUSEL_DRAG_SLOP, CAROUSEL_HEIGHT);
    CarouselDragPosition(NULL, distance);
    if (!released)
        return true;

    carousel_drag.commit = travel >= CAROUSEL_COMMIT_PX ||
        (travel >= CAROUSEL_FLING_MIN_PX && CarouselFastRelease(&touch, carousel_drag.direction, (uint32_t)now));
    carousel_drag.settling = true;
    lv_anim_t animation;
    lv_anim_init(&animation);
    lv_anim_set_var(&animation, &carousel_drag);
    lv_anim_set_exec_cb(&animation, CarouselDragPosition);
    lv_anim_set_ready_cb(&animation, CarouselDragSettled);
    lv_anim_set_path_cb(&animation, lv_anim_path_ease_out);
    lv_anim_set_values(&animation, distance, carousel_drag.commit ? CAROUSEL_HEIGHT : 0);
    int remaining = carousel_drag.commit ? CAROUSEL_HEIGHT - distance : distance;
    lv_anim_set_time(&animation, LV_CLAMP(UI_MOTION_FEEDBACK_MS,
        UI_MOTION_PAGE_MS * remaining / CAROUSEL_HEIGHT, UI_MOTION_PAGE_MS));
    lv_anim_start(&animation);
    return true;
}

/* Владельцем всего контакта остается экран первого касания */
/* Предварительная отрисовка не меняет решение обработчика жеста. */
static void QueueClockPush(bool down, bool released, int x, int64_t now, TouchAction_t action)
{
    if (released && clock_push.contact_ms == touch.start_ms) {
        clock_push.released = action == (clock_push.destination == CLOCK ? TOUCH_SWIPE_RIGHT : TOUCH_SWIPE_LEFT);
        return;
    }
    if ((page != FACE && page != CLOCK) || !down || !touch.down || touch.blocked || touch.expressed ||
        touch.count < 3 || welcome_active ||
        clock_push.contact_ms == touch.start_ms)
        return;
    int dx = x - touch.origin_x;
    int distance = abs(dx);
    if (distance < CLOCK_PUSH_DISTANCE_PX || touch.cross_travel * 4 > distance || touch.travel > 1.16f * distance ||
        distance * 1000 < (now - touch.start_ms) * NAV_PX_PER_S)
        return;
    if (page == CLOCK && dx < 0)
        clock_push.destination = FACE;
    else if (page == FACE && last_carousel_page == CLOCK && dx > 0)
        clock_push.destination = CLOCK;
    else
        return;
    if (clock_push.ready)
        Display_DiscardPush();
    clock_push.origin = page;
    clock_push.contact_ms = touch.start_ms;
    clock_push.queued = true;
    clock_push.ready = clock_push.released = false;
}

void Ui_Touch(bool down, int x, int y)
{
    if (firmware_panel && !lv_obj_has_flag(firmware_panel, LV_OBJ_FLAG_HIDDEN))
        return;
    if (startup_panel) {
        if (down)
            startup_skip = true;
        face_control_touch = down;
        return;
    }
    if (down) {
        int64_t now = App_Now();
        App_Activity(app, now);
        if (WelcomePractice() && !welcome_returning)
            welcome_remind_at = now + (welcome_exploring ? WELCOME_EXPLORE_IDLE_MS : WELCOME_REMIND_MS);
        if (page == PLAYER || page == TRACKS_PAGE)
            player_activity_ms = now;
    }
    if (face_control_touch) {
        face_control_touch = down;
        return;
    }
    if (down && app->pet.mood == PET_SLEEP && !welcome_active && !app->alarms.ringing && !app->finished) {
        face_control_touch = true;
        sleep_face_return = true;
        Gesture_Reset(&touch, false);
        lv_indev_wait_release(lv_indev_get_act());
        App_Contact(app, PET_WAKE, SOUND_WAKE);
        target = FACE;
        return;
    }
    if (screen_loading || carousel_drag.settling || target != page || app->alarms.ringing)
        return;
    bool face = page == FACE && (!welcome_active || WelcomePractice());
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
    TouchAction_t action = Gesture_Sample(&touch, face_touch, down, x, y, eye, now);
    QueueClockPush(down, released, x, now, action);
    if (action == TOUCH_SWIPE_RIGHT)
        page_back_swipe = true;
    if ((!welcome_active || WelcomePractice()) && IsUtility(page) && CarouselTouch(down, released, x, y, now))
        return;

    if (page == PLAYER && released)
        PlayerSeekTap(x, y, now);

    if (page == PALETTE && ((down && touch.down) || released) && PaletteDrag(x, y, released))
        return;

    /* Движение отменяет контакт LVGL до событий кнопки. */
    bool note_scroll = (page == PERSONAL_PAGE ||
        (page == SPEECH_PAGE && SpeechScreen_AnswerAt(touch.origin_x, touch.origin_y))) &&
        abs(y - touch.origin_y) > abs(x - touch.origin_x);
    bool horizontal = abs(x - touch.origin_x) >= abs(y - touch.origin_y);
    if (started && page == ALARMS)
        AlarmScreen_PointerDown(x, y);
    bool interval_drag = !horizontal && page == CLOCK_INTERVAL_PAGE &&
        touch.origin_y >= 123 && touch.origin_y <= 239 &&
        ((touch.origin_x >= 87 && touch.origin_x <= 165) ||
            (touch.origin_x >= 195 && touch.origin_x <= 273));
    bool date_drag = false;
    if (!horizontal && page == EDITOR && !editor_show_zone) {
        lv_point_t origin = { .x = touch.origin_x, .y = touch.origin_y };
        for (unsigned index = 0; index < DATE_FIELDS; ++index)
            date_drag |= lv_obj_hit_test(date_wheels[index], &origin);
    }
    bool tracks_drag = page == TRACKS_PAGE && TracksScreen_DragAt(touch.origin_x, touch.origin_y, horizontal);
    bool history_drag = !horizontal && page == MESSAGE_HISTORY &&
        MessageHistory_DragAt(touch.origin_x, touch.origin_y);
    if (started && page == TRACKS_PAGE)
        TracksScreen_PointerDown(x, y);
    if (released && tracks_drag && touch.skip_click) {
        enum { TRACKS_SPEED_WINDOW_MS = 90 }; // Последние отсчёты вертикального свайпа, мс
        TracksScreen_Fling(Gesture_ReleaseSpeedY(&touch, (uint32_t)now, TRACKS_SPEED_WINDOW_MS));
    }
    bool alarm_drag = page == ALARMS && AlarmScreen_DragAt(touch.origin_x, touch.origin_y, horizontal);
    /* Захват регулятора сохраняется при паузе и при уходе пальца выше или ниже шкалы. */
    lv_obj_t *slider = page == SETTINGS_SOUND ? sound_slider : page == PLAYER_SOUND ? music_slider :
        page == SETTINGS_DEVICE ? light_slider : NULL;
    bool slider_drag = slider && lv_slider_is_dragged(slider);
    bool timer_drag = !horizontal && page == TIMER && timer_view == TIMER_COUNTDOWN && !app->running &&
        !app->finished && touch.origin_y >= 136 && touch.origin_y <= 246 &&
        touch.origin_x >= 89 && touch.origin_x <= 271;
    if (touch.skip_click && (down || released) && !note_scroll && !alarm_drag && !slider_drag &&
        !timer_drag && !interval_drag && !date_drag && !tracks_drag && !history_drag)
        lv_indev_wait_release(lv_indev_get_act());
    if ((alarm_drag || slider_drag || timer_drag || interval_drag || date_drag || tracks_drag) &&
        (touch.skip_click || action == TOUCH_SWIPE_RIGHT))
        return;

    if (welcome_active && ((page == FACE && !WelcomePractice()) || page == WELCOME_PAGE)) {
        if (action == TOUCH_SWIPE_RIGHT)
            WelcomeBackLinear();
        return;
    }
    if (welcome_active && page == PET_NAME_PAGE && action == TOUCH_SWIPE_RIGHT) {
        target = FACE;
        return;
    }
    if (welcome_active && page == PALETTE && welcome_step == WELCOME_PALETTE &&
        (action == TOUCH_SWIPE_LEFT || action == TOUCH_SWIPE_RIGHT)) {
        if (action == TOUCH_SWIPE_LEFT) {
            App_Contact(app, PET_HAPPY, SOUND_NONE);
            WelcomeStep(WELCOME_PALETTE_DONE, FACE);
        } else
            target = FACE;
        return;
    }
    bool welcome_contact = welcome_active && page == FACE &&
        (welcome_step == WELCOME_PET_TOUCH || welcome_step == WELCOME_PET_LAUGH);
    if (welcome_contact && !welcome_touch_done) {
        enum {
            WELCOME_STROKE_DISTANCE = 360, // Несколько ходов поглаживания, пиксели
            WELCOME_TICKLE_DISTANCE = 600, // Серия быстрых движений, пиксели
            WELCOME_TAP_REACTIONS = 6, // Быстрые касания после распознавания серии
        };
        if (started) {
            welcome_contact_recognized = false;
            welcome_contact_last = 0;
        }
        bool stroke = welcome_step == WELCOME_PET_TOUCH;
        TouchAction_t expected = stroke ? TOUCH_STROKE : TOUCH_SCRATCH;
        if (action == expected && !welcome_contact_recognized) {
            welcome_contact_recognized = true;
            welcome_contact_distance += touch.travel;
        } else if (touch.active == expected || action == expected)
            welcome_contact_distance += touch.travel - welcome_contact_last;
        else if (!stroke && action == TOUCH_TAP_BURST)
            ++welcome_tap_reactions;
        welcome_contact_last = touch.travel;
        welcome_touch_done = welcome_contact_distance >= (stroke ? WELCOME_STROKE_DISTANCE : WELCOME_TICKLE_DISTANCE) ||
            (!stroke && welcome_tap_reactions >= WELCOME_TAP_REACTIONS);
        if (welcome_touch_done)
            WelcomeAcknowledge();
    }

    /* Удержание на экране утилиты открывает ее параметры. */
    if (down && touch.down && !touch.skip_click &&
        (page == CLOCK || page == PLAYER || page == RECORDER ||
            (page == WEATHER_PAGE && !WeatherScreen_Editing())) &&
        now - touch.start_ms >= TOUCH_HOLD_MS) {
        if (page == SETTINGS && settings_detailed)
            CloseAdvancedSettings();
        prefs_owner = page;
        target = page == PLAYER ? PLAYER_SOUND : page == CLOCK ? CLOCK_PREFS_PAGE : UTILITY_PREFS;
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
    if ((face || wake_face) && (action == TOUCH_SWIPE_LEFT || action == TOUCH_SWIPE_RIGHT)) {
        if (action == TOUCH_SWIPE_LEFT)
            target = MESSAGE_HISTORY;
        else
            target = app->audio.mode == AUDIO_MUSIC ? PLAYER : last_carousel_page;
        app->pet.tracking = false;
        return;
    }
    if (page == PALETTE && released) {
        if (action == TOUCH_SWIPE_LEFT && !welcome_active)
            target = FACE;
        else if (action == TOUCH_SWIPE_RIGHT)
            target = SETTINGS_PET;
        return;
    }
    if (action == TOUCH_SWIPE_RIGHT && (page == CLOCK_PREFS_PAGE || page == CLOCK_MODE_PAGE ||
        page == CLOCK_INTERVAL_PAGE)) {
        target = page == CLOCK_PREFS_PAGE ? CLOCK : CLOCK_PREFS_PAGE;
        return;
    }
    if (action == TOUCH_SWIPE_RIGHT && page == PLAYER_SOUND) {
        target = PLAYER;
        return;
    }
    if (action == TOUCH_SWIPE_RIGHT && page == MESSAGE_HISTORY) {
        if (MessageHistory_VoiceId())
            StopHistoryVoice();
        if (!MessageHistory_Back())
            target = FACE;
        App_ClearMessagePlaybackError(app);
        return;
    }
    if (action == TOUCH_SWIPE_RIGHT && (page == MUSIC_LOGIN_PAGE || page == REMOTE_ACCESS_PAGE)) {
        if (page == MUSIC_LOGIN_PAGE && MusicLoginScreen_Back())
            return;
        if (page == MUSIC_LOGIN_PAGE && welcome_active && welcome_step == WELCOME_SERVICES) {
            target = FACE;
        } else if (page == REMOTE_ACCESS_PAGE && welcome_active && welcome_step == WELCOME_REMOTE)
            target = FACE;
        else
            target = CONNECTIONS;
        return;
    }
    if (action == TOUCH_SWIPE_RIGHT && page == TIMER) {
        // Жест, начатый до сигнала, оставляет новое уведомление открытым.
        if (!app->finished || touch.start_ms > app->deadline_ms)
            CloseTimer();
        return;
    }
    if (action == TOUCH_SWIPE_RIGHT && (page == NETWORK_PAGE || page == NETWORK_SETUP_PAGE ||
        page == CONNECTIONS || page == SETTINGS_PET || page == SETTINGS_SOUND ||
        page == SETTINGS_DEVICE)) {
        target = page == NETWORK_PAGE || page == NETWORK_SETUP_PAGE ? CONNECTIONS :
            page == SETTINGS_PET && welcome_active ? WELCOME_PAGE : SETTINGS_HOME;
        return;
    }
    if (action == TOUCH_SWIPE_RIGHT && page == WEATHER_PAGE) {
        if (!WeatherScreen_Back())
            target = CLOCK_PREFS_PAGE;
        return;
    }
    if (action == TOUCH_SWIPE_RIGHT && (page == ARCHIVE_PAGE || (page == SPEECH_PAGE && !wake_face))) {
        if (page == SPEECH_PAGE && speech_from_compose_menu && app->message_composing) {
            SpeechStatus_t status = App_SpeechStatus(app);
            restore_compose_menu = status != SPEECH_STATUS_DRAFT_SAVED && status != SPEECH_STATUS_DRAFT_SENT &&
                status != SPEECH_STATUS_DRAFT_DELIVERED;
        }
        target = page == SPEECH_PAGE ? speech_return : RECORDER;
        return;
    }
    if (page == TRACKS_PAGE && action == TOUCH_SWIPE_RIGHT) {
        BackFromTracks();
        return;
    }
    if (action == TOUCH_SWIPE_RIGHT && (page == BACKUP_PAGE || page == PERSONAL_PAGE)) {
        target = DIAGNOSTICS;
        return;
    }
    if (action == TOUCH_SWIPE_RIGHT && page == ALARMS) {
        if (!AlarmScreen_Back())
            target = CLOCK;
        return;
    }
    if (action == TOUCH_SWIPE_RIGHT && page == EDITOR && editor_show_zone) {
        editor_show_zone = false;
        return;
    }
    if (action == TOUCH_SWIPE_RIGHT && (page == SOUND_LOCATOR || page == EDITOR ||
        page == PET_NAME_PAGE || page == NIGHT_PAGE || page == DIAGNOSTICS || page == SETTINGS)) {
        target = page == EDITOR || page == DIAGNOSTICS ? SETTINGS_DEVICE :
            page == NIGHT_PAGE ? SETTINGS_SOUND : page == SOUND_LOCATOR ? DIAGNOSTICS : SETTINGS_PET;
        return;
    }
    if (!face && !wake_face && (IsUtility(page) || page == RECORDER) && action == TOUCH_SWIPE_LEFT) {
        target = FACE;
        return;
    }
    if (!face_touch)
        return;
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
    Visible(date_panel, !editor_show_zone);
    Visible(zone_panel, editor_show_zone);
    if (!editor_show_zone)
        return;
    Visible(clock_minus, !editor_by_city);
    Visible(clock_plus, !editor_by_city);
    int city_seconds;
    bool city_known = editor_by_city && App_ClockCityOffset(&city_seconds);
    int offset_seconds = city_known ? city_seconds : editor_zone * CLOCK_ZONE_STEP_MIN * 60;
    int minutes = abs(offset_seconds) / 60;
    Ui_Text(&view->value, "UTC%c%02d:%02d", offset_seconds < 0 ? '-' : '+', minutes / 60, minutes % 60);
    Ui_Text(&view->detail, editor_by_city && !city_known ? "Резерв" : "");
    ClockChoice(clock_city_button, editor_by_city);
    ClockChoice(clock_manual_button, !editor_by_city);
    RefreshSettingSwitch(clock_auto_button, editor_auto);
}

/* Измененные значения служебного экрана используют постоянные строки */
static void Refresh(Page_t id, int64_t now, bool first_frame)
{
    // Эти экраны получают актуальную компоновку и перед снимком, и при обычном обновлении.
    switch (id) {
    case NETWORK_PAGE:
        NetworkScreen_Refresh();
        return;
    case NETWORK_SETUP_PAGE:
        NetworkSetupScreen_Refresh();
        return;
    case MUSIC_LOGIN_PAGE:
        MusicLoginScreen_Refresh();
        return;
    case REMOTE_ACCESS_PAGE:
        RemoteAccessScreen_Refresh();
        return;
    case WEATHER_PAGE:
        WeatherScreen_Refresh();
        return;
    case BACKUP_PAGE:
        SettingsBackupScreen_Show(app->backup_status, app->audio.card);
        return;
    default:
        break;
    }
    View_t *view = &pages[id];
    static const char *const settings[SET_COUNT] = { [SET_LIGHT] = "Яркость", [SET_VOLUME] = "Громкость",
        [SET_SOUNDS] = "Звуки питомца", [SET_SENSE] = "Чувствительность", [SET_SLEEP] = "Сон через",
        [SET_EMPTY_MV] = "Батарея 0%", [SET_FULL_MV] = "Батарея 100%", [SET_MIC_FLIP] = "Лево и право",
        [SET_DETAIL] = "Больше деталей", [SET_DND] = "Не беспокоить", [SET_TEMPERAMENT] = "Характер" };
    static const char *const temperament[TEMPERAMENT_COUNT] = { "Сухой", "Обычный", "Живой" };
    struct tm *date = &app->sensors.date;
    unsigned seconds = (app->left_ms + 999) / 1000;
    char battery_text[48];
    if (app->sensors.battery.mode == BAT_CONNECTED)
        snprintf(battery_text, sizeof(battery_text), "Батарея %d%%", app->sensors.battery.percent);
    else if (app->sensors.battery.mode == BAT_USB_ONLY)
        strlcpy(battery_text, "USB, BAT выкл", sizeof(battery_text));
    else
        strlcpy(battery_text, "BAT неизвестно", sizeof(battery_text));

    switch (id) {
    case PACE_METER:
        Ui_Text(&view->value, "%s", pace_names[setting_field - SET_COUNT]);
        Ui_Text(&view->detail, "%s", measuring ? "Идет замер" : short_sample ? "Слишком короткий след" : "Проведите пальцем");
        break;
    case SOUND_LOCATOR:
        RefreshLocator(view);
        break;
    case CLOCK: {
        static const char *const months[] = {"января", "февраля", "марта", "апреля", "мая", "июня",
            "июля", "августа", "сентября", "октября", "ноября", "декабря"}; // Название по tm_mon
        uint16_t flags = app->settings.utility_flags;
        unsigned clock_ms = 1000u * Settings_ClockInterval(&app->settings, false);
        unsigned weather_ms = 1000u * Settings_ClockInterval(&app->settings, true);
        bool slideshow = !welcome_active && (flags & UTILITY_CLOCK_SLIDESHOW);
        WeatherStatus_t weather;
        Weather_Status(&weather);
        bool desired = weather.available && !welcome_active && ((flags & UTILITY_CLOCK_WEATHER_FOCUS) ||
            (slideshow && (uint64_t)(now - clock_slide_started_ms) % (clock_ms + weather_ms) >= clock_ms));
        if (first_frame || (!touch.down && desired != clock_weather_target)) {
            clock_weather_target = desired;
            clock_morph_started = !first_frame && slideshow ? now : 0;
        }
        unsigned blend = !clock_morph_started || now - clock_morph_started >= CLOCK_MORPH_MS ? 255u :
            (unsigned)UiMotion_Value(0, 255, now - clock_morph_started, CLOCK_MORPH_MS);
        if (!clock_weather_target)
            blend = 255u - blend;
        bool morphing = blend != 0 && blend != 255;
        int clock_offset = weather.available ? 0 : 30 * (255 - (int)blend) / 255;
        lv_obj_set_y(view->detail.object, 64 - petbox_ui_title_font.line_height / 2 - 1 + clock_offset);
        lv_obj_set_y(view->value.object, 145 - petbox_ui_title_font.line_height / 2 - 1 + clock_offset);
        lv_obj_set_y(clock_alarm_button, 256 - clock_offset);
        lv_obj_set_y(clock_timer_button, 256 - clock_offset);
        Visible(clock_panels[0], blend != 255);
        Visible(clock_panels[1], blend != 0);
        /* Положение карусели уже инвалидирует кадр, неподвижные часы не меняют стили. */
        if (lv_obj_get_style_opa(clock_panels[1], 0) != blend) {
            lv_obj_set_style_opa(clock_panels[0], 255 - blend, 0);
            lv_obj_set_style_opa(clock_panels[1], blend, 0);
            lv_obj_set_style_text_opa(view->detail.object, 255 - LV_MIN(255u, blend * 3u), 0);
            lv_opa_t weather_text = blend <= 170 ? LV_OPA_TRANSP : (blend - 170) * 3;
            lv_obj_set_style_text_opa(clock_city.object, weather_text, 0);
            lv_obj_set_style_text_opa(clock_condition.object, weather_text, 0);
            lv_obj_set_style_text_opa(clock_apparent.object, weather_text, 0);
        }

        bool valid = app->sensors.clock_valid;
        for (unsigned index = 0; index < 5; ++index)
            Visible(clock_digits[index], valid && !morphing);
        Visible(clock_small_time.object, !morphing);
        Visible(clock_morph_icon, morphing && weather.available);
        Visible(clock_morph_temp.object, morphing && weather.available);
        for (unsigned index = 0; index < 5; ++index)
            Visible(clock_morph_digits[index], morphing && valid);
        if (morphing) {
            DesignDigitsScale(clock_morph_digits, 139 + clock_offset - 80 * (int)blend / 255,
                date->tm_hour, date->tm_min, 256u - 180u * blend / 255u);
            lv_obj_set_pos(clock_morph_icon, 98 - 25 * (int)blend / 255, 171 - 69 * (int)blend / 255);
            lv_obj_set_y(clock_morph_temp.object, 194 - 70 * (int)blend / 255);
            design_weather_morph_scale = 100 + 42u * blend / 255u;
            lv_obj_invalidate(clock_morph_icon);
        }
        Visible(view->value.object, !valid);
        if (valid) {
            DesignDigitsShow(clock_digits, 139 + clock_offset, date->tm_hour, date->tm_min);
            Ui_Text(&clock_small_time, "%02d:%02d", date->tm_hour, date->tm_min);
            Ui_Text(&view->detail, "%d %s", date->tm_mday, months[LV_CLAMP(0, date->tm_mon, 11)]);
        } else {
            Ui_Text(&view->value, "Время неизвестно");
            Ui_Text(&view->detail, "");
            Ui_Text(&clock_small_time, "--:--");
        }
        Visible(clock_alarm_button, true);
        Visible(clock_timer_button, true);
        for (unsigned index = 0; index < 2; ++index) {
            Visible(clock_weather_icons[index], weather.available && !morphing);
            Visible(clock_weather_values[index].object, !morphing);
            if (design_weather_code != weather.forecast.code)
                lv_obj_invalidate(clock_weather_icons[index]);
            if (weather.available) {
                int value = weather.forecast.current_deci_c;
                DesignTemperature(&clock_weather_values[index], value, "");
                if (morphing)
                    DesignTemperature(&clock_morph_temp, value, "");
            } else
                Ui_Text(&clock_weather_values[index], "");
        }
        design_weather_code = weather.forecast.code;
        Ui_Text(&clock_city, "%s", weather.place);
        Ui_Text(&clock_condition, "%s", weather.available ? WeatherScreen_Condition(weather.forecast.code) : "Нет прогноза");
        if (weather.available && weather.forecast.apparent_valid) {
            int value = weather.forecast.apparent_deci_c;
            DesignTemperature(&clock_apparent, value, "По ощущениям ");
        } else
            Ui_Text(&clock_apparent, "");
        break;
    }
    case CLOCK_PREFS_PAGE:
    case CLOCK_MODE_PAGE: {
        uint16_t flags = app->settings.utility_flags;
        unsigned mode = flags & UTILITY_CLOCK_SLIDESHOW ? 2 : flags & UTILITY_CLOCK_WEATHER_FOCUS ? 1 : 0;
        if (id == CLOCK_MODE_PAGE) {
            for (unsigned index = 0; index < 3; ++index) {
                if (index == mode)
                    lv_obj_add_state(clock_option_rows[index], LV_STATE_CHECKED);
                else
                    lv_obj_clear_state(clock_option_rows[index], LV_STATE_CHECKED);
                Visible(lv_obj_get_child(clock_option_rows[index], 2), index == mode);
            }
            break;
        }
        static const char *const names[] = {"Часы", "Погода", "Часы ↔ погода"}; // Текущее значение режима
        WeatherStatus_t preview_weather;
        Weather_Status(&preview_weather);
        bool show_temp = mode == 2 && preview_weather.available;
        Visible(clock_preview_temp.object, show_temp);
        lv_obj_set_x(clock_preview_value.object, (show_temp ? 141 : 180) - 90);
        lv_obj_set_y(clock_preview_value.object, (mode == 2 ? 104 : 118) - petbox_ui_counter_font.line_height / 2);
        Ui_Text(&clock_preview_value, "%02d:%02d", date->tm_hour, date->tm_min);
        if (show_temp) {
            int value = preview_weather.forecast.current_deci_c;
            DesignTemperature(&clock_preview_temp, value, "");
        }
        Ui_Text(&clock_mode_value, "%s", names[mode]);
        Ui_Text(&clock_interval_value, "%u / %u с", Settings_ClockInterval(&app->settings, false),
            Settings_ClockInterval(&app->settings, true));
        Visible(clock_options_preview, mode == 2);
        lv_obj_set_y(clock_options_mode, mode == 2 ? 139 : 166);
        lv_obj_set_y(clock_options_preview, 190);
        lv_obj_set_y(clock_new_location, (mode == 2 ? 268 : 253) - 23);
        break;
    }
    case EDITOR:
        RefreshClockEditor(view);
        break;
    case TIMER: {
        bool finished = app->finished;
        bool watch = !finished && timer_view == TIMER_STOPWATCH;
        bool running = watch ? app->stopwatch.running : app->running;
        unsigned shown = watch ? (unsigned)(Stopwatch_Elapsed(&app->stopwatch, now) / 1000) : seconds;
        bool adjustable = !watch && !running && !finished && seconds == app->duration_seconds;
        bool reset = finished || (watch ? shown || running : !adjustable);
        Ui_Text(&view->detail, "%s", finished ? "Время вышло" : "Отсчёт");
        bool fit = shown / 60u < 100;
        Visible(view->value.object, !adjustable && !fit);
        Ui_Text(&view->value, "%02u:%02u", shown / 60, shown % 60);
        for (unsigned index = 0; index < 5; ++index)
            Visible(timer_digits[index], !adjustable && fit);
        if (!adjustable && fit)
            DesignDigitsShow(timer_digits, finished ? 181 : watch ? 188 : 199, shown / 60, shown % 60);
        Visible(timer_badge, finished);
        Visible(timer_tab_track, !finished);
        Visible(timer_ring, running && !watch);
        if (running && !watch)
            lv_arc_set_value(timer_ring, (1000u * seconds) / app->duration_seconds);
        for (unsigned index = 0; index < 2; ++index) {
            Visible(timer_rolls[index], adjustable);
            Visible(timer_units[index], adjustable);
            lv_obj_set_style_bg_opa(timer_tabs[index], (unsigned)watch == index ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
        }
        Visible(timer_separator, adjustable);
        Visible(timer_band, adjustable);
        Visible(timer_control.button, !finished);
        Visible(timer_reset, reset);
        lv_obj_set_pos(timer_control.button, reset ? 188 : 150, watch ? 246 : 252);
        int stop_size = finished ? 60 : watch ? 52 : 50;
        lv_obj_set_size(timer_reset, stop_size, stop_size);
        lv_obj_set_pos(timer_reset, (finished ? 180 : 142) - stop_size / 2,
            (finished || watch ? 276 : 282) - stop_size / 2);
        if (finished) {
            lv_obj_add_state(timer_reset, LV_STATE_USER_1);
            lv_obj_add_state(timer_secondary_icon, LV_STATE_USER_1);
        } else {
            lv_obj_clear_state(timer_reset, LV_STATE_USER_1);
            lv_obj_clear_state(timer_secondary_icon, LV_STATE_USER_1);
        }
        lv_img_set_src(timer_primary_icon, running ? &pause_icon : &play_icon);
        lv_img_set_src(timer_secondary_icon, watch ? &reset_icon : &stop_icon);
        break;
    }
    case PLAYER: {
        bool service = app->audio.music_origin != MUSIC_ORIGIN_LOCAL;
        bool track_error = app->audio.music_track_error;
        bool connected;
        bool known = HostedMusic_Account(app->audio.music_origin, &connected);
        bool missing_account = service && (!app->audio.music_service_configured || (known && !connected));
        RefreshPlayerCover(app->audio.music_cover_revision, first_frame);
        PlayerToggle(player_shuffle.button, app->audio.music_shuffle);
        Visible(player_repeat_one, app->audio.play_order == PLAY_ORDER_REPEAT);
        PlayerToggle(player_repeat.button, app->audio.play_order == PLAY_ORDER_REPEAT ||
            app->audio.play_order == PLAY_ORDER_REPEAT_ALL);
        bool several = service ? !missing_account : app->audio.track_total > 1;
        if (app->audio.ready && (!missing_account || app->audio.mode == AUDIO_MUSIC))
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
        bool show_tracks = app->audio.ready && (!service || app->audio.music_service_configured);
        Visible(player_list, show_tracks);

        char artist[AUDIO_TRACK_TITLE_BYTES]; // Исполнитель по позиции байта UTF-8
        const char *track = SplitTrackTitle(app->audio.title, artist);
        const char *service_title = app->audio.music_origin == MUSIC_ORIGIN_VK ? "VK Музыка" : "Яндекс Музыка";
        const char *title = !track_error && service && !app->audio.music_service_selected ? service_title :
            *track ? track : "Нет трека";
        RefreshScrollingText(&view->value, title);
        HostedMusicStatus_t status = service ? HostedMusic_Status() : HOSTED_MUSIC_IDLE;
        const char *detail = artist;
        bool waiting = false;
        if (!track_error) {
            if (missing_account)
                detail = "Нет аккаунта";
            else if (status == HOSTED_MUSIC_TRACK_UNAVAILABLE)
                detail = "Трек недоступен";
            else if (status == HOSTED_MUSIC_FAILED || app->audio.error)
                detail = "Ошибка";
            else if (!app->audio.ready)
                detail = "Нет звука";
            else if (status == HOSTED_MUSIC_PENDING || app->audio.music_buffering ||
                (app->audio.music_seeking && !app->audio.music_paused))
                waiting = true;
        }
        PlayerLoading(waiting);
        RefreshScrollingText(&view->detail, detail);
        unsigned duration = app->audio.music_duration_s;
        unsigned elapsed = app->audio.music_elapsed_s;
        if (player_seek.applying) {
            bool reached = llabs((int64_t)elapsed - player_seek.position_s) <= 1;
            if (!PlayerSeekSameTrack() || missing_account || track_error || app->audio.error ||
                status == HOSTED_MUSIC_FAILED || status == HOSTED_MUSIC_TRACK_UNAVAILABLE)
                PlayerSeekCancel();
            else if (!waiting && (reached || now >= player_seek.apply_until_ms)) {
                player_seek.applying = false;
                player_seek.apply_until_ms = 0;
            }
        }
        PlayerProgress();
        Visible(player_duration.object, duration > 0);
        if (duration)
            PlayerTime(&player_duration, duration);
        const lv_img_dsc_t *transport = app->audio.mode == AUDIO_MUSIC ? &pause_icon : &play_icon;
        if (lv_img_get_src(player_action_icon) != transport)
            lv_img_set_src(player_action_icon, transport);
        Visible(player_error_shade, track_error);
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
        show_speech = app->audio.speech_gateway;
        Visible(recorder_speech, show_speech);
        lv_obj_set_x(recorder_speech, show_replay ? 244 : 197);
        lv_obj_set_width(recorder_speech, show_replay ? 57 : 88);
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
        Visible(pet_name_button, false);
        Visible(night_button, false);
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
        else if (setting_field == SET_VOLUME)
            Ui_Text(&view->detail, "%u", Setting_VolumeLevel(Setting_Value(&app->settings, SET_VOLUME)));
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
    case CONNECTIONS: {
        static const char *const phases[] = { "Wi-Fi выключен", "Wi-Fi не настроен", "Настройка",
            "Подключение", "Wi-Fi подключён", "Повтор подключения", "Ошибка Wi-Fi" };
        NetworkStatus_t network;
        Network_Status(&network);
        Ui_Text(&connection_state, "%s", phases[network.phase]);
        Ui_Text(&connection_name, "%s", network.home_ssid);
        break;
    }
    case SETTINGS_SOUND:
        RefreshLevel(sound_slider, &sound_value, SET_VOLUME);
        RefreshSettingSwitch(settings_switch[0], Setting_Value(&app->settings, SET_SOUNDS));
        RefreshSettingSwitch(settings_switch[1], app->settings.dnd);
        break;
    case SETTINGS_DEVICE:
        RefreshLevel(light_slider, &light_value, SET_LIGHT);
        break;
    case SETTINGS_PET:
        Ui_Text(&view->action, "%s", *app->settings.pet_name ? app->settings.pet_name : "Задать");
        Ui_Text(&pet_gender_value, "%s", app->settings.pet_male ? "Мужской" : "Женский");
        Ui_Text(&pet_character_value, "%s", temperament[Setting_Value(&app->settings, SET_TEMPERAMENT)]);
        if (Setting_Value(&app->settings, SET_SLEEP))
            Ui_Text(&pet_sleep_value, "%u мин", Setting_Value(&app->settings, SET_SLEEP));
        else
            Ui_Text(&pet_sleep_value, "Никогда");
        break;
    case PLAYER_SOUND: {
        static const char *const source_names[MUSIC_ORIGIN_COUNT] = {
            [MUSIC_ORIGIN_LOCAL] = "Локально", [MUSIC_ORIGIN_YANDEX] = "Яндекс Музыка", [MUSIC_ORIGIN_VK] = "VK Музыка"
        };
        static const lv_img_dsc_t *const source_icons[MUSIC_ORIGIN_COUNT] = {
            [MUSIC_ORIGIN_LOCAL] = &player_sd, [MUSIC_ORIGIN_YANDEX] = &player_yandex, [MUSIC_ORIGIN_VK] = &player_vk
        };
        MusicOrigin_t source = app->settings.music_origin;
        RefreshLevel(music_slider, &music_value, SET_VOLUME);
        if (lv_img_get_src(player_source_icon) != source_icons[source]) {
            lv_img_set_src(player_source_icon, source_icons[source]);
            lv_obj_set_style_img_recolor_opa(player_source_icon,
                source == MUSIC_ORIGIN_LOCAL ? LV_OPA_COVER : LV_OPA_TRANSP, LV_PART_MAIN);
        }
        Ui_Text(&player_source_value, "%s", source_names[source]);
        RefreshSettingSwitch(player_backdrop_switch, !(app->settings.utility_flags & UTILITY_PLAYER_PLAIN));
        break;
    }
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

#ifdef PETBOX_AUDIO_DIAG
static portMUX_TYPE probe_ui_lock = portMUX_INITIALIZER_UNLOCKED;
static UiProbeStatus_t probe_ui;

void Ui_ProbeStatus(UiProbeStatus_t *snapshot)
{
    portENTER_CRITICAL(&probe_ui_lock);
    *snapshot = probe_ui;
    portEXIT_CRITICAL(&probe_ui_lock);
}

/* Задача графики читает состояние экрана и собственный пул памяти. */
static void PublishProbeUi(int64_t now)
{
    static int64_t next_sample_ms;
    static int64_t next_memory_ms;
    static lv_mem_monitor_t memory; // Последний снимок пула LVGL
    static const char *const names[PAGE_COUNT] = {
        [FACE] = "face", [CLOCK] = "clock", [TIMER] = "timer", [RECORDER] = "recorder",
        [PLAYER] = "player", [SETTINGS] = "advanced", [CONNECTIONS] = "connections",
        [DIAGNOSTICS] = "diagnostics", [EDITOR] = "date_editor", [ALARMS] = "alarms",
        [PALETTE] = "palette", [SOUND_LOCATOR] = "sound_locator", [PACE_METER] = "pace_meter",
        [NETWORK_PAGE] = "network", [NETWORK_SETUP_PAGE] = "network_setup", [ARCHIVE_PAGE] = "archive",
        [TRACKS_PAGE] = "tracks", [SPEECH_PAGE] = "speech", [PET_NAME_PAGE] = "pet_name",
        [NIGHT_PAGE] = "night", [BACKUP_PAGE] = "backup", [UTILITY_PREFS] = "utility_preferences",
        [PERSONAL_PAGE] = "personal", [MESSAGE_HISTORY] = "messages", [WEATHER_PAGE] = "weather",
        [WELCOME_PAGE] = "welcome", [SETTINGS_HOME] = "settings", [SETTINGS_PET] = "pet_settings",
        [SETTINGS_SOUND] = "sound_settings", [SETTINGS_DEVICE] = "device_settings",
        [PLAYER_SOUND] = "player_settings", [CLOCK_PREFS_PAGE] = "clock_settings",
        [CLOCK_MODE_PAGE] = "clock_mode", [CLOCK_INTERVAL_PAGE] = "clock_interval",
        [MUSIC_LOGIN_PAGE] = "music_login", [REMOTE_ACCESS_PAGE] = "remote_access",
    };
    if (now < next_sample_ms)
        return;
    next_sample_ms = now + 100;
    if (now >= next_memory_ms) {
        lv_mem_monitor(&memory);
        next_memory_ms = now + 1000;
    }
    UiProbeStatus_t snapshot = {
        .page = startup_panel ? "startup" : !screen_loading && target == page ? names[page] : "transition",
        .carousel = names[last_carousel_page],
        .sampled_ms = now,
        .lvgl_free = memory.free_size,
        .lvgl_largest = memory.free_biggest_size,
        .audio = app->audio.mode,
        .speech = App_SpeechStatus(app),
        .pair = MessageService_PairState(),
        .message_status = app->audio.message_status,
        .message_attempt = app->audio.message_attempt,
        .message_count = app->messages.count,
        .message_current = app->messages.current,
        .history_play_clicks = MessageHistory_PlayClicks(),
        .history_voice = page == MESSAGE_HISTORY && MessageHistory_VoiceId() != NULL,
        .source = app->audio.music_origin,
        .recordings = app->audio.archive_count,
        .timer = app->finished ? 2 : app->running,
        .stopwatch = app->stopwatch.running,
        .ringing = app->alarms.ringing != 0,
        .mood = app->pet.mood,
        .volume = Setting_Value(&app->settings, SET_VOLUME),
        .sleep = sleep_clock_visible,
        .card = app->audio.card,
        .welcome_stage = welcome_active ? welcome_step : 255,
        .welcome_symbols = welcome_visible_symbols,
    };
    memcpy(snapshot.name, app->settings.pet_name, sizeof(snapshot.name));
    portENTER_CRITICAL(&probe_ui_lock);
    probe_ui = snapshot;
    portEXIT_CRITICAL(&probe_ui_lock);
}
#endif

static void DiscardClockPush(void)
{
    Display_DiscardPush();
    clock_push.ready = clock_push.queued = clock_push.released = false;
}

/* Неактивные часы готовятся в том же состоянии, что при входе на вкладку. */
static void RefreshIncomingClock(int64_t now)
{
    int64_t slide = clock_slide_started_ms;
    int64_t morph = clock_morph_started;
    bool weather = clock_weather_target;
    clock_slide_started_ms = now;
    clock_morph_started = 0;
    clock_weather_target = false;
    Refresh(CLOCK, now, true);
    clock_slide_started_ms = slide;
    clock_morph_started = morph;
    clock_weather_target = weather;
}

/* Кадр часов действителен только в том жесте, для которого он был подготовлен. */
static void PrepareClockPush(int64_t now, bool overlay)
{
    if (!clock_push.queued && !clock_push.ready)
        return;
    if (overlay || welcome_active || screen_loading || !app->sensors.clock_valid ||
        page != clock_push.origin || (touch.down ? target != page : !clock_push.released ||
            target != clock_push.destination) || app->audio.mode != AUDIO_QUIET ||
        !pages[CLOCK].root || !pages[FACE].root) {
        DiscardClockPush();
        return;
    }
    unsigned color = lv_obj_get_style_bg_color(pages[CLOCK].root, 0).full;
    if (color != lv_obj_get_style_bg_color(pages[FACE].root, 0).full ||
        (page == CLOCK && clock_morph_started && now - clock_morph_started < CLOCK_MORPH_MS)) {
        DiscardClockPush();
        return;
    }
    const struct tm *date = &app->sensors.date;
    unsigned minute = ((unsigned)date->tm_yday * 24 + date->tm_hour) * 60 + date->tm_min;
    WeatherStatus_t weather;
    Weather_Status(&weather);
    uint16_t flags = app->settings.utility_flags;
    if (clock_push.ready) {
        if (color != clock_push.color || minute != clock_push.minute ||
            flags != clock_push.flags || weather.received_utc != clock_push.weather_utc ||
            weather.location_serial != clock_push.place)
            DiscardClockPush();
        return;
    }
    clock_push.queued = false;
    if (!touch.down)
        return;
    if (page == FACE)
        RefreshIncomingClock(now);
    clock_push.ready = Display_PreparePush(PageScreen(CLOCK));
    clock_push.color = color;
    clock_push.minute = minute;
    clock_push.flags = flags;
    clock_push.weather_utc = weather.received_utc;
    clock_push.place = weather.location_serial;
}

/* Локальная реплика готовится сразу после открытия шага. */
static void WelcomeSay(WelcomeVoice_t line, int64_t now)
{
    if (line == WELCOME_VOICE_NONE || welcome_spoken)
        return;
    if (!app->audio.ready) {
        welcome_spoken = true;
        return;
    }
    if (Audio_WelcomeSpeak(line)) {
        welcome_spoken = true;
        welcome_voice_requested = true;
        welcome_voice_request_at = now;
    }
}

/* Число символов по байтам UTF-8 совпадает с расчетом прогресса PCM. */
static unsigned WelcomeSymbols(const char *text)
{
    unsigned total = 0;
    for (const unsigned char *ch = (const unsigned char *)text; *ch; ++ch)
        if ((*ch & 0xc0) != 0x80)
            ++total;
    return total;
}

/* Печать до голоса использует знакомый щелчок, при голосе следует за PCM. */
static unsigned WelcomeTextProgress(const char *text, WelcomeVoice_t line, int64_t now, bool *ready)
{
    if (!text) {
        *ready = false;
        return 0;
    }
    bool speech = line != WELCOME_VOICE_NONE;
    if (strcmp(welcome_reveal_text, text)) {
        if (welcome_reveal_text[0] && speech && WelcomeVoicePending(now)) {
            *ready = false;
            return welcome_visible_symbols;
        }
        if (welcome_reveal_text[0] && speech) {
            welcome_spoken = false;
            welcome_voice_requested = false;
        }
        strlcpy(welcome_reveal_text, text, sizeof(welcome_reveal_text));
        welcome_visible_symbols = 0;
        welcome_next_symbol = now;
    }
    unsigned total = WelcomeSymbols(text); // Символы UTF-8, включая паузы и переносы
    WelcomeSay(line, now);
    if (welcome_voice_requested) {
        if (app->audio.welcome_voice_playing)
            welcome_visible_symbols = LV_MIN(total, app->audio.welcome_voice_symbols);
        if (!app->audio.welcome_voice_busy && now - welcome_voice_request_at > 300) {
            if (app->audio.welcome_voice_ok)
                welcome_visible_symbols = total;
            welcome_voice_requested = false;
            welcome_next_symbol = now;
        }
    }
    bool waiting = speech && !welcome_spoken;
    if (!waiting && !welcome_voice_requested && welcome_visible_symbols < total && now >= welcome_next_symbol) {
        const unsigned char *ch = (const unsigned char *)text;
        for (unsigned index = 0; index < welcome_visible_symbols && *ch; ++index) {
            ++ch;
            while ((*ch & 0xc0) == 0x80)
                ++ch;
        }
        ++welcome_visible_symbols;
        welcome_next_symbol = now + 55;
        bool before_voice = WelcomeNeutralVoice(welcome_step) || welcome_step == WELCOME_CHARACTER ||
            welcome_step == WELCOME_VOICE;
        if ((before_voice || speech) && *ch != ' ' && *ch != '\n')
            WheelTick();
    }
    *ready = welcome_visible_symbols >= total && !waiting && !welcome_voice_requested;
    return welcome_visible_symbols;
}

static bool WelcomeTrackAvailable(void)
{
    if (app->settings.music_origin == MUSIC_ORIGIN_LOCAL)
        return app->audio.track_total != 0;
    bool connected = false;
    return HostedMusic_Account(app->settings.music_origin, &connected) && connected;
}

/* Экраны текущего задания и страница возврата после свободной навигации. */
static Page_t WelcomeExercisePage(void)
{
    switch (welcome_step) {
    case WELCOME_PET_TOUCH: case WELCOME_PET_LAUGH: case WELCOME_CALL: return FACE;
    case WELCOME_CLOCK: return page == CLOCK ? CLOCK : FACE;
    case WELCOME_CLOCK_HOLD: return page == CLOCK_PREFS_PAGE ? CLOCK_PREFS_PAGE : CLOCK;
    case WELCOME_CLOCK_BACK:
        return page == CLOCK || page == CLOCK_MODE_PAGE || page == CLOCK_INTERVAL_PAGE || page == WEATHER_PAGE ?
            page : CLOCK_PREFS_PAGE;
    case WELCOME_MUSIC: return page == PLAYER ? PLAYER : CLOCK;
    case WELCOME_MUSIC_PLAY: case WELCOME_MUSIC_PAUSE: return PLAYER;
    case WELCOME_MUSIC_HOLD: return page == PLAYER_SOUND ? PLAYER_SOUND : PLAYER;
    case WELCOME_MUSIC_BACK: return page == PLAYER ? PLAYER : PLAYER_SOUND;
    case WELCOME_SETTINGS: return page == SETTINGS_HOME ? SETTINGS_HOME : PLAYER;
    case WELCOME_FACE_BACK: return page == FACE ? FACE : SETTINGS_HOME;
    case WELCOME_MESSAGE: return page == MESSAGE_HISTORY ? MESSAGE_HISTORY : FACE;
    case WELCOME_MESSAGE_READ: return MESSAGE_HISTORY;
    case WELCOME_MESSAGE_BACK: return page == FACE ? FACE : MESSAGE_HISTORY;
    default: return page;
    }
}

/* Входящая мордочка получает новый текст до начала движения экрана. */
static void WelcomeRefreshGreeting(int64_t now)
{
    const char *text = NULL, *open = NULL, *next = NULL, *skip = NULL;
    WelcomeVoice_t line = WELCOME_VOICE_NONE; // Локальная реплика текущего шага
    char phrase[256]; // Реплика с выбранным именем по позиции байта UTF-8
    switch (welcome_step) {
    case WELCOME_START:
        text = "Привет!\nДавай меня настроим!"; open = "Настроить"; break;
    case WELCOME_CITY_DONE: {
        text = "Город сохранён!";
        next = "Далее";
        break;
    }
    case WELCOME_NAME:
        if (welcome_name_request) {
            if (App_NameInputResult(app, welcome_name_candidate, sizeof(welcome_name_candidate))) {
                welcome_name_request = 0;
                if (!Settings_PetNameEditValid(welcome_name_candidate)) {
                    welcome_name_candidate[0] = 0;
                    welcome_name_retry = true;
                }
            } else if (now >= welcome_name_until) {
                App_CancelSpeech(app);
                welcome_name_request = false;
                welcome_name_retry = true;
            }
        }
        if (welcome_name_request) {
            SpeechStatus_t status = App_SpeechStatus(app);
            if (status == SPEECH_STATUS_SENDING || status == SPEECH_STATUS_READY)
                text = "Распознаю имя...";
            else if (status == SPEECH_STATUS_WAITING || status == SPEECH_STATUS_ACTIVE)
                text = "Слушаю. Скажи\nтолько имя.";
            else
                text = "Готовлю\nмикрофон...";
            next = "Вручную";
        } else if (welcome_name_candidate[0]) {
            snprintf(phrase, sizeof(phrase), "Моё имя\n%s?", welcome_name_candidate);
            text = phrase;
            open = "Да"; next = "Вручную"; skip = "Повторить";
        } else {
            text = welcome_name_retry ? "Имя не распознано.\nПопробуем ещё?" : "Как меня\nбудешь называть?";
            open = "Сказать"; next = "Вручную";
        }
        break;
    case WELCOME_NAMED:
        snprintf(phrase, sizeof(phrase), "Теперь меня зовут\n%s!", app->settings.pet_name);
        text = phrase; next = "Далее";
        break;
    case WELCOME_GENDER:
        text = "Мальчик\nили девочка?";
        open = app->settings.pet_male ? "Мальчик" : "Девочка"; next = "Далее"; skip = "Назад"; break;
    case WELCOME_CHARACTER: {
        static const char *const names[] = {"Сухой", "Обычный", "Живой"}; // Характер по Temperament_t
        open = names[Setting_Value(&app->settings, SET_TEMPERAMENT)];
        text = "Выбери мой\nхарактер"; next = "Далее"; skip = "Назад"; break;
    }
    case WELCOME_VOICE:
        line = WELCOME_VOICE_VOICE;
        if (welcome_spoken && !WelcomeVoicePending(now)) {
            next = "Далее";
            if (!app->audio.welcome_voice_ok) {
                line = WELCOME_VOICE_NONE;
                text = "Голос пока\nнедоступен";
                open = "Повторить";
            }
        }
        break;
    case WELCOME_PALETTE:
        line = WELCOME_VOICE_PALETTE; open = "Палитра";
        break;
    case WELCOME_PALETTE_DONE:
        line = WELCOME_VOICE_PALETTE_DONE;
        next = "Далее";
        break;
    case WELCOME_SERVICES:
        line = WELCOME_VOICE_SERVICES;
        open = "Сервисы";
        break;
    case WELCOME_REMOTE:
        line = WELCOME_VOICE_REMOTE;
        open = "Подключить";
        break;
    case WELCOME_REMOTE_DONE:
        line = WELCOME_VOICE_REMOTE_DONE;
        next = "Далее";
        break;
    case WELCOME_INTRO:
        line = WELCOME_VOICE_INTRO;
        next = "Начнём";
        last_carousel_page = CLOCK;
        break;
    case WELCOME_DONE:
        line = WELCOME_VOICE_DONE;
        if (welcome_spoken && !WelcomeVoicePending(now))
            next = "Готово";
        break;
    default: break;
    }
    WelcomeScreen_Practice(pages[page].root, NULL, 0, NULL);
    bool ready;
    if (line != WELCOME_VOICE_NONE)
        text = WelcomeVoice_Text(line);
    if (text && welcome_reveal_text[0] && WelcomeVoicePending(now))
        text = welcome_reveal_text;
    // Во время голосового ввода печать и щелчки уступают чистой записи микрофона.
    unsigned symbols;
    if (welcome_step == WELCOME_NAME && welcome_name_request) {
        ready = true;
        symbols = WelcomeSymbols(text);
    } else
        symbols = WelcomeTextProgress(text, line, now, &ready);
    WelcomeScreen_Greeting(text, symbols, ready ? open : NULL, ready ? next : NULL, ready ? skip : NULL);
    SpeechStatus_t name_status = App_SpeechStatus(app);
    WelcomeScreen_GreetingVoice(welcome_step == WELCOME_NAME, welcome_step == WELCOME_NAME && welcome_name_request &&
        (name_status == SPEECH_STATUS_WAITING || name_status == SPEECH_STATUS_ACTIVE));
    WelcomeScreen_Demo(pages[page].root, WELCOME_DEMO_NONE, 0, 0, 0, 0, now);
}

/* Каждое упражнение продвигается по результату штатного действия. */
static void WelcomeUpdate(int64_t now, bool ringing)
{
    if (welcome_name_request && (ringing || app->finished || !welcome_active || welcome_step != WELCOME_NAME)) {
        App_CancelSpeech(app);
        welcome_name_request = false;
        welcome_name_retry = true;
    }
    if (!welcome_active || ringing || app->finished || target != page || carousel_drag.active)
        return;
    // Печать приветствия продолжается при входе на лицо, действия ждут конца перехода.
    if (screen_loading) {
        if (page == FACE && WelcomeGreeting() && !welcome_transition_pending)
            WelcomeRefreshGreeting(now);
        return;
    }
    if (welcome_transition_pending) {
        if (WelcomeVoicePending(now)) {
            if (page == FACE && (WelcomeGreeting() || welcome_step == WELCOME_PET_TOUCH ||
                welcome_step == WELCOME_PET_LAUGH || welcome_step == WELCOME_CLOCK ||
                welcome_step == WELCOME_MESSAGE || welcome_step == WELCOME_CALL)) {
                bool ready;
                unsigned symbols = WelcomeTextProgress(welcome_reveal_text, WELCOME_VOICE_NONE, now, &ready);
                if (WelcomePractice())
                    WelcomeScreen_Practice(pages[page].root, welcome_reveal_text, symbols, NULL);
                else if (WelcomeGreeting())
                    WelcomeScreen_Greeting(welcome_reveal_text, symbols, NULL, NULL, NULL);
            } else
                WelcomeScreen_Practice(pages[page].root, NULL, 0, NULL);
            WelcomeScreen_Demo(pages[page].root, WELCOME_DEMO_NONE, 0, 0, 0, 0, now);
            return;
        }
        WelcomeStep(welcome_pending_step, welcome_pending_page);
        return;
    }
    if (welcome_spoken && !WelcomeVoicePending(now)) {
        if (welcome_play_pending) {
            welcome_play_pending = false;
            welcome_music_requested_at = now;
            App_Audio(app, AUDIO_MUSIC_PLAY);
        }
        if (welcome_read_pending) {
            welcome_read_pending = false;
            OpenHistoryEntry(&welcome_read_entry);
        }
    }
    const char *text = NULL, *skip = NULL;
    WelcomeVoice_t line = WELCOME_VOICE_NONE; // Локальная реплика текущего шага
    WelcomeDemo_t demo = WELCOME_DEMO_NONE; // Вид демонстрируемого жеста
    int x1 = 180, y1 = 180, x2 = 180, y2 = 180; // Путь касания на дисплее, пиксели
    if (page == FACE && WelcomeGreeting()) {
        WelcomeRefreshGreeting(now);
        return;
    }
    if (welcome_step == WELCOME_REMOTE && page == REMOTE_ACCESS_PAGE) {
        if (RemoteSettings_PairStatus(NULL) == REMOTE_PAIR_BOUND) {
            App_Contact(app, PET_HAPPY, SOUND_NONE);
            WelcomeStep(WELCOME_REMOTE_DONE, FACE);
        }
        return;
    }
    if (welcome_step == WELCOME_PALETTE && page == PALETTE) {
        WelcomeScreen_Practice(NULL, NULL, 0, NULL);
        return;
    }
    if (!WelcomePractice()) {
        WelcomeScreen_Practice(NULL, NULL, 0, NULL);
        return;
    }
    Page_t exercise = WelcomeExercisePage();
    if (exercise != page) {
        if (welcome_step == WELCOME_CLOCK)
            last_carousel_page = CLOCK;
        if (!welcome_exploring) {
            welcome_exploring = true;
            welcome_remind_at = now + WELCOME_EXPLORE_IDLE_MS;
        }
        // После свободного просмотра питомец заранее объясняет переход.
        if (!welcome_returning && !touch.down && now >= welcome_remind_at && !WelcomeVoicePending(now) &&
            (!app->audio.ready || app->audio.mode == AUDIO_QUIET)) {
            welcome_voice_requested = app->audio.ready && Audio_WelcomeSpeak(WELCOME_VOICE_RETURN);
            if (welcome_voice_requested || !app->audio.ready) {
                welcome_returning = true;
                welcome_remind_at = now + WELCOME_RETURN_NOTICE_MS;
                welcome_voice_request_at = now;
            }
        }
        if (welcome_returning && !touch.down && now >= welcome_remind_at && !WelcomeVoicePending(now)) {
            target = exercise;
            return;
        }
        WelcomeScreen_Practice(pages[page].root, NULL, 0, welcome_returning ? "Возвращаюсь" : "К заданию");
        WelcomeScreen_Demo(NULL, WELCOME_DEMO_NONE, 0, 0, 0, 0, now);
        return;
    }
    // Возвращение к заданию повторяет объяснение после окончания предыдущей реплики.
    if (welcome_exploring) {
        if (WelcomeVoicePending(now)) {
            WelcomeScreen_Practice(NULL, NULL, 0, NULL);
            return;
        }
        welcome_exploring = false;
        welcome_returning = false;
        welcome_spoken = false;
        welcome_voice_requested = false;
        welcome_remind_at = now + WELCOME_REMIND_MS;
    }
    // Самостоятельное окончание музыки завершает упражнение, в том числе для короткого трека.
    if ((welcome_step == WELCOME_MUSIC_PLAY || welcome_step == WELCOME_MUSIC_PAUSE) &&
        app->audio.music_finished_serial != welcome_music_finished_serial) {
        WelcomeStep(WELCOME_SETTINGS, PLAYER);
        return;
    }
    switch (welcome_step) {
    case WELCOME_PET_TOUCH:
        line = WELCOME_VOICE_PET_TOUCH;
        demo = WELCOME_DEMO_STROKE; y1 = 100; y2 = 270;
        break;
    case WELCOME_PET_LAUGH:
        line = WELCOME_VOICE_PET_LAUGH;
        demo = WELCOME_DEMO_SCRATCH; x1 = 148; x2 = 212; y1 = y2 = 160;
        break;
    case WELCOME_CLOCK:
        if (page == CLOCK) {
            WelcomeStep(WELCOME_CLOCK_HOLD, CLOCK);
            return;
        }
        demo = WELCOME_DEMO_SWIPE; x1 = 65; x2 = 295;
        line = WELCOME_VOICE_CLOCK;
        break;
    case WELCOME_CLOCK_HOLD:
        if (page == CLOCK_PREFS_PAGE) {
            WelcomeStep(WELCOME_CLOCK_BACK, CLOCK_PREFS_PAGE);
            return;
        }
        demo = WELCOME_DEMO_HOLD; y1 = y2 = 174;
        line = WELCOME_VOICE_CLOCK_HOLD;
        break;
    case WELCOME_CLOCK_BACK:
        if (page == CLOCK) {
            WelcomeStep(WELCOME_MUSIC, CLOCK);
            return;
        }
        demo = WELCOME_DEMO_SWIPE; x1 = 65; x2 = 295;
        line = WELCOME_VOICE_CLOCK_BACK;
        break;
    case WELCOME_MUSIC:
        if (page == PLAYER) {
            WelcomeStep(WELCOME_MUSIC_HOLD, PLAYER);
            return;
        }
        demo = WELCOME_DEMO_SWIPE; x1 = x2 = 165; y1 = 295; y2 = 65;
        line = WELCOME_VOICE_MUSIC;
        break;
    case WELCOME_MUSIC_PLAY:
        /* Перед заданием паузы музыка действительно успевает прозвучать. */
        if (app->audio.mode == AUDIO_MUSIC && !app->audio.music_buffering && !app->audio.music_seeking) {
            if (!welcome_music_audible_since)
                welcome_music_audible_since = now;
            if (now - welcome_music_audible_since >= 1500) {
                WelcomeStep(WELCOME_MUSIC_PAUSE, PLAYER);
                return;
            }
        } else
            welcome_music_audible_since = 0;
        if (!WelcomeTrackAvailable() || app->audio.music_track_error) {
            welcome_music_requested_at = 0;
            line = WELCOME_VOICE_MUSIC_UNAVAILABLE;
        } else {
            if (welcome_music_requested_at && now - welcome_music_requested_at < 20000) {
                demo = WELCOME_DEMO_NONE;
            } else {
                welcome_music_requested_at = 0;
                demo = WELCOME_DEMO_TAP; y1 = y2 = 255;
            }
            line = WELCOME_VOICE_MUSIC_PLAY;
        }
        break;
    case WELCOME_MUSIC_PAUSE:
        if (welcome_pause_requested && (app->audio.music_paused || app->audio.mode != AUDIO_MUSIC)) {
            WelcomeStep(WELCOME_SETTINGS, PLAYER);
            return;
        }
        if (!welcome_pause_requested && app->audio.mode != AUDIO_MUSIC && !app->audio.music_buffering) {
            WelcomeStep(WELCOME_MUSIC_PLAY, PLAYER);
            return;
        }
        demo = WELCOME_DEMO_TAP; y1 = y2 = 255;
        text = "Поставь на паузу";
        break; // Озвучка не перебивает демонстрацию музыки.
    case WELCOME_MUSIC_HOLD:
        if (page == PLAYER_SOUND) {
            WelcomeStep(WELCOME_MUSIC_BACK, PLAYER_SOUND);
            return;
        }
        demo = WELCOME_DEMO_HOLD; y1 = y2 = 145;
        line = WELCOME_VOICE_MUSIC_HOLD;
        break;
    case WELCOME_MUSIC_BACK:
        if (page == PLAYER) {
            WelcomeStep(WELCOME_MUSIC_PLAY, PLAYER);
            return;
        }
        line = WELCOME_VOICE_MUSIC_BACK;
        demo = WELCOME_DEMO_TAP; y1 = y2 = 215;
        break;
    case WELCOME_SETTINGS:
        if (page == SETTINGS_HOME) {
            WelcomeStep(WELCOME_FACE_BACK, SETTINGS_HOME);
            return;
        }
        demo = WELCOME_DEMO_SWIPE; x1 = x2 = 165; y1 = 295; y2 = 65;
        line = WELCOME_VOICE_SETTINGS;
        break;
    case WELCOME_FACE_BACK:
        if (page == FACE) {
            WelcomeStep(WELCOME_MESSAGE, FACE);
            return;
        }
        demo = WELCOME_DEMO_SWIPE; x1 = 295; x2 = 65;
        line = WELCOME_VOICE_FACE_BACK;
        break;
    case WELCOME_MESSAGE: {
        WelcomeMessageEnsure();
        if (page == MESSAGE_HISTORY) {
            WelcomeStep(WELCOME_MESSAGE_READ, MESSAGE_HISTORY);
            return;
        }
        bool unread = false;
        for (unsigned index = 0; index < app->messages.count; ++index)
            if (!strcmp(app->messages.entries[index].id, WelcomeMessageActualId()))
                unread = !app->messages.entries[index].heard;
        if (unread) {
            demo = WELCOME_DEMO_TAP; y1 = y2 = 69;
            line = WELCOME_VOICE_MESSAGE;
        } else if (app->audio.card_checked && !app->audio.card) {
            text = "Для сообщений\nнужна microSD";
            skip = "Далее";
        } else if (WelcomeMessageResolved() && !app->audio.welcome_message_saved) {
            text = "Сообщение\nне сохранилось";
            skip = "Далее";
        }
        else if (WelcomeMessageResolved() && app->audio.welcome_message_saved && now - welcome_since > 3500) {
            demo = WELCOME_DEMO_SWIPE; x1 = 295; x2 = 65;
            line = WELCOME_VOICE_MESSAGE_SWIPE;
        }
        break;
    }
    case WELCOME_MESSAGE_READ:
        WelcomeMessageEnsure();
        if (welcome_message_opened) {
            WelcomeStep(WELCOME_MESSAGE_BACK, MESSAGE_HISTORY);
            return;
        }
        if ((app->audio.card_checked && !app->audio.card) ||
            (WelcomeMessageResolved() && !app->audio.welcome_message_saved)) {
            text = "Сообщение\nнедоступно";
            skip = "Далее";
        } else if (WelcomeMessageResolved() && app->audio.welcome_message_saved) {
            lv_point_t point;
            if (MessageHistory_WelcomeTarget(WelcomeMessageActualId(), &point)) {
                demo = WELCOME_DEMO_TAP; x1 = x2 = point.x; y1 = y2 = point.y;
            }
            line = WELCOME_VOICE_MESSAGE_READ;
        }
        break;
    case WELCOME_MESSAGE_BACK:
        if (page == FACE) {
            WelcomeStep(WELCOME_CALL, FACE);
            return;
        }
        demo = WELCOME_DEMO_SWIPE; x1 = 65; x2 = 295;
        line = WELCOME_VOICE_MESSAGE_BACK;
        break;
    case WELCOME_CALL:
        NetworkStatus_t network;
        Network_Status(&network);
        if ((!app->audio.speech_gateway || network.phase != NETWORK_ONLINE) && now - welcome_since > 3000) {
            text = "Для разговора\nнужен интернет";
            skip = "Далее";
            break;
        }
        line = WELCOME_VOICE_CALL;
        break;
    case WELCOME_TALK: {
        SpeechStatus_t status = App_SpeechStatus(app);
        if (status == SPEECH_STATUS_ANSWER || status == SPEECH_STATUS_APPLIED)
            welcome_answered = true;
        if (page != SPEECH_PAGE) {
            WelcomeStep(welcome_answered ? WELCOME_DONE : WELCOME_CALL, FACE);
            return;
        }
        text = "Задай мне вопрос";
        break;
    }
    default: break;
    }
    bool ready;
    if (line != WELCOME_VOICE_NONE)
        text = WelcomeVoice_Text(line);
    // После паузы без действий питомец ещё раз произносит задание.
    if (line != WELCOME_VOICE_NONE && line != WELCOME_VOICE_MUSIC_UNAVAILABLE &&
        welcome_spoken && !welcome_touch_done && !touch.down && !WelcomeVoicePending(now) &&
        app->audio.mode == AUDIO_QUIET && now >= welcome_remind_at) {
        welcome_spoken = false;
        welcome_voice_requested = false;
        welcome_remind_at = now + WELCOME_REMIND_MS;
    }
    if (text && welcome_reveal_text[0] && WelcomeVoicePending(now))
        text = welcome_reveal_text;
    unsigned symbols = WelcomeTextProgress(text, line, now, &ready);
    /* Недоступная музыка завершает свое упражнение после пояснения. */
    if (line == WELCOME_VOICE_MUSIC_UNAVAILABLE && ready && !WelcomeVoicePending(now)) {
        WelcomeStep(WELCOME_SETTINGS, PLAYER);
        return;
    }
    /* Движение уже получило звуковой отклик, повторное мурлыканье или смех не требуются. */
    if ((welcome_step == WELCOME_PET_TOUCH || welcome_step == WELCOME_PET_LAUGH) &&
        welcome_contact_recognized && app->audio.mode == AUDIO_EFFECT && !app->audio.welcome_voice_busy)
        welcome_contact_audible = true;
    /* Успешный контакт остаётся на лице до конца фразы и звуковой реакции. */
    if (welcome_touch_done) {
        demo = WELCOME_DEMO_NONE;
        if (ready && !touch.down && !WelcomeVoicePending(now)) {
            if (welcome_contact_audible && !welcome_reaction_at) {
                WelcomeStep(welcome_step == WELCOME_PET_TOUCH ? WELCOME_PET_LAUGH : WELCOME_CLOCK, FACE);
                return;
            }
            if (!welcome_reaction_at && app->audio.mode == AUDIO_QUIET) {
                welcome_reaction_at = now;
                bool stroke = welcome_step == WELCOME_PET_TOUCH;
                App_Contact(app, stroke ? PET_LOVE : PET_GIGGLE, stroke ? SOUND_PURR : SOUND_GIGGLE);
            } else if (welcome_reaction_at && now - welcome_reaction_at >= 350 && app->audio.mode == AUDIO_QUIET) {
                WelcomeStep(welcome_step == WELCOME_PET_TOUCH ? WELCOME_PET_LAUGH : WELCOME_CLOCK, FACE);
                return;
            }
            text = NULL;
            symbols = 0;
        }
    }
    bool face = page == FACE || page == SPEECH_PAGE;
    WelcomeScreen_Practice(pages[page].root, face ? text : NULL, face ? symbols : 0, ready ? skip : NULL);
    WelcomeScreen_PracticeTextPosition(page == FACE && welcome_step == WELCOME_MESSAGE && !skip);
    /* Точка появляется одновременно с голосом, после пояснения она показывает возврат. */
    bool voiced = welcome_voice_requested && app->audio.welcome_voice_playing && app->audio.welcome_voice_played;
    bool demonstrate = line == WELCOME_VOICE_NONE || voiced || (welcome_spoken && !welcome_voice_requested);
    bool explanation_done = !welcome_voice_requested || app->audio.welcome_voice_symbols >= WelcomeSymbols(text ? text : "");
    if (line == WELCOME_VOICE_CLOCK_BACK || line == WELCOME_VOICE_FACE_BACK)
        demonstrate = demonstrate && explanation_done;
    if (line == WELCOME_VOICE_MUSIC_BACK && explanation_done) {
        demo = WELCOME_DEMO_SWIPE; x1 = 65; x2 = 295; y1 = y2 = 245;
    }
    if (welcome_touch_done || welcome_play_pending || welcome_read_pending)
        demo = WELCOME_DEMO_NONE;
    WelcomeScreen_Demo(pages[page].root, demonstrate ? demo : WELCOME_DEMO_NONE, x1, y1, x2, y2, now);
}

/* Снимок перехода и обычный кадр используют текущее состояние лица. */
static void RefreshFace(bool ringing)
{
    bool greeting = WelcomeGreeting() && !ringing && !app->finished;
    Face_Greeting(greeting);
    WelcomeScreen_ShowGreeting(greeting);
    const Message_t *current = Messages_Current(&app->messages);
    bool guide_talking = welcome_active && app->audio.welcome_voice_playing;
    bool talking = current && app->audio.message_status == AUDIO_MESSAGE_PLAYING &&
        app->audio.message_attempt == app->messages.attempt;
    Face_Speech(current != NULL || guide_talking, talking || guide_talking, current && current->type == SPEECH_MESSAGE_WISH,
        app->audio.speech_output_level);
    Face_Messages(!ringing && !greeting, Messages_Unheard(&app->messages), current != NULL,
        App_MessagePlaybackError(app, NULL));
    Face_Draw();
    bool show_track = !greeting && app->pet.mood == PET_DANCE && app->audio.mode == AUDIO_MUSIC && *app->audio.title;
    Visible(face_track.object, show_track);
    char artist[AUDIO_TRACK_TITLE_BYTES]; // Исполнитель по позиции байта UTF-8
    if (show_track) {
        RefreshScrollingText(&face_track, SplitTrackTitle(app->audio.title, artist));
        Ui_Text(&face_artist, "%s", artist);
    }
    Visible(face_artist.object, show_track && *artist);
    drawn_mood = app->pet.mood;
}

/* Первый кадр списка и последующие обновления получают один снимок состояния архива. */
static void RefreshHistory(int64_t now)
{
    static AudioMessageHistory_t history; // Последняя полученная страница
    static uint32_t archive_generation; // Поколение последнего отображённого архива
    MessageHistory_UpdateEmoji();
    MessageHistory_Storage(app->audio.card_checked, app->audio.card);
    if (archive_generation != app->audio.message_archive_generation) {
        archive_generation = app->audio.message_archive_generation;
        MessageHistory_Refresh();
    }
    MessageHistory_Pair(MessageService_PairState());
    const char *voice_id = MessageHistory_VoiceId();
    if (voice_id) {
        static uint32_t previous_attempt; // Попытка, для которой измеряется позиция
        static int64_t playback_started;  // Начало активного вывода, мс
        const Message_t *current = Messages_Current(&app->messages);
        const Message_t *last = Messages_Last(&app->messages);
        bool playing = current && !strcmp(current->id, voice_id) &&
            app->audio.message_status == AUDIO_MESSAGE_PLAYING &&
            app->audio.message_attempt == app->messages.attempt;
        if (playing && previous_attempt != app->messages.attempt) {
            previous_attempt = app->messages.attempt;
            playback_started = now;
        }
        bool reply = last && !strcmp(last->id, voice_id) && App_MessageCanCompose(app, true);
        MessageHistory_Playback(playing, playing ? (unsigned)(now - playback_started) : 0, reply,
            App_MessagePlaybackError(app, voice_id));
    }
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
    const Message_t *read = Messages_Last(&app->messages);
    if (read && app->audio.message_status == AUDIO_MESSAGE_FINISHED &&
        app->audio.message_attempt == app->messages.attempt)
        MessageHistory_MarkRead(read->id);
}

/* Входящая страница использует тот же снимок состояния, что при обычном обновлении. */
static void RefreshVisiblePage(int64_t now, bool ringing, bool first_frame)
{
    if (page == FACE)
        RefreshFace(ringing);
    else if (page == WELCOME_PAGE) {
        NetworkSetupInfo_t info;
        bool connected = welcome_step == WELCOME_NETWORK && Network_SetupInfo(&info) && !info.usb &&
            (welcome_setup_seen || !SetupPortal_Completed());
        NetworkStatus_t network;
        Network_Status(&network);
        bool online = connected && info.phone_connected && network.phase == NETWORK_ONLINE;
        WelcomeScreen_ShowNetwork(connected ? &info : NULL, now < welcome_setup_until, online);
        if (online && !welcome_wifi_ready) {
            welcome_wifi_ready = true;
            if (Setting_Value(&app->settings, SET_SOUNDS) && !app->settings.dnd)
                Audio_Command(AUDIO_CHIME, SOUND_JOY);
        }
    }
    else if (page == ARCHIVE_PAGE)
        RecordingsScreen_Refresh();
    else if (page == MESSAGE_HISTORY)
        RefreshHistory(now);
    else if (page == TRACKS_PAGE)
        RefreshTracks();
    else if (page == UTILITY_PREFS && prefs_owner == PLAYER)
        RefreshMusicPrefs();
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
            app->audio.voice_level, app->audio.speech_output_level, app->message_composing,
            app->audio.speech_ms);
    }
    else
        Refresh(page, now, first_frame);
}

/* Содержимое исходящего экрана сохраняется на протяжении движения, очистка следует за ним. */
static void FinishPageLeave(void)
{
    switch (leaving_page) {
    case PLAYER:
        PlayerSeekCancel();
        PlayerLoading(false);
        break;
    case TRACKS_PAGE: TracksScreen_Leave(); break;
    case NETWORK_PAGE: NetworkScreen_Leave(); break;
    case NETWORK_SETUP_PAGE: NetworkSetupScreen_Leave(); break;
    case MUSIC_LOGIN_PAGE: MusicLoginScreen_Leave(); break;
    case REMOTE_ACCESS_PAGE: RemoteAccessScreen_Leave(); break;
    case WEATHER_PAGE: WeatherScreen_Leave(); break;
    case ARCHIVE_PAGE: RecordingsScreen_Leave(); break;
    case MESSAGE_HISTORY: MessageHistory_Leave(); break;
    default: break;
    }
    leaving_page = PAGE_COUNT;
}

/* Все пути смены страниц показывают подготовленную композицию, включая общий экран речи и карусель. */
static void PrepareIncomingPage(int64_t now, bool ringing)
{
    if (page == FACE && WelcomeGreeting() && !ringing && !app->finished) {
        if (welcome_transition_pending)
            WelcomeScreen_Greeting(NULL, 0, NULL, NULL, NULL);
        else
            WelcomeRefreshGreeting(now);
    }
    RefreshVisiblePage(now, ringing, true);
    lv_obj_update_layout(PageScreen(page));
}

/* Лицо, приборы и диагностика получают снимки с разными периодами */
void Ui_Update(void)
{
    Ui_ThemeSet(Settings_Color(&app->settings, COLOR_BACKGROUND));
    if (FirmwarePanelUpdate())
        return;
    AudioMessageDeletion_t deletion;
    if (Audio_TakeMessageDeletion(&deletion) && deletion.removed) {
        if (welcome_active && !strcmp(deletion.id, WelcomeMessageActualId()))
            welcome_message_requested = false;
        Messages_Forget(&app->messages, deletion.id);
        if (page == MESSAGE_HISTORY)
            MessageHistory_Refresh();
    }
    int64_t now = App_Now();
    if (StartupUpdate(now)) {
#ifdef PETBOX_AUDIO_DIAG
        PublishProbeUi(now);
#endif
        return;
    }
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
    if (app->finished && !was_finished && !app->alarms.ringing) {
        timer_return = target == RECORDER && app->audio.mode == AUDIO_RECORD ? RECORDER : CLOCK;
        target = TIMER;
    }
    was_finished = app->finished;
    bool ringing = app->alarms.ringing != 0;
    bool music = app->audio.mode == AUDIO_MUSIC;
    bool manual_music = target == SPEECH_PAGE && !wake_speech && !app->message_composing &&
        App_SpeechStatus(app) == SPEECH_STATUS_APPLIED;
    if (music && !was_music && !ringing && manual_music)
        target = FACE;
    was_music = music;
    bool wake_finished = false; // Естественный возврат сохраняет короткий разговор
    if (welcome_close_setup && Network_Request(NETWORK_CANCEL_SETUP))
        welcome_close_setup = false;
    if (welcome_open_setup && !welcome_close_setup && Network_Request(NETWORK_BEGIN_WELCOME_SETUP)) {
        welcome_open_setup = false;
        welcome_setup_until = now + 5000;
    }
    if (welcome_active && welcome_step == WELCOME_NETWORK) {
        NetworkSetupInfo_t info;
        if (Network_SetupInfo(&info) && !info.usb) {
            if (!SetupPortal_Completed())
                welcome_setup_seen = true;
            else if (welcome_setup_seen && !welcome_open_setup)
                OfferWelcomePet();
        }
    }
    if (welcome_active) {
        App_Activity(app, now);
        if (welcome_resume && !ringing && !app->finished) {
            target = welcome_resume_page;
            welcome_resume = false;
            welcome_since = now;
        }
    }
    if (ringing != was_ringing) {
        if (ringing)
            target = FACE;
        Gesture_Reset(&touch, TouchDownAtTransition());
        AlarmScreen_Notice();
        was_ringing = ringing;
    }
    bool button_dialogue = app->music_dialogue_requested;
    app->music_dialogue_requested = false;
    if (Audio_TakeReplyBarge() && page == SPEECH_PAGE && target == SPEECH_PAGE &&
        !app->message_composing && !app->speech_end_requested && !ringing && !app->finished) {
        App_ContinueAfterBarge(app);
        wake_speech = true;
        wake_next_ms = 0;
        wake_reconnect_until_ms = 0;
    }
    // Подтверждённое обращение пережидает переход и короткую занятость аудио.
    static int64_t wake_until;
    bool wake_allowed = (!welcome_active || welcome_step == WELCOME_CALL) && page != SPEECH_PAGE && !ringing && !app->finished;
    bool detected = Audio_TakeWake();
    if (!wake_allowed)
        wake_until = 0;
    else if (detected)
        wake_until = now + WAKE_DEFER_MS;
    bool wake = page == target && !screen_loading && now < wake_until;
    if ((wake || (button_dialogue && (!welcome_active || welcome_step == WELCOME_CALL))) && !ringing && !app->finished &&
            App_BeginWakeSpeech(app, true, button_dialogue, wake && music)) {
        wake_until = 0;
        if (welcome_active && welcome_step == WELCOME_CALL)
            WelcomeStep(WELCOME_TALK, SPEECH_PAGE);
        speech_return = sleep_clock_at_ms || sleep_clock_visible ? FACE : page;
        target = SPEECH_PAGE;
        wake_speech = true;
        wake_next_ms = 0;
        wake_reconnect_until_ms = 0;
        next_frame = 0;
    }
    if (!screen_loading && app->voice_view != VOICE_VIEW_NONE) {
        static const Page_t voice_pages[] = { // Штатный экран по значению VoiceView_t
            [VOICE_VIEW_CLOCK] = CLOCK,
            [VOICE_VIEW_TIMER] = TIMER,
            [VOICE_VIEW_ALARMS] = ALARMS,
            [VOICE_VIEW_RECORDER] = RECORDER,
            [VOICE_VIEW_PLAYER] = PLAYER,
            [VOICE_VIEW_MESSAGES] = MESSAGE_HISTORY,
            [VOICE_VIEW_SETTINGS] = SETTINGS_HOME,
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
    // Прощание возвращает исходный экран и закрывает сеанс до следующего захвата.
    if (app->speech_end_requested) {
        if (target == SPEECH_PAGE)
            target = speech_return;
        if (page != SPEECH_PAGE)
            App_EndSpeech(app, false);
    }
    if (app->speech_listen_requested && page == SPEECH_PAGE && target == SPEECH_PAGE && !app->message_composing)
        wake_speech = true;
    if (!screen_loading && wake_speech && page == SPEECH_PAGE && target == SPEECH_PAGE) {
        SpeechStatus_t status = App_SpeechStatus(app);
        if (welcome_active && welcome_step == WELCOME_TALK &&
            (status == SPEECH_STATUS_ANSWER || status == SPEECH_STATUS_APPLIED))
            welcome_answered = true;
        bool music_pending = status == SPEECH_STATUS_APPLIED && HostedMusic_Status() == HOSTED_MUSIC_PENDING;
        bool busy = app->speech_auto_send || status == SPEECH_STATUS_WAITING || status == SPEECH_STATUS_ACTIVE ||
            app->speech_pending || app->speech_action_request || app->audio.speech_reply || app->audio.speech_playing ||
            app->audio.speech_action_pending || music_pending;
        // Пока сеть восстанавливается, токен диалога остается у шлюза.
        bool continue_listening = app->speech_listen_requested;
        bool followup = (app->audio.mode == AUDIO_QUIET || (continue_listening && music)) && (status == SPEECH_STATUS_ANSWER ||
            status == SPEECH_STATUS_APPLIED || status == SPEECH_STATUS_OFFLINE ||
            status == SPEECH_STATUS_GATEWAY_ERROR || status == SPEECH_STATUS_TIMEOUT ||
            (continue_listening && status == SPEECH_STATUS_EMPTY));
        if (welcome_active && welcome_step == WELCOME_TALK && welcome_answered)
            followup = false;
        NetworkStatus_t network = {0};
        if (!busy && followup)
            Network_Status(&network);
        if (!busy && music && status == SPEECH_STATUS_APPLIED) {
            wake_finished = true;
            target = speech_return;
        }
        else if (!busy && followup && network.phase != NETWORK_ONLINE) {
            if (!wake_reconnect_until_ms)
                wake_reconnect_until_ms = now + 60000;
            wake_next_ms = 0;
            if (now >= wake_reconnect_until_ms)
                target = speech_return;
        }
        else if (busy)
            wake_next_ms = 0;
        else if (!wake_next_ms)
            wake_next_ms = now + (followup ? (continue_listening ? 0 : 450) : 1600);
        else if (now >= wake_next_ms) {
            if (followup && App_BeginWakeSpeech(app, false, false, continue_listening && music)) {
                wake_next_ms = 0;
                wake_reconnect_until_ms = 0;
            }
            else {
                wake_finished = status == SPEECH_STATUS_ANSWER || status == SPEECH_STATUS_APPLIED ||
                    status == SPEECH_STATUS_EMPTY;
                target = speech_return;
            }
        }
    }
    if (music && !ringing && !app->finished && target == page && !touch.down &&
        (page == PLAYER || page == TRACKS_PAGE)) {
        const struct tm *date = &app->sensors.date;
        bool night = app->sensors.clock_valid && Settings_NightAt(&app->settings, date->tm_hour, date->tm_min);
        unsigned sleep = Setting_Value(&app->settings, SET_SLEEP);
        if (sleep && now - player_activity_ms >= (int64_t)sleep * (night ? 30000 : 60000))
            target = FACE;
    }
    if (target == PERSONAL_PAGE && !PersonalAvailable()) {
        if (page == PERSONAL_PAGE)
            PersonalScreen_Update(&(PersonalScreenSnapshot_t){0});
        target = DIAGNOSTICS;
    }
    if (page == PLAYER && target == page && player_seek.until_ms && !player_seek.applying && !touch.down) {
        if (!PlayerSeekSameTrack())
            PlayerSeekCancel();
        else if (now >= player_seek.until_ms) {
            player_seek.position_s = PlayerSeekPosition(app->audio.music_elapsed_s, app->audio.music_duration_s,
                app->audio.music_origin != MUSIC_ORIGIN_LOCAL);
            if (player_seek.seconds && App_SeekMusic(app, player_seek.seconds)) {
                player_seek.applying = true;
                player_seek.apply_until_ms = now + PLAYER_SEEK_CONFIRM_MS;
                player_seek.until_ms = 0;
                player_seek.seconds = 0;
            } else
                PlayerSeekCancel();
            next_frame = 0;
        }
    }
    /* Любой экран сменяется часами в конце приглушения подсветки. */
    bool was_sleep_clock = sleep_clock_visible;
    bool was_sleep_dimming = sleep_clock_at_ms != 0;
    bool can_show_sleep = app->pet.mood == PET_SLEEP && !welcome_active && !ringing && !app->finished;
    if (!screen_loading) {
        bool ready = page != FACE || was_sleep_clock || now - app->pet.since_ms >= SLEEP_FACE_MS;
        if (!can_show_sleep || !ready)
            sleep_clock_at_ms = 0;
        else if (!sleep_clock_at_ms)
            sleep_clock_at_ms = now + UI_MOTION_FEEDBACK_MS;
        sleep_clock_visible = sleep_clock_at_ms && now >= sleep_clock_at_ms;
        if (sleep_clock_visible || (was_sleep_dimming && !can_show_sleep && !ringing && !app->finished && target == page))
            target = FACE;
    }
    if (sleep_clock_visible && (!was_sleep_clock || now >= next_frame)) {
        ClockFace_ShowSleep(true, &app->sensors.date, app->sensors.clock_valid);
        next_frame = now + 500;
    } else if (was_sleep_clock && !sleep_clock_visible) {
        ClockFace_ShowSleep(false, NULL, false);
        next_frame = 0;
    }

    bool overlay = ringing || app->finished || now < app->reminder_until_ms;
    FacePlayerPoll(now);
    CarouselRasterPoll(now);
    PrepareClockPush(now, overlay || was_sleep_dimming || sleep_clock_at_ms || sleep_face_return);
    if (display_slide && !Display_PushStep(target != page || overlay)) {
        display_slide = false;
        lv_scr_load(PageScreen(page));
    }
    /* Второй переход ждет окончания текущей анимации экрана. */
    if (target == page)
        page_back_swipe = false;
    if (target != page && !screen_loading) {
        WelcomeScreen_Practice(NULL, NULL, 0, NULL);
        Page_t previous_page = page;
        leaving_page = previous_page;
        bool entering_wake = target == SPEECH_PAGE && wake_speech;
        bool leaving_wake = page == SPEECH_PAGE && wake_speech;
        bool returning_wake = leaving_wake && target == speech_return;
        lv_obj_t *previous_root = pages[page].root;
        lv_obj_t *previous_screen = PageScreen(page);
        bool carousel_commit = carousel_drag.settling && carousel_drag.commit && target == carousel_drag.next;
        bool sleep_transition = was_sleep_dimming || was_sleep_clock || sleep_clock_visible || sleep_face_return;
        CarouselDragReset();
        FaceTransitionBackgroundReset();
        // Вложенный прямой вывод освобождает дисплей перед внешним переходом.
        if (page == MESSAGE_HISTORY)
            MessageTransition_Cancel();
        // Снимок уходящей страницы готов до переноса общих элементов.
        if (!carousel_commit && !sleep_transition && !overlay && !welcome_active && !clock_push.ready &&
            !(page == FACE && target == SPEECH_PAGE) && !(page == SPEECH_PAGE && target == FACE))
            Display_PreparePush(previous_screen);
        if (page == MESSAGE_HISTORY)
            App_ClearMessagePlaybackError(app);
        if (page == SPEECH_PAGE) {
            bool cue = wake_speech && !ringing && !app->finished && !music;
            speech_from_compose_menu = false;
            wake_speech = false;
            wake_reconnect_until_ms = 0;
            SpeechScreen_Visible(false);
            Face_Speech(false, false, false, 0);
            if (app->speech_end_requested)
                App_EndSpeech(app, cue);
            else if (wake_finished)
                App_FinishWakeSpeech(app, cue);
            else
                App_LeaveSpeech(app, cue);
        }
        if (page == PERSONAL_PAGE)
            App_Audio(app, AUDIO_PERSONAL_STOP);
        if (page == ALARMS)
            Audio_AlarmPreview(0);
        if (volume_drag)
            FinishVolumeDrag();
        if (light_drag)
            FinishLightDrag();
        screen_loading = true;
        Gesture_Reset(&touch, true);
        App_ReleaseTouch(app, now, true);
        // Вход и выход всегда сдвигают обе страницы вместе.
        lv_scr_load_anim_t transition = page_back_swipe ? LV_SCR_LOAD_ANIM_MOVE_RIGHT : LV_SCR_LOAD_ANIM_MOVE_LEFT;
        page_back_swipe = false;
        if (leaving_wake && target == MESSAGE_HISTORY)
            transition = LV_SCR_LOAD_ANIM_MOVE_LEFT;
        else if (returning_wake || ((page == FACE || leaving_wake) && IsUtility(target)) ||
            (page == MESSAGE_HISTORY && target == FACE))
            transition = LV_SCR_LOAD_ANIM_MOVE_RIGHT;
        else if (welcome_active && page == PALETTE && target == FACE && welcome_step == WELCOME_PALETTE)
            transition = LV_SCR_LOAD_ANIM_MOVE_RIGHT;
        else if (target == FACE || entering_wake ||
            (page == FACE && target == MESSAGE_HISTORY))
            transition = LV_SCR_LOAD_ANIM_MOVE_LEFT;
        else if (IsUtility(page) && IsUtility(target))
            transition = target == NextUtility(page, 1) ? LV_SCR_LOAD_ANIM_MOVE_TOP : LV_SCR_LOAD_ANIM_MOVE_BOTTOM;
        CarouselDotsSelect(target, !carousel_commit && IsUtility(page) && IsUtility(target));
        page = target;
        if (page == PLAYER || page == TRACKS_PAGE)
            player_activity_ms = now;
        if (IsUtility(page))
            last_carousel_page = page;
        if (!pages[page].root) {
            pages[page] = (View_t){0};
            Build(page);
        }
        if (page == MUSIC_LOGIN_PAGE)
            MusicLoginScreen_SetWelcome(welcome_active && welcome_step == WELCOME_SERVICES ? PracticeWelcome : NULL);
        if (page == REMOTE_ACCESS_PAGE)
            RemoteAccessScreen_SetWelcome(welcome_active && welcome_step == WELCOME_REMOTE ? ContinueWelcomeRemote : NULL);
        if (page == SPEECH_PAGE) {
            Visible(face_track.object, false);
            Visible(face_artist.object, false);
            SpeechScreen_Visible(true);
        }
        if (page == MESSAGE_HISTORY) {
            MessageHistory_Enter(App_ClockOffset(&app->settings));
            if (restore_compose_menu) {
                restore_compose_menu = false;
                MessageHistory_Storage(app->audio.card_checked, app->audio.card);
                MessageHistory_Pair(MessageService_PairState());
                MessageHistory_ReturnToCompose();
            }
        } else {
            restore_compose_menu = false;
        }
        if (page != FACE) {
            Face_Messages(false, 0, false, NULL);
            if (previous_root == pages[FACE].root && page != SPEECH_PAGE)
                Face_Speech(false, false, false, 0);
        }
        if (IsUtility(page) || page == DIAGNOSTICS)
            ApplyUtilityStyle(page);
        if (page == UTILITY_PREFS)
            RefreshUtilityPrefs();
        if (page == CLOCK) {
            clock_slide_started_ms = now;
            clock_weather_target = false;
            clock_morph_started = 0;
        }
        if (page == WEATHER_PAGE)
            WeatherScreen_SetCompact((app->settings.utility_flags & UTILITY_WEATHER_COMPACT) != 0);
        if (page == PALETTE) {
            Ui_Text(&palette_title, "%s", welcome_active && welcome_step == WELCOME_PALETTE ? "<  Смахни влево" : "Палитра");
            Settings_GetPalette(&app->settings, draft_colors);
            ShowPalette();
        }
        if (page == PACE_METER) {
            measuring = false;
            short_sample = false;
        }
        if (page == ALARMS)
            AlarmScreen_Open();
        if (page == TIMER) {
            lv_roller_set_selected(timer_rolls[0], app->duration_seconds / 60, LV_ANIM_OFF);
            lv_roller_set_selected(timer_rolls[1], app->duration_seconds % 60, LV_ANIM_OFF);
        }
        if (page == CLOCK_INTERVAL_PAGE)
            for (unsigned index = 0; index < 2; ++index)
                lv_roller_set_selected(clock_intervals[index],
                    Settings_ClockInterval(&app->settings, index != 0) - CLOCK_INTERVAL_MIN, LV_ANIM_OFF);
        if (page == PET_NAME_PAGE)
            PetNameScreen_Open(welcome_active && welcome_step == WELCOME_NAME && Services_WelcomePending() &&
                !strcmp(app->settings.pet_name, "esp") ? "" : app->settings.pet_name);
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
            editor_show_zone = false;
            SetDateDays();
            lv_roller_set_selected(date_wheels[DATE_MONTH], editor.tm_mon, LV_ANIM_OFF);
            lv_roller_set_selected(date_wheels[DATE_YEAR], editor.tm_year - 100, LV_ANIM_OFF);
            lv_roller_set_selected(date_wheels[DATE_HOUR], editor.tm_hour, LV_ANIM_OFF);
            lv_roller_set_selected(date_wheels[DATE_MINUTE], editor.tm_min, LV_ANIM_OFF);
        }
        PrepareIncomingPage(now, ringing);
#ifdef PETBOX_AUDIO_DIAG
        Performance_ProbeMotion(PageScreen(page) != previous_screen && !carousel_commit &&
            !sleep_transition);
#endif
        if (PageScreen(page) == previous_screen) {
            FinishPageLeave();
            screen_loading = false;
        } else if (carousel_commit || sleep_transition)
            lv_scr_load(PageScreen(page));
        else {
            bool face_carousel = (previous_page == FACE && IsUtility(page)) ||
                (IsUtility(previous_page) && page == FACE);
            bool face_player = face_carousel && (page == PLAYER || previous_page == PLAYER);
            bool live_background = face_carousel && (PlayerBackdrop_RasterSource(previous_root) ||
                PlayerBackdrop_RasterSource(pages[page].root) ||
                lv_obj_get_style_bg_color(previous_root, 0).full !=
                    lv_obj_get_style_bg_color(pages[page].root, 0).full);
            if (!overlay && !welcome_active && !entering_wake && !returning_wake && !live_background) {
                lv_obj_t *dots = IsUtility(page) || IsUtility(previous_page) ? carousel_dots : NULL;
                display_slide = Display_PushBegin(previous_screen, PageScreen(page), dots,
                    UI_MOTION_PAGE_MS, PushDirection(transition));
            }
            if (!display_slide) {
                if (entering_wake || returning_wake || face_carousel)
                    FaceTransitionBackgroundBegin(previous_root, pages[page].root);
                if (face_player) {
                    Visible(carousel_dots, false);
                    lv_obj_add_event_cb(pages[PLAYER].root, FacePlayerDotsDraw, LV_EVENT_DRAW_POST_END, NULL);
                    face_player_dots = true;
                }
                if (face_player && face_transition_roots[0] && !overlay && !welcome_active) {
                    face_player_direct = true;
                    face_player_direct = CarouselRasterPageMatches(PLAYER, now, false) && Display_DirectBegin();
                    face_player_edge = -1;
#ifdef PETBOX_AUDIO_DIAG
                    face_player_frames = face_player_list_frames = 0;
                    face_player_draw_us = 0;
                    memset(carousel_text_us, 0, sizeof(carousel_text_us));
                    memset(carousel_text_hits, 0, sizeof(carousel_text_hits));
                    memset(carousel_text_draws, 0, sizeof(carousel_text_draws));
                    printf("PETFACEPLAYER to_player=%u direct=%u\n", page == PLAYER, face_player_direct);
#endif
                }
                LoadPageAnimated(PageScreen(page), transition);
            }
        }
        DiscardClockPush();
        next_frame = 0;
    }
    if (page == FACE && target == FACE && !screen_loading)
        sleep_face_return = false;
    WelcomeUpdate(now, ringing);
#ifdef PETBOX_AUDIO_DIAG
    PublishProbeUi(now);
#endif
    if (sleep_clock_visible)
        return;
    if (now < next_frame && (page != FACE || drawn_mood == app->pet.mood))
        return;
    RefreshVisiblePage(now, ringing, false);
    bool animated = page == SPEECH_PAGE ||
        (page == CLOCK && clock_morph_started && now - clock_morph_started < CLOCK_MORPH_MS);
    next_frame = now + (page == FACE || (page == CLOCK && animated) ? 16 : animated ? 25 : page == DIAGNOSTICS ? 500 : 80);
}
