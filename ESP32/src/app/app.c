#include "settings_browser.h"
#include "app.h"

#include <math.h>
#include <string.h>
#include "audio/name_model/name_wake.h"
#include "audio/wake_word.h"
#include "input/gesture.h"
#include "network/network.h"
#include "network/hosted_music.h"
#include "network/network_clock.h"
#include "network/ota_update.h"
#include "network/message_service.h"
#include "network/speech_gateway.h"
#include "network/weather_service.h"
#include "voice_command.h"
#include "esp_timer.h"

/* Таймер устройства не зависит от перевода часов RTC */
int64_t App_Now(void)
{
    return esp_timer_get_time() / 1000;
}

/* Ночное расписание задает режим сна питомца */
static bool Night(const App_t *app)
{
    return app->sensors.clock_valid &&
        Settings_NightAt(&app->settings, app->sensors.date.tm_hour, app->sensors.date.tm_min);
}

static bool PetSounds(const App_t *app)
{
    return app->settings.values[SET_SOUNDS] && !app->settings.dnd;
}

AppStartupPhase_t App_StartupPhase(const App_t *app, bool first_setup)
{
    if (first_setup)
        return APP_STARTUP_READY;
    if (!app->audio.startup_ready)
        return APP_STARTUP_LOCAL;
    if (!app->audio.ready)
        return APP_STARTUP_READY;
    NetworkStatus_t network;
    Network_Status(&network);
    if (!network.initialized)
        return APP_STARTUP_NETWORK;
    if (!network.enabled || network.phase == NETWORK_NEEDS_SETUP || network.phase == NETWORK_OFF ||
        network.phase == NETWORK_ERROR || network.phase == NETWORK_RETRY)
        return APP_STARTUP_READY;
    time_t utc;
    uint32_t serial;
    if (network.phase != NETWORK_ONLINE || !NetworkClock_Now(&utc, &serial))
        return APP_STARTUP_NETWORK;
    if ((app->audio.speech_gateway && !SpeechGateway_ProbeReady()) ||
        (app->audio.music_service_configured && !HostedMusic_StartupReady()))
        return APP_STARTUP_SERVICES;
    return APP_STARTUP_READY;
}

/* Стартовая реакция использует свободный тракт без открытия обычного лица. */
static bool StartupSound(const App_t *app, Sound_t sound)
{
    return app->audio.ready && app->audio.mode == AUDIO_QUIET && !app->alarms.ringing &&
        !app->finished && PetSounds(app) && app->settings.values[SET_VOLUME] &&
        Audio_Command(AUDIO_STARTUP_CHIME, sound);
}

bool App_StartupCuriosity(const App_t *app)
{
    return app->audio.startup_ready && StartupSound(app, SOUND_CURIOSITY);
}

void App_StartupPresented(App_t *app, bool greet)
{
    Pet_React(&app->pet, PET_IDLE, App_Now(), true);
    if (greet)
        StartupSound(app, SOUND_JOY);
}

/* Уведомление таймера управляется общей громкостью */
static void Effect(App_t *app, Sound_t sound)
{
    if (sound == SOUND_TIMER || (sound != SOUND_NONE && app->pet_face_visible && PetSounds(app)))
        Audio_Command(AUDIO_CHIME, sound);
}

/* Последний тап держит смех до конца допустимой паузы серии. */
static bool TapLaughActive(const App_t *app, int64_t now)
{
    return app->pet.mood == PET_GIGGLE && app->pet.touch_expression == PET_TOUCH_BRIEF &&
        now <= app->tap_laugh_until_ms && app->tap_laugh_until_ms > 0;
}

static Sound_t HeldVoice(const App_t *app, int64_t now)
{
    if (!app->pet_face_visible || app->laugh_releasing)
        return SOUND_NONE;
    if (TapLaughActive(app, now))
        return SOUND_GIGGLE;
    unsigned idle_ms = app->pet.mood == PET_LOVE ? TOUCH_STROKE_IDLE_MS : TOUCH_MOTION_IDLE_MS;
    if (!app->pet.tracking || app->pet.touch_expression != PET_TOUCH_HELD ||
        (uint32_t)now - app->touch_motion_ms >= idle_ms)
        return SOUND_NONE;
    switch (app->pet.mood) {
    case PET_GIGGLE: return SOUND_GIGGLE;
    case PET_LOVE: return SOUND_PURR;
    case PET_DIZZY: return SOUND_DIZZY;
    default: return SOUND_NONE;
    }
}

/* Лицо возвращается с первым блоком затухания на выходе I2S или при свободном тракте. */
static void UpdateLaughRelease(App_t *app, int64_t now)
{
    if (app->tap_laugh_until_ms && now > app->tap_laugh_until_ms) {
        app->tap_laugh_until_ms = 0;
        if (app->pet.mood == PET_GIGGLE && app->pet.touch_expression == PET_TOUCH_BRIEF)
            app->laugh_releasing = true;
    }
    if (app->laugh_releasing && (app->pet.mood != PET_GIGGLE || !app->audio.giggle_sustained)) {
        app->laugh_releasing = false;
        if (app->pet.mood == PET_GIGGLE) {
            Pet_React(&app->pet, PET_IDLE, now, false);
            if (!app->pet.tracking) {
                app->pet.gaze_x = 0;
                app->pet.gaze_y = 0;
            }
        }
    }
}

/* Начальный снимок явно обозначает отсутствие измерений */
void App_Init(App_t *app)
{
    SettingsBrowser_Init();
    app->duration_seconds = 300;
    App_TimerReset(app);
    Pomodoro_Init(&app->pomodoro);
    app->sensors.battery_mv = -1;
    app->sensors.chip_c = NAN;
    Pet_React(&app->pet, PET_WAKE, App_Now(), true);
}

/* Прямой контакт после долгого сна меняет звук пробуждения */
static void Contact(App_t *app, PetMood_t mood, Sound_t sound, bool direct)
{
    int64_t now = App_Now();
    app->laugh_releasing = false;
    if (app->pet.mood == PET_SLEEP) {
        mood = PET_WAKE;
        sound = direct && Pet_LongRest(&app->pet, now) ? SOUND_HELLO : SOUND_WAKE;
    }
    Pet_React(&app->pet, mood, now, true);
    Effect(app, sound);
}

void App_Contact(App_t *app, PetMood_t mood, Sound_t sound)
{
    Contact(app, mood, sound, true);
}

/* Выбранный характер сразу проявляется разной эмоциональной реакцией. */
void App_PreviewTemperament(App_t *app)
{
    static const PetMood_t moods[TEMPERAMENT_COUNT] = {PET_CURIOUS, PET_HAPPY, PET_GIGGLE}; // Мимика по характеру
    static const Sound_t sounds[TEMPERAMENT_COUNT] = {SOUND_CURIOSITY, SOUND_JOY, SOUND_GIGGLE}; // Звук по характеру
    unsigned temperament = Setting_Value(&app->settings, SET_TEMPERAMENT);
    App_Contact(app, moods[temperament], SOUND_NONE);
    if (app->pet_face_visible && PetSounds(app))
        Audio_PreviewPet(sounds[temperament]);
}

void App_TapLaugh(App_t *app)
{
    int64_t now = App_Now();
    if (!TapLaughActive(app, now))
        App_Contact(app, PET_GIGGLE, SOUND_NONE);
    if (app->pet.mood == PET_GIGGLE) {
        app->pet.contact_ms = now;
        app->pet.touch_expression = PET_TOUCH_BRIEF;
        app->tap_laugh_until_ms = now + TAP_BURST_KEEP_MS;
    }
}

void App_ReleaseTouch(App_t *app, int64_t now, bool settle)
{
    if (app->pet.mood == PET_GIGGLE && app->pet.touch_expression == PET_TOUCH_HELD) {
        app->pet.tracking = false;
        app->laugh_releasing = true;
    }
    else
        Pet_Release(&app->pet, now, settle);
}

/* Параметры с одинаковыми границами применяются одинаково для всех источников команд */
uint32_t App_Adjust(App_t *app, Setting_t field, int delta)
{
    if ((unsigned)field >= SET_COUNT)
        return 0;
    int old = Setting_Value(&app->settings, field);
    int value = old + delta;
    if (value < (int)Setting_Min(field))
        value = Setting_Min(field);
    if (value > (int)Setting_Max(field))
        value = Setting_Max(field);
    if (value == old)
        return 0;
    if (field == SET_DND)
        app->settings.dnd = (uint8_t)value;
    else if (field == SET_TEMPERAMENT)
        app->settings.temperament = (uint8_t)value;
    else
        app->settings.values[field] = (uint16_t)value;
    if (field == SET_VOLUME)
        Audio_Command(AUDIO_VOLUME, value);
    else if (field == SET_SENSE)
        Audio_Command(AUDIO_SENSITIVITY, value);
    else if (field == SET_SLEEP) {
        /* Новый срок начинается при изменении настройки, в том числе из браузера. */
        int64_t now = App_Now();
        if (app->pet.mood == PET_SLEEP || app->pet.mood == PET_DROWSY)
            Pet_React(&app->pet, PET_IDLE, now, true);
        else
            App_Activity(app, now);
    }
    return Services_Save(&app->settings);
}

/* Отдельный образец владельца сохраняется при завершении замера */
void App_SetPace(App_t *app, PaceSample_t field, uint16_t speed)
{
    if ((unsigned)field >= PACE_COUNT || !speed || app->settings.pace[field] == speed)
        return;
    app->settings.pace[field] = speed;
    Services_Save(&app->settings);
}

uint32_t App_SetPalette(App_t *app, const uint32_t colors[PET_COLOR_COUNT])
{
    uint32_t previous[PET_COLOR_COUNT]; // RGB888 по детали лица
    Settings_GetPalette(&app->settings, previous);
    if (memcmp(previous, colors, sizeof(previous)) == 0)
        return 0;
    Settings_SetPalette(&app->settings, colors);
    return Services_Save(&app->settings);
}

void App_ApplyPetProfile(const App_t *app)
{
    WakeWord_SetName(app->settings.pet_name);
    SpeechGateway_SetName(app->settings.pet_name);
    SpeechGateway_SetPetMale(app->settings.pet_male);
    Audio_SetPetVoiceStyle(Services_WelcomePending() ? 0 : app->settings.pet_male ? -1 : 1);
}

bool App_SetPetName(App_t *app, const char *name, uint32_t *write_serial)
{
    if (!Settings_PetNameEditValid(name))
        return false;
    uint32_t written = 0;
    if (strcmp(app->settings.pet_name, name)) {
        memset(app->settings.pet_name, 0, sizeof(app->settings.pet_name));
        memcpy(app->settings.pet_name, name, strlen(name) + 1);
        written = Services_Save(&app->settings);
        App_ApplyPetProfile(app);
    }
    if (write_serial)
        *write_serial = written;
    return true;
}

/* Пол меняет голос последующих ответов и сохраняется вместе с настройками. */
void App_SetPetMale(App_t *app, bool male)
{
    Audio_SetPetVoiceStyle(male ? -1 : 1);
    if (male == app->settings.pet_male)
        return;
    app->settings.pet_male = male;
    SpeechGateway_SetPetMale(male);
    Services_Save(&app->settings);
}

/* Обе границы ночи сохраняются одним снимком настроек. */
void App_SetNightSchedule(App_t *app, unsigned start, unsigned end)
{
    if (start >= NIGHT_DAY_MINUTES || end >= NIGHT_DAY_MINUTES ||
        (app->settings.night_start == start && app->settings.night_end == end))
        return;
    app->settings.night_start = start;
    app->settings.night_end = end;
    Services_Save(&app->settings);
}

uint32_t App_ClockZone(App_t *app, int quarters, bool automatic, bool by_city)
{
    int slot = CLOCK_ZONE_ZERO + quarters;
    if (slot < 0 || slot > CLOCK_ZONE_MAX)
        return 0;
    uint8_t zone = (uint8_t)(slot | (automatic ? CLOCK_ZONE_AUTO : 0));
    if (app->settings.clock_zone == zone && Setting_ClockZoneByCity(&app->settings) == by_city)
        return 0;
    app->settings.clock_zone = zone;
    if (by_city)
        app->settings.utility_flags &= ~UTILITY_CLOCK_MANUAL_ZONE;
    else
        app->settings.utility_flags |= UTILITY_CLOCK_MANUAL_ZONE;
    app->clock_sync_used = 0;
    app->clock_check_ms = 0;
    return Services_Save(&app->settings);
}

bool App_ClockCityOffset(int *seconds)
{
    WeatherStatus_t weather;
    Weather_Status(&weather);
    int offset = weather.forecast.utc_offset_seconds;
    if (!weather.configured || !weather.available ||
        offset < -CLOCK_ZONE_ZERO * CLOCK_ZONE_STEP_MIN * 60 ||
        offset > (CLOCK_ZONE_MAX - CLOCK_ZONE_ZERO) * CLOCK_ZONE_STEP_MIN * 60)
        return false;
    *seconds = offset;
    return true;
}

int App_ClockOffset(const Settings_t *settings)
{
    int offset = Setting_ClockZone(settings) * CLOCK_ZONE_STEP_MIN * 60;
    if (Setting_ClockZoneByCity(settings))
        App_ClockCityOffset(&offset);
    return offset;
}

/* Только выбранное автовремя переносит подтвержденный UTC в календарь RTC */
static void SyncClock(App_t *app, int64_t now)
{
    if (!Setting_ClockAuto(&app->settings) || now < app->clock_check_ms)
        return;
    app->clock_check_ms = now + 1000;

    time_t utc;
    uint32_t serial;
    if (!NetworkClock_Now(&utc, &serial))
        return;

    int offset = App_ClockOffset(&app->settings);
    if (serial == app->clock_sync_used && offset == app->clock_offset_used)
        return;

    time_t local = utc + offset;
    struct tm date;
    bool valid = gmtime_r(&local, &date) && date.tm_year >= 100 && date.tm_year <= 199;
    if (valid && !Services_SetClock(date))
        return;
    app->clock_sync_used = serial;
    app->clock_offset_used = offset;
}

/* Остановленный таймер принимает длительность от минуты до трех часов */
void App_Duration(App_t *app, int minutes)
{
    if (minutes >= 1 && minutes <= 180)
        App_DurationSeconds(app, (unsigned)minutes * 60u);
}

void App_DurationSeconds(App_t *app, unsigned seconds)
{
    if (app->running || !seconds || seconds > 10800u)
        return;
    app->duration_seconds = seconds;
    App_TimerReset(app);
}

/* Сброс сохраняет предыдущее значение регулятора */
void App_TimerReset(App_t *app)
{
    app->running = false;
    app->finished = false;
    app->left_ms = app->duration_seconds * 1000LL;
}

/* Срок обрабатывается одинаково в фоновом цикле и при нажатии паузы */
static void UpdateTimer(App_t *app, int64_t now)
{
    if (!app->running)
        return;
    app->left_ms = app->deadline_ms - now;
    if (app->left_ms > 0)
        return;
    app->running = false;
    app->finished = true;
    app->left_ms = 0;
    Pet_React(&app->pet, PET_SURPRISED, now, true);
    Effect(app, SOUND_TIMER);
}

/* Пауза хранит точный остаток, продолжение назначает новый срок */
void App_TimerToggle(App_t *app)
{
    int64_t now = App_Now();
    if (app->running) {
        UpdateTimer(app, now);
        app->running = false;
        return;
    }
    if (!app->left_ms)
        App_TimerReset(app);
    app->deadline_ms = now + app->left_ms;
    app->running = true;
}

/* Смена этапа отмечается тихим голосом без перехвата текущего экрана */
static void PomodoroNotice(App_t *app, int64_t now)
{
    if (app->alarms.ringing)
        return;
    if (app->pet.mood == PET_IDLE && !app->pet.tracking)
        Pet_React(&app->pet, PET_WINK, now, false);
    if (app->pet_face_visible)
        Effect(app, app->pomodoro.phase == POMODORO_WORK ? SOUND_WAKE : SOUND_DROWSY);
    else if (PetSounds(app))
        Audio_Command(AUDIO_NOTICE, app->settings.values[SET_VOLUME]);
}

void App_PomodoroToggle(App_t *app)
{
    int64_t now = App_Now();
    if (Pomodoro_Toggle(&app->pomodoro, now))
        PomodoroNotice(app, now);
}

/* Изменение расписания заменяет и его календарную привязку. */
bool App_ScheduleSaveDated(App_t *app, bool reminder, unsigned slot, AlarmConfig_t config, uint32_t date,
    uint32_t *write_serial)
{
    if (slot >= (reminder ? REMINDER_COUNT : ALARM_COUNT) || !Alarm_Valid(config) ||
        (date && (!config.enabled || config.days || !Alarm_DateValid(date))))
        return false;
    AlarmConfig_t *slots = reminder ? app->settings.reminders : app->settings.alarms;
    uint32_t *dates = reminder ? app->settings.reminder_dates : app->settings.alarm_dates;
    AlarmState_t *state = reminder ? &app->reminders : &app->alarms;
    uint32_t written = 0;
    bool added = !reminder && !(app->settings.alarm_slots & (1u << slot));
    if (added || memcmp(&slots[slot], &config, sizeof(config)) != 0 || dates[slot] != date) {
        if (!reminder)
            app->settings.alarm_slots |= 1u << slot;
        if (slots[slot].hour != config.hour || slots[slot].minute != config.minute || dates[slot] != date)
            state->last_day[slot] = 0;
        slots[slot] = config;
        dates[slot] = date;
        state->snooze_ms[slot] = 0;
        written = Services_Save(&app->settings);
    }
    if (write_serial)
        *write_serial = written;
    return true;
}

bool App_ScheduleSave(App_t *app, bool reminder, unsigned slot, AlarmConfig_t config, uint32_t *write_serial)
{
    if (slot >= (reminder ? REMINDER_COUNT : ALARM_COUNT))
        return false;
    const AlarmConfig_t *previous = &(reminder ? app->settings.reminders : app->settings.alarms)[slot];
    const uint32_t *dates = reminder ? app->settings.reminder_dates : app->settings.alarm_dates;
    uint32_t date = config.enabled && !config.days && config.hour == previous->hour &&
        config.minute == previous->minute ? dates[slot] : 0;
    return App_ScheduleSaveDated(app, reminder, slot, config, date, write_serial);
}

bool App_AlarmDeleteTracked(App_t *app, unsigned slot, uint32_t *write_serial)
{
    if (slot >= ALARM_COUNT || !(app->settings.alarm_slots & (1u << slot)))
        return false;
    app->settings.alarm_slots &= ~(1u << slot);
    app->settings.alarms[slot] = (AlarmConfig_t){ .hour = 7, .volume = 65 };
    app->settings.alarm_dates[slot] = 0;
    app->alarms.last_day[slot] = 0;
    app->alarms.snooze_ms[slot] = 0;
    app->alarms.ringing &= ~(1u << slot);
    uint32_t written = Services_Save(&app->settings);
    if (write_serial)
        *write_serial = written;
    return true;
}

bool App_AlarmDelete(App_t *app, unsigned slot)
{
    return App_AlarmDeleteTracked(app, slot, NULL);
}

void App_AlarmAcknowledge(App_t *app, bool snooze)
{
    Alarm_Acknowledge(&app->alarms, App_Now(), snooze);
    Audio_Alarm(0);
}

/* Одновременные сигналы используют наибольшую громкость */
static unsigned ScheduleVolume(const AlarmConfig_t *slots, unsigned count, uint32_t mask)
{
    unsigned volume = 0;
    for (unsigned slot = 0; slot < count; ++slot)
        if ((mask & (1u << slot)) && slots[slot].volume > volume)
            volume = slots[slot].volume;
    return volume;
}

/* Пустая маска дней означает один сигнал с последующим отключением */
static bool DisableOnce(AlarmConfig_t *slots, uint32_t *dates, unsigned count,
    const struct tm *now, uint32_t due)
{
    bool changed = false;
    for (unsigned slot = 0; slot < count; ++slot) {
        if (slots[slot].enabled && !slots[slot].days &&
            ((due & (1u << slot)) || Alarm_Expired(slots[slot], dates[slot], now))) {
            slots[slot].enabled = 0;
            dates[slot] = 0;
            changed = true;
        }
    }
    return changed;
}

/* Будильник и короткое напоминание используют общий календарь */
static void UpdateAlarms(App_t *app, int64_t now)
{
    const struct tm *date = app->sensors.clock_valid ? &app->sensors.date : NULL;
    uint32_t due = Alarm_Update(&app->alarms, app->settings.alarms, app->settings.alarm_dates, ALARM_COUNT, date, now);
    uint32_t reminders = Alarm_Update(&app->reminders, app->settings.reminders, app->settings.reminder_dates, REMINDER_COUNT, date, now);
    bool changed = DisableOnce(app->settings.alarms, app->settings.alarm_dates, ALARM_COUNT, date, due);
    changed |= DisableOnce(app->settings.reminders, app->settings.reminder_dates, REMINDER_COUNT, date, reminders);
    if (changed)
        Services_Save(&app->settings);
    if (due) {
        app->pet.tracking = false;
        Pet_React(&app->pet, PET_SURPRISED, now, true);
    }
    Audio_Alarm(ScheduleVolume(app->settings.alarms, ALARM_COUNT, app->alarms.ringing));
    if (reminders) {
        Alarm_Acknowledge(&app->reminders, now, false);
        app->reminder_notice = reminders;
        app->reminder_until_ms = now + 3000;
        if (!app->settings.dnd)
            Audio_Command(AUDIO_NOTICE, ScheduleVolume(app->settings.reminders, REMINDER_COUNT, reminders));
    }
}

/* Воспроизведение и запись доступны любому источнику команд */
void App_Audio(App_t *app, AudioCommand_t command)
{
    if (app->audio.ready)
        Audio_Command(command, 0);
}

/* Настройка меняется только после приема явной команды владельца. */
void App_RememberMusicOrigin(App_t *app, MusicOrigin_t origin)
{
    if ((unsigned)origin >= MUSIC_ORIGIN_COUNT || app->settings.music_origin == origin)
        return;
    app->settings.music_origin = (uint8_t)origin;
    Services_Save(&app->settings);
}

void App_SelectMusicOrigin(App_t *app, MusicOrigin_t origin)
{
    if ((unsigned)origin < MUSIC_ORIGIN_COUNT && Audio_Command(AUDIO_MUSIC_SOURCE, origin))
        App_RememberMusicOrigin(app, origin);
}

/* Интерфейс возвращается к плееру после приема действительного запроса. */
bool App_SelectTrack(const App_t *app, unsigned number)
{
    return app->audio.ready && number && number <= app->audio.track_total &&
        Audio_Command(AUDIO_TRACK_SELECT, number);
}

bool App_SeekMusic(const App_t *app, int seconds)
{
    return app->audio.music_seekable && Audio_Command(AUDIO_MUSIC_SEEK, seconds);
}

SpeechStatus_t App_SpeechStatus(const App_t *app)
{
    if (app->message_composing && app->audio.speech_status == SPEECH_STATUS_READY && app->audio.error)
        return SPEECH_STATUS_ERROR;
    return app->speech_report == SPEECH_STATUS_IDLE ? app->audio.speech_status : app->speech_report;
}

/* Закрытие освобождает фразу. Явная отмена завершает разговор. */
static void ClearSpeech(App_t *app, bool end_conversation, bool cue)
{
    if (end_conversation)
        SpeechGateway_EndConversation();
    if (app->speech_pending && !app->audio.speech_reply)
        SpeechGateway_Cancel(app->speech_serial);
    app->speech_pending = false;
    app->speech_action_request = 0;
    app->speech_end_requested = false;
    app->speech_listen_requested = false;
    app->speech_retry_used = false;
    app->voice_schedule_write = 0;
    app->speech_auto_send = false;
    app->speech_name_input = false;
    app->speech_report = SPEECH_STATUS_IDLE;
    app->speech_answer[0] = 0;
    app->speech_reply_kind = SPEECH_MESSAGE_AUTO;
    if (app->audio.ready)
        Audio_Command(AUDIO_SPEECH_CANCEL, cue && PetSounds(app));
}

void App_CancelSpeech(App_t *app)
{
    if (app->speech_name_input)
        ClearSpeech(app, false, false);
    else if (app->audio.speech_reply) {
        ClearSpeech(app, false, false);
        app->speech_report = SPEECH_STATUS_ANSWER;
    } else
        ClearSpeech(app, !SpeechGateway_HasInterruptedReply(), false);
}

void App_FinishWakeSpeech(App_t *app, bool cue)
{
    ClearSpeech(app, false, cue);
}

/* Голосовое прощание закрывает сеанс и отменяет продолжение прерванного ответа. */
void App_EndSpeech(App_t *app, bool cue)
{
    ClearSpeech(app, true, cue);
}

void App_LeaveSpeech(App_t *app, bool cue)
{
    ClearSpeech(app, !app->audio.speech_reply && !SpeechGateway_HasInterruptedReply(), cue);
    app->message_composing = false;
    app->message_reply_to[0] = 0;
}

void App_ToggleSpeech(App_t *app)
{
    SpeechStatus_t status = App_SpeechStatus(app);
    if (app->audio.speech_reply || app->speech_action_request || status == SPEECH_STATUS_SENDING ||
        status == SPEECH_STATUS_WAITING || status == SPEECH_STATUS_ACTIVE)
        App_CancelSpeech(app);
    else {
        app->speech_report = SPEECH_STATUS_IDLE;
        app->speech_answer[0] = 0;
        app->speech_reply_kind = SPEECH_MESSAGE_AUTO;
        App_Audio(app, app->message_composing ? AUDIO_MESSAGE_RECORD : AUDIO_SPEECH_START);
    }
}

/* Явный голосовой ввод имени использует штатный сегментатор речи. */
bool App_BeginNameInput(App_t *app)
{
    if (OtaUpdate_Busy() || !app->audio.speech_gateway || app->audio.mode != AUDIO_QUIET ||
        app->audio.speech_status == SPEECH_STATUS_READY || app->speech_pending || app->speech_action_request ||
        app->message_composing || app->alarms.ringing || SpeechGateway_Busy())
        return false;
    uint32_t request = app->speech_serial >= INT32_MAX - 1 ? 1 : app->speech_serial + 1;
    if (!Audio_WakeSpeech(false, request, AUDIO_WAKE_QUIET, "name_input"))
        return false;
    app->speech_serial = request;
    app->speech_name_input = true;
    app->speech_auto_send = true;
    app->speech_kind = SPEECH_MESSAGE_AUTO;
    app->speech_answer[0] = 0;
    app->speech_report = SPEECH_STATUS_IDLE;
    app->speech_clock_until_ms = 0;
    return true;
}

/* Завершённый снимок имени передаётся графике. Ошибка даёт пустой результат. */
bool App_NameInputResult(App_t *app, char *name, size_t capacity)
{
    if (!app->speech_name_input || app->speech_pending || app->speech_auto_send)
        return false;
    SpeechStatus_t status = App_SpeechStatus(app);
    if (status == SPEECH_STATUS_IDLE || status == SPEECH_STATUS_WAITING || status == SPEECH_STATUS_ACTIVE ||
        status == SPEECH_STATUS_SENDING || status == SPEECH_STATUS_READY)
        return false;
    strlcpy(name, app->speech_answer, capacity);
    App_CancelSpeech(app);
    return true;
}

/* Голосовая активация открывает штатный захват и разрешает одну отправку. */
bool App_BeginWakeSpeech(App_t *app, bool first_question, bool music_button, bool wake_over_music)
{
    if (OtaUpdate_Busy())
        return false;
    uint32_t request = app->speech_serial >= INT32_MAX - 1 ? 1 : app->speech_serial + 1;
    AudioWakeMusic_t music = music_button || wake_over_music ? AUDIO_WAKE_DUCK_MUSIC : AUDIO_WAKE_QUIET;
    bool ready = app->audio.mode == AUDIO_QUIET || (music != AUDIO_WAKE_QUIET && app->audio.mode == AUDIO_MUSIC);
    bool sounds = PetSounds(app);
    const char *reason = music_button ? "button" : wake_over_music ? "music_wake" :
        first_question ? "quiet_wake" : "followup";
    if (!app->audio.speech_gateway || !ready ||
        app->audio.speech_status == SPEECH_STATUS_READY || app->speech_pending || app->speech_action_request || app->speech_end_requested ||
        app->message_composing || app->alarms.ringing || (!music_button && !sounds) ||
        !Audio_WakeSpeech(first_question && sounds, request, music, reason))
        return false;
    app->speech_serial = request;
    if (first_question)
        app->speech_retry_used = false;
    Pet_React(&app->pet, PET_WAKE, App_Now(), true);
    app->speech_kind = SPEECH_MESSAGE_AUTO;
    app->speech_reply_kind = SPEECH_MESSAGE_AUTO;
    app->speech_answer[0] = 0;
    app->speech_report = SPEECH_STATUS_IDLE;
    app->speech_auto_send = true;
    app->speech_listen_requested = false;
    app->speech_clock_until_ms = 0;
    return true;
}

/* Аудиозадача уже сохраняет начало реплики, токен разговора остаётся у шлюза. */
void App_ContinueAfterBarge(App_t *app)
{
    app->speech_action_request = 0;
    app->speech_kind = SPEECH_MESSAGE_AUTO;
    app->speech_reply_kind = SPEECH_MESSAGE_AUTO;
    app->speech_answer[0] = 0;
    app->speech_report = SPEECH_STATUS_IDLE;
    app->speech_pending = false;
    app->speech_auto_send = true;
    app->speech_listen_requested = true;
    app->speech_clock_until_ms = 0;
}

bool App_CanSendSpeech(const App_t *app)
{
    if (app->speech_action_request)
        return false;
    SpeechStatus_t status = App_SpeechStatus(app);
    if (app->message_composing)
        return app->audio.card && app->audio.speech_status == SPEECH_STATUS_READY && !app->audio.speech_playing;
    return app->audio.speech_gateway && app->audio.speech_status == SPEECH_STATUS_READY && !app->audio.speech_playing &&
        (status == SPEECH_STATUS_READY || status == SPEECH_STATUS_GATEWAY_ERROR || status == SPEECH_STATUS_OFFLINE ||
            status == SPEECH_STATUS_SYNC_TIME || status == SPEECH_STATUS_TIMEOUT);
}

/* Готовая автоматическая реплика ждёт подтверждения UTC только при действующем Wi-Fi. */
static bool AutoSpeechReady(App_t *app)
{
    // Буфер новой реплики ждёт, пока прерванный поток освободит голосовое соединение.
    if (app->message_composing || SpeechGateway_Busy())
        return false;
    enum { WAIT_FOR_CLOCK_MS = 16000 }; // Срок ожидания UTC после окончания записи, мс
    time_t utc;
    uint32_t serial;
    if (NetworkClock_Now(&utc, &serial))
        return true;
    NetworkStatus_t network;
    Network_Status(&network);
    if (network.phase != NETWORK_ONLINE)
        return true;
    int64_t now = App_Now();
    if (!app->speech_clock_until_ms)
        app->speech_clock_until_ms = now + WAIT_FOR_CLOCK_MS;
    return now >= app->speech_clock_until_ms;
}

void App_SendSpeech(App_t *app)
{
    if (!App_CanSendSpeech(app))
        return;
    if (app->message_composing) {
        Audio_DraftMessage(app->speech_kind, app->message_reply_to);
        return;
    }
    app->speech_serial = app->speech_serial >= INT32_MAX - 1 ? 1 : app->speech_serial + 1;
    app->speech_reply_kind = SPEECH_MESSAGE_AUTO;
    app->speech_pending = Audio_SendSpeech(app->speech_serial, app->speech_kind);
    app->speech_report = app->speech_pending ? SPEECH_STATUS_SENDING : SPEECH_STATUS_GATEWAY_ERROR;
}

MessageReceive_t App_MessageReceive(App_t *app, const Message_t *entry)
{
    MessageReceive_t result = Messages_Receive(&app->messages, entry);
    if (result == MESSAGE_ACCEPTED) {
        app->message_notice = entry->type;
        app->message_notice_handled = false;
    }
    return result;
}

void App_ClearMessagePlaybackError(App_t *app)
{
    app->message_error = AUDIO_MESSAGE_ERROR_NONE;
    app->message_error_id[0] = 0;
    app->message_error_from_archive = false;
}

/* Ошибка сохраняется вместе с исходным сообщением, даже после выхода из истории. */
static bool MessagePlaybackFailure(App_t *app, const char *id, bool archive, AudioMessageError_t reason)
{
    app->message_error = reason;
    strlcpy(app->message_error_id, id, sizeof(app->message_error_id));
    app->message_error_from_archive = archive;
    return false;
}

const char *App_MessagePlaybackError(const App_t *app, const char *id)
{
    if (app->message_error == AUDIO_MESSAGE_ERROR_NONE ||
            (id ? strcmp(id, app->message_error_id) : app->message_error_from_archive))
        return NULL;
    switch (app->message_error) {
    case AUDIO_MESSAGE_ERROR_VOLUME: return "Громкость 0. Увеличьте громкость";
    case AUDIO_MESSAGE_ERROR_CARD: return "Карта памяти недоступна";
    case AUDIO_MESSAGE_ERROR_FILE: return "Не удалось открыть запись";
    case AUDIO_MESSAGE_ERROR_BUSY: return "Звук занят. Попробуйте ещё раз";
    case AUDIO_MESSAGE_ERROR_SIGNAL: return "Звучит будильник или таймер";
    case AUDIO_MESSAGE_ERROR_READ: return "Не удалось воспроизвести запись";
    case AUDIO_MESSAGE_ERROR_UNAVAILABLE: return "Звук недоступен";
    default: return NULL;
    }
}

static bool PlayMessageEntry(App_t *app, const Message_t *entry, bool archive)
{
    if (!entry)
        return false;
    App_ClearMessagePlaybackError(app);
    if (Messages_Current(&app->messages))
        return MessagePlaybackFailure(app, entry->id, archive, AUDIO_MESSAGE_ERROR_BUSY);
    if (!app->audio.ready)
        return MessagePlaybackFailure(app, entry->id, archive, AUDIO_MESSAGE_ERROR_UNAVAILABLE);
    if (entry->audio_id[0]) {
        if (!app->audio.card)
            return MessagePlaybackFailure(app, entry->id, archive, AUDIO_MESSAGE_ERROR_CARD);
        if (!Setting_Value(&app->settings, SET_VOLUME))
            return MessagePlaybackFailure(app, entry->id, archive, AUDIO_MESSAGE_ERROR_VOLUME);
        if (app->alarms.ringing || app->finished)
            return MessagePlaybackFailure(app, entry->id, archive, AUDIO_MESSAGE_ERROR_SIGNAL);
    }
    uint32_t attempt = archive ? Messages_StartArchive(&app->messages, entry) : Messages_Start(&app->messages, entry->id);
    if (!attempt)
        return MessagePlaybackFailure(app, entry->id, archive, AUDIO_MESSAGE_ERROR_BUSY);
    if (!Audio_PlayMessage(attempt, entry)) {
        MessagePlaybackFailure(app, entry->id, archive, AUDIO_MESSAGE_ERROR_BUSY);
        Messages_Stop(&app->messages, attempt);
        return false;
    }
    app->message_play_from_archive = archive;
    if (!entry->audio_id[0]) {
        strlcpy(app->speech_answer, entry->text, sizeof(app->speech_answer));
        app->speech_reply_kind = entry->type;
        app->speech_report = SPEECH_STATUS_ANSWER;
    }
    return true;
}

bool App_MessagePlay(App_t *app, bool repeat)
{
    return PlayMessageEntry(app, repeat ? Messages_Last(&app->messages) : Messages_Next(&app->messages), false);
}

bool App_MessagePlayArchive(App_t *app, const MessageArchiveEntry_t *entry)
{
    return entry && PlayMessageEntry(app, &entry->message, true);
}

bool App_MessageStop(App_t *app)
{
    return Messages_Current(&app->messages) && Audio_StopMessage(app->messages.attempt);
}

bool App_MessageCanCompose(const App_t *app, bool reply)
{
    char peer[MESSAGE_ID_BYTES];
    MessagePairState_t pair = MessageService_PairState();
    if (!app->audio.card || !app->audio.ready || (pair != MESSAGE_PAIR_ACTIVE && pair != MESSAGE_PAIR_OFFLINE_ACTIVE) ||
        !MessageService_CopyPair(NULL, peer))
        return false;
    const Message_t *entry = reply ? Messages_Last(&app->messages) : NULL;
    return !reply || (entry && !strcmp(entry->sender_id, peer));
}

bool App_MessageCompose(App_t *app, bool reply)
{
    if (!App_MessageCanCompose(app, reply) || app->speech_pending || app->speech_action_request || Messages_Current(&app->messages) ||
        app->audio.mode != AUDIO_QUIET || app->audio.speech_reply || app->audio.speech_playing ||
        !Audio_Command(AUDIO_MESSAGE_RECORD, 0))
        return false;
    app->message_composing = true;
    app->message_reply_to[0] = 0;
    if (reply)
        strlcpy(app->message_reply_to, Messages_Last(&app->messages)->id, sizeof(app->message_reply_to));
    app->speech_auto_send = false;
    app->speech_report = SPEECH_STATUS_IDLE;
    app->speech_answer[0] = 0;
    app->speech_reply_kind = SPEECH_MESSAGE_AUTO;
    return true;
}

bool App_MessageSendEvent(const App_t *app, uint32_t serial, MessageEvent_t event)
{
    return App_MessageCanCompose(app, false) && Audio_SendMessageEvent(serial, event);
}

/* Результат аудиозадачи принадлежит только тому запуску, который еще открыт. */
static void UpdateMessages(App_t *app)
{
    AudioMessageIncoming_t incoming;
    if (Messages_CanReceive(&app->messages) && Audio_NextMessage(&incoming)) {
        if (incoming.notify)
            App_MessageReceive(app, &incoming.entry);
        else
            Messages_Receive(&app->messages, &incoming.entry);
    }
    const Message_t *playing = Messages_Current(&app->messages);
    if (playing && app->audio.message_attempt == app->messages.attempt) {
        if (app->audio.message_status == AUDIO_MESSAGE_FINISHED) {
            app->message_actions = Messages_Finish(&app->messages, app->audio.message_attempt);
            App_ClearMessagePlaybackError(app);
        } else if (app->audio.message_status == AUDIO_MESSAGE_INTERRUPTED || app->audio.message_status == AUDIO_MESSAGE_ERROR) {
            if (app->audio.message_status == AUDIO_MESSAGE_ERROR) {
                AudioMessageError_t reason = app->audio.message_error_reason;
                MessagePlaybackFailure(app, playing->id, app->message_play_from_archive,
                    reason == AUDIO_MESSAGE_ERROR_NONE ? AUDIO_MESSAGE_ERROR_UNAVAILABLE : reason);
            } else
                App_ClearMessagePlaybackError(app);
            Messages_Stop(&app->messages, app->audio.message_attempt);
        }
    }
    bool music = app->audio.mode == AUDIO_MUSIC; // Уведомление смешивается с текущим треком
    if (app->message_notice == SPEECH_MESSAGE_AUTO || Messages_Current(&app->messages) || app->alarms.ringing ||
        (!music && app->audio.mode != AUDIO_QUIET))
        return;
    if (music || !app->pet_face_visible) {
        if (!app->message_notice_handled)
            app->message_notice_handled = Night(app) || !PetSounds(app) ||
                Audio_Command(AUDIO_NOTICE, app->settings.values[SET_VOLUME]);
        return;
    }
    SpeechMessageKind_t kind = app->message_notice;
    app->message_notice = SPEECH_MESSAGE_AUTO;
    if (!Night(app) && !app->settings.dnd) {
        PetMood_t mood = kind == SPEECH_MESSAGE_WISH ? PET_LOVE : PET_HAPPY;
        if (app->message_notice_handled)
            Pet_React(&app->pet, mood, App_Now(), true);
        else
            Contact(app, mood, SOUND_JOY, false);
    }
}

/* Последняя запись содержит и предыдущие изменения расписаний из того же плана. */
static SpeechStatus_t SaveVoiceSchedule(App_t *app, bool reminder, unsigned slot, AlarmConfig_t config, uint32_t date)
{
    uint32_t serial;
    if (!App_ScheduleSaveDated(app, reminder, slot, config, date, &serial))
        return SPEECH_STATUS_ERROR;
    if (serial)
        app->voice_schedule_write = serial;
    return serial || !app->sensors.storage_error ? SPEECH_STATUS_APPLIED : SPEECH_STATUS_ERROR;
}

/* Голосовое расписание занимает свободную позицию и сохраняет локальную дату. */
static SpeechStatus_t VoiceSchedule(App_t *app, VoiceCommand_t command, int value)
{
    bool reminder = command >= VOICE_COMMAND_REMINDER_TODAY;
    const AlarmConfig_t *slots = reminder ? app->settings.reminders : app->settings.alarms;
    const uint32_t *dates = reminder ? app->settings.reminder_dates : app->settings.alarm_dates;
    AlarmState_t *state = reminder ? &app->reminders : &app->alarms;
    if (command == VOICE_COMMAND_ALARM_OFF || command == VOICE_COMMAND_REMINDER_OFF) {
        unsigned slot = value - 1;
        AlarmConfig_t config = slots[slot];
        config.enabled = 0;
        state->snooze_ms[slot] = 0;
        state->ringing &= ~(1u << slot);
        return SaveVoiceSchedule(app, reminder, slot, config, 0);
    }

    if (!app->sensors.clock_valid)
        return SPEECH_STATUS_SYNC_TIME;
    const struct tm *now = &app->sensors.date;
    bool passed = value <= now->tm_hour * 60 + now->tm_min;
    bool next = command == VOICE_COMMAND_ALARM_NEXT || command == VOICE_COMMAND_REMINDER_NEXT;
    bool tomorrow = command == VOICE_COMMAND_ALARM_TOMORROW || command == VOICE_COMMAND_REMINDER_TOMORROW ||
        (next && passed);
    uint32_t date = Alarm_Date(now, tomorrow);
    if (!date || (passed && !tomorrow))
        return SPEECH_STATUS_BUSY;

    unsigned count = reminder ? REMINDER_COUNT : ALARM_COUNT;
    unsigned free_slot = count;
    for (unsigned slot = 0; slot < count; ++slot) {
        const AlarmConfig_t *config = &slots[slot];
        if (config->enabled && dates[slot] == date && config->hour * 60 + config->minute == value)
            return SPEECH_STATUS_APPLIED;
        bool free = reminder ? !config->enabled : !(app->settings.alarm_slots & (1u << slot));
        if (free && !state->snooze_ms[slot] && !(state->ringing & (1u << slot)) && free_slot == count)
            free_slot = slot;
    }
    if (free_slot == count)
        return SPEECH_STATUS_BUSY;

    AlarmConfig_t config = {
        .hour = value / 60,
        .minute = value % 60,
        .volume = slots[free_slot].volume,
        .enabled = 1
    };
    return SaveVoiceSchedule(app, reminder, free_slot, config, date);
}

/* Диктофон принимает команды только при доступном аудиотракте. */
static SpeechStatus_t VoiceRecorder(App_t *app, VoiceCommand_t command)
{
    bool stop = command == VOICE_COMMAND_REC_STOP;
    bool play = command == VOICE_COMMAND_REC_PLAY;
    if (!app->audio.ready || app->alarms.ringing || (play && !app->audio.saved))
        return SPEECH_STATUS_BUSY;
    if (stop) {
        if (app->audio.mode != AUDIO_RECORD &&
            (app->audio.mode != AUDIO_REPLAY || Messages_Current(&app->messages)))
            return SPEECH_STATUS_BUSY;
    }
    else if (app->audio.mode != AUDIO_QUIET)
        return SPEECH_STATUS_BUSY;
    if (!Audio_Command(stop ? AUDIO_STOP : play ? AUDIO_LAST : AUDIO_CAPTURE, 0))
        return SPEECH_STATUS_BUSY;
    if (!stop)
        app->voice_view = VOICE_VIEW_RECORDER;
    return SPEECH_STATUS_APPLIED;
}

/* Подтвержденный текст выбирает действие через обычные прикладные команды. */
static SpeechStatus_t ApplyVoiceCommand(App_t *app, VoiceCommand_t command, int value, bool confirmed)
{
    switch (command) {
    case VOICE_COMMAND_OPEN:
        app->voice_view = value;
        return SPEECH_STATUS_APPLIED;
    case VOICE_COMMAND_VOLUME_UP:
    case VOICE_COMMAND_VOLUME_DOWN: {
        int current = Setting_Value(&app->settings, SET_VOLUME);
        int level = (int)Setting_VolumeLevel(current) + (command == VOICE_COMMAND_VOLUME_UP ? 1 : -1);
        if (level >= 0 && level <= VOLUME_LEVEL_MAX)
            App_Adjust(app, SET_VOLUME, level * VOLUME_LEVEL_STEP - current);
        return SPEECH_STATUS_APPLIED;
    }
    case VOICE_COMMAND_VOLUME_SET:
        App_Adjust(app, SET_VOLUME, (int)value - Setting_Value(&app->settings, SET_VOLUME));
        return SPEECH_STATUS_APPLIED;
    case VOICE_COMMAND_BRIGHTNESS_SET:
        App_Adjust(app, SET_LIGHT, (int)value - Setting_Value(&app->settings, SET_LIGHT));
        return SPEECH_STATUS_APPLIED;
    case VOICE_COMMAND_DND_ON:
    case VOICE_COMMAND_DND_OFF:
        App_Adjust(app, SET_DND, (command == VOICE_COMMAND_DND_ON) - (int)app->settings.dnd);
        return SPEECH_STATUS_APPLIED;
    case VOICE_COMMAND_MUSIC_STOP:
        return app->audio.ready && Audio_Command(AUDIO_MUSIC_STOP, 0) ? SPEECH_STATUS_APPLIED : SPEECH_STATUS_BUSY;
    case VOICE_COMMAND_MUSIC_SEEK:
        return app->audio.music_seekable && Audio_Command(AUDIO_MUSIC_SEEK, value) ?
            SPEECH_STATUS_APPLIED : SPEECH_STATUS_BUSY;
    case VOICE_COMMAND_MUSIC_NEXT:
    case VOICE_COMMAND_MUSIC_PREVIOUS:
        if (!app->audio.ready || app->alarms.ringing || app->audio.mode == AUDIO_RECORD ||
            app->audio.mode == AUDIO_REPLAY || app->audio.mode == AUDIO_SPEECH)
            return SPEECH_STATUS_BUSY;
        return Audio_Command(command == VOICE_COMMAND_MUSIC_NEXT ? AUDIO_NEXT : AUDIO_PREVIOUS, 0) ?
            SPEECH_STATUS_APPLIED : SPEECH_STATUS_BUSY;
    case VOICE_COMMAND_MUSIC_PLAY:
    case VOICE_COMMAND_MUSIC_PAUSE: {
        bool play = command == VOICE_COMMAND_MUSIC_PLAY;
        if (!app->audio.ready || (play && (app->alarms.ringing || app->audio.mode == AUDIO_RECORD ||
            app->audio.mode == AUDIO_REPLAY || app->audio.mode == AUDIO_SPEECH)))
            return SPEECH_STATUS_BUSY;
        AudioCommand_t operation = play ? AUDIO_VOICE_MUSIC_PLAY : AUDIO_MUSIC_PAUSE;
        bool queued = confirmed ? Audio_CommandConfirmed(operation, 0) : Audio_Command(operation, 0);
        return queued ?
            SPEECH_STATUS_APPLIED : SPEECH_STATUS_BUSY;
    }
    case VOICE_COMMAND_TIMER_START:
    case VOICE_COMMAND_TIMER_PAUSE:
        if (app->running != (command == VOICE_COMMAND_TIMER_START))
            App_TimerToggle(app);
        return SPEECH_STATUS_APPLIED;
    case VOICE_COMMAND_TIMER_RESET:
        App_TimerReset(app);
        return SPEECH_STATUS_APPLIED;
    case VOICE_COMMAND_TIMER_MINUTES:
        if (app->running)
            return SPEECH_STATUS_BUSY;
        App_Duration(app, value);
        return SPEECH_STATUS_APPLIED;
    case VOICE_COMMAND_STOPWATCH_START:
    case VOICE_COMMAND_STOPWATCH_PAUSE:
        if (app->stopwatch.running != (command == VOICE_COMMAND_STOPWATCH_START))
            Stopwatch_Toggle(&app->stopwatch, App_Now());
        return SPEECH_STATUS_APPLIED;
    case VOICE_COMMAND_STOPWATCH_RESET:
        Stopwatch_Reset(&app->stopwatch);
        return SPEECH_STATUS_APPLIED;
    case VOICE_COMMAND_POMODORO_START:
    case VOICE_COMMAND_POMODORO_PAUSE:
        if ((app->pomodoro.state == POMODORO_RUNNING) != (command == VOICE_COMMAND_POMODORO_START))
            App_PomodoroToggle(app);
        return SPEECH_STATUS_APPLIED;
    case VOICE_COMMAND_POMODORO_RESET:
        Pomodoro_Reset(&app->pomodoro);
        return SPEECH_STATUS_APPLIED;
    case VOICE_COMMAND_ALARM_TODAY:
    case VOICE_COMMAND_ALARM_TOMORROW:
    case VOICE_COMMAND_ALARM_NEXT:
    case VOICE_COMMAND_ALARM_OFF:
    case VOICE_COMMAND_REMINDER_TODAY:
    case VOICE_COMMAND_REMINDER_TOMORROW:
    case VOICE_COMMAND_REMINDER_NEXT:
    case VOICE_COMMAND_REMINDER_OFF:
        return VoiceSchedule(app, command, value);
    case VOICE_COMMAND_ALARM_STOP:
    case VOICE_COMMAND_ALARM_SNOOZE:
        if (!app->alarms.ringing)
            return SPEECH_STATUS_BUSY;
        App_AlarmAcknowledge(app, command == VOICE_COMMAND_ALARM_SNOOZE);
        return SPEECH_STATUS_APPLIED;
    case VOICE_COMMAND_REC_START:
    case VOICE_COMMAND_REC_STOP:
    case VOICE_COMMAND_REC_PLAY:
        return VoiceRecorder(app, command);
    case VOICE_COMMAND_MESSAGE_PLAY:
    case VOICE_COMMAND_MESSAGE_REPEAT: {
        bool repeat = command == VOICE_COMMAND_MESSAGE_REPEAT;
        const Message_t *entry = repeat ? Messages_Last(&app->messages) : Messages_Next(&app->messages);
        if (!entry || !App_MessagePlay(app, repeat))
            return SPEECH_STATUS_BUSY;
        return entry->audio_id[0] ? SPEECH_STATUS_APPLIED : SPEECH_STATUS_ANSWER;
    }
    case VOICE_COMMAND_MESSAGE_STOP:
        return App_MessageStop(app) ? SPEECH_STATUS_APPLIED : SPEECH_STATUS_BUSY;
    case VOICE_COMMAND_MESSAGE_NEW:
    case VOICE_COMMAND_MESSAGE_REPLY:
        return App_MessageCompose(app, command == VOICE_COMMAND_MESSAGE_REPLY) ?
            SPEECH_STATUS_APPLIED : SPEECH_STATUS_BUSY;
    default:
        return SPEECH_STATUS_UNKNOWN;
    }
}

/* Операции каталога сохраняют приоритет записи и будильника. */
static SpeechStatus_t ApplyVoiceMusic(App_t *app, VoiceMusicAction_t action, bool confirmed)
{
    if (!app->audio.ready)
        return SPEECH_STATUS_BUSY;
    if (action.kind == VOICE_MUSIC_ORDER)
        return Audio_Command(AUDIO_MUSIC_ORDER_SET, action.order) ? SPEECH_STATUS_APPLIED : SPEECH_STATUS_BUSY;
    if (app->alarms.ringing || app->audio.mode == AUDIO_RECORD || app->audio.mode == AUDIO_REPLAY ||
        app->audio.mode == AUDIO_SPEECH)
        return SPEECH_STATUS_BUSY;
    if (action.kind == VOICE_MUSIC_START_SOURCE || action.kind == VOICE_MUSIC_FIND) {
        bool found = action.kind == VOICE_MUSIC_FIND;
        MusicOrigin_t origin = action.origin;
        bool connected;
        if (origin != MUSIC_ORIGIN_LOCAL && (!app->audio.music_service_configured ||
            (HostedMusic_Account(origin, &connected) && !connected)))
            return SPEECH_STATUS_BUSY;
        bool queued;
        if (confirmed)
            queued = found ? Audio_PlayFoundTrackConfirmed(origin, action.ticket) : Audio_CommandConfirmed(AUDIO_MUSIC_START_SOURCE, origin);
        else
            queued = found ? Audio_PlayFoundTrack(origin, action.ticket) : Audio_Command(AUDIO_MUSIC_START_SOURCE, origin);
        if (!queued)
            return SPEECH_STATUS_BUSY;
        App_RememberMusicOrigin(app, origin);
        return SPEECH_STATUS_APPLIED;
    }
    if (app->audio.music_origin != MUSIC_ORIGIN_LOCAL || action.generation != app->audio.track_generation ||
        action.index >= app->audio.track_total)
        return SPEECH_STATUS_BUSY;
    bool queued = confirmed ? Audio_PlayTrackConfirmed(action.generation, action.index) :
        Audio_PlayTrack(action.generation, action.index);
    return queued ? SPEECH_STATUS_APPLIED : SPEECH_STATUS_BUSY;
}

/* Короткая реплика относится к принятому действию. Запуск музыки подтверждает сам плеер. */
static void SpeakVoiceAction(App_t *app, VoiceCommand_t command, VoiceMusicAction_t music, int value, SpeechStatus_t status, unsigned previous_volume)
{
    AudioActionVoice_t phrase;
    int number = -1; // Параметр подтверждения либо отсутствие числа
    AudioActionValue_t units = ACTION_VALUE_NONE; // Единица числового параметра
    unsigned confirmation_volume = 0; // Обычная громкость либо уровень до её выключения
    if (status == SPEECH_STATUS_BUSY || status == SPEECH_STATUS_ERROR || status == SPEECH_STATUS_UNKNOWN)
        phrase = ACTION_VOICE_UNAVAILABLE;
    else if (status != SPEECH_STATUS_APPLIED && !(status == SPEECH_STATUS_ANSWER &&
        (command == VOICE_COMMAND_MESSAGE_PLAY || command == VOICE_COMMAND_MESSAGE_REPEAT)))
        return;
    else if ((music.kind != VOICE_MUSIC_NONE && music.kind != VOICE_MUSIC_ORDER) ||
        command == VOICE_COMMAND_MUSIC_PLAY)
        return;
    else if (music.kind == VOICE_MUSIC_ORDER) {
        static const AudioActionVoice_t modes[PLAY_ORDER_COUNT] = {
            [PLAY_ORDER_SINGLE] = ACTION_VOICE_ORDER_SINGLE, [PLAY_ORDER_REPEAT] = ACTION_VOICE_ORDER_TRACK,
            [PLAY_ORDER_SHUFFLE] = ACTION_VOICE_ORDER_SHUFFLE, [PLAY_ORDER_REPEAT_ALL] = ACTION_VOICE_ORDER_ALL
        };
        phrase = modes[music.order];
    }
    else {
        switch (command) {
        case VOICE_COMMAND_OPEN: phrase = ACTION_VOICE_OPEN; break;
        case VOICE_COMMAND_VOLUME_UP: phrase = ACTION_VOICE_LOUDER; break;
        case VOICE_COMMAND_VOLUME_DOWN: phrase = ACTION_VOICE_QUIETER;
            if (!Setting_Value(&app->settings, SET_VOLUME))
                confirmation_volume = previous_volume;
            break;
        case VOICE_COMMAND_VOLUME_SET:
            phrase = ACTION_VOICE_VOLUME_VALUE;
            number = Setting_VolumeLevel(value);
            if (!value)
                confirmation_volume = previous_volume;
            break;
        case VOICE_COMMAND_BRIGHTNESS_SET: phrase = ACTION_VOICE_BRIGHTNESS_VALUE; number = value; break;
        case VOICE_COMMAND_DND_ON: phrase = ACTION_VOICE_QUIET_ON; confirmation_volume = previous_volume; break;
        case VOICE_COMMAND_DND_OFF: phrase = ACTION_VOICE_QUIET_OFF;
            if (PetSounds(app))
                confirmation_volume = Setting_Value(&app->settings, SET_VOLUME);
            break;
        case VOICE_COMMAND_MUSIC_NEXT: phrase = ACTION_VOICE_NEXT; break;
        case VOICE_COMMAND_MUSIC_PREVIOUS: phrase = ACTION_VOICE_PREVIOUS; break;
        case VOICE_COMMAND_MUSIC_SEEK:
            phrase = value < 0 ? ACTION_VOICE_SEEK_BACKWARD : ACTION_VOICE_SEEK_FORWARD;
            number = value < 0 ? -value : value;
            units = ACTION_VALUE_SECONDS;
            break;
        case VOICE_COMMAND_MUSIC_PAUSE: case VOICE_COMMAND_TIMER_PAUSE:
        case VOICE_COMMAND_STOPWATCH_PAUSE: case VOICE_COMMAND_POMODORO_PAUSE: phrase = ACTION_VOICE_PAUSE; break;
        case VOICE_COMMAND_MUSIC_STOP: case VOICE_COMMAND_REC_STOP:
        case VOICE_COMMAND_MESSAGE_STOP: case VOICE_COMMAND_ALARM_STOP: phrase = ACTION_VOICE_STOP; break;
        case VOICE_COMMAND_TIMER_START: case VOICE_COMMAND_STOPWATCH_START:
        case VOICE_COMMAND_POMODORO_START: phrase = ACTION_VOICE_START; break;
        case VOICE_COMMAND_TIMER_RESET: case VOICE_COMMAND_STOPWATCH_RESET:
        case VOICE_COMMAND_POMODORO_RESET: phrase = ACTION_VOICE_RESET; break;
        case VOICE_COMMAND_TIMER_MINUTES: phrase = ACTION_VOICE_DURATION_VALUE; number = value; units = ACTION_VALUE_MINUTES; break;
        case VOICE_COMMAND_ALARM_TODAY: case VOICE_COMMAND_ALARM_TOMORROW:
        case VOICE_COMMAND_ALARM_NEXT: phrase = ACTION_VOICE_ALARM_ON; number = value; units = ACTION_VALUE_CLOCK; break;
        case VOICE_COMMAND_ALARM_OFF: phrase = ACTION_VOICE_ALARM_OFF; break;
        case VOICE_COMMAND_ALARM_SNOOZE: phrase = ACTION_VOICE_SNOOZE; break;
        case VOICE_COMMAND_REMINDER_TODAY: case VOICE_COMMAND_REMINDER_TOMORROW:
        case VOICE_COMMAND_REMINDER_NEXT: phrase = ACTION_VOICE_REMINDER_ON; number = value; units = ACTION_VALUE_CLOCK; break;
        case VOICE_COMMAND_REMINDER_OFF: phrase = ACTION_VOICE_REMINDER_OFF; break;
        case VOICE_COMMAND_REC_START: phrase = ACTION_VOICE_RECORD; break;
        case VOICE_COMMAND_REC_PLAY: case VOICE_COMMAND_MESSAGE_PLAY:
        case VOICE_COMMAND_MESSAGE_REPEAT: phrase = ACTION_VOICE_PLAY; break;
        case VOICE_COMMAND_MESSAGE_NEW: phrase = ACTION_VOICE_MESSAGE_NEW; break;
        case VOICE_COMMAND_MESSAGE_REPLY: phrase = ACTION_VOICE_MESSAGE_REPLY; break;
        default: phrase = ACTION_VOICE_DONE; break;
        }
    }
    Audio_ActionVoice(phrase, number, units, confirmation_volume);
}

/* Каталог сверяется перед первым действием. После отказа следующие действия не выполняются. */
static SpeechStatus_t ApplyVoicePlan(App_t *app, const char *text, bool music_only, bool confirmed)
{
    VoicePlan_t plan;
    if (!(music_only ? VoiceCommand_MusicPlan(text, &plan) : VoiceCommand_Plan(text, false, &plan))) {
        if (!music_only)
            SpeakVoiceAction(app, VOICE_COMMAND_NONE, (VoiceMusicAction_t){0}, 0, SPEECH_STATUS_UNKNOWN, 0);
        return SPEECH_STATUS_UNKNOWN;
    }
    for (unsigned index = 0; index < plan.count; ++index) {
        VoiceMusicAction_t music = plan.steps[index].music;
        if (music.kind == VOICE_MUSIC_SELECT &&
            (music.generation != app->audio.track_generation || music.index >= app->audio.track_total)) {
            SpeakVoiceAction(app, VOICE_COMMAND_NONE, music, 0, SPEECH_STATUS_BUSY, 0);
            return SPEECH_STATUS_BUSY;
        }
    }
    for (unsigned index = 0; index < plan.count; ++index) {
        VoicePlanStep_t step = plan.steps[index];
        unsigned previous_volume = PetSounds(app) ? Setting_Value(&app->settings, SET_VOLUME) : 0;
        SpeechStatus_t result = step.music.kind != VOICE_MUSIC_NONE ? ApplyVoiceMusic(app, step.music, confirmed) :
            ApplyVoiceCommand(app, step.command, step.value, confirmed);
        if (!confirmed || result == SPEECH_STATUS_ERROR || result == SPEECH_STATUS_UNKNOWN || result == SPEECH_STATUS_BUSY)
            SpeakVoiceAction(app, step.command, step.music, step.value, result, previous_volume);
        if (result != SPEECH_STATUS_APPLIED)
            return result;
    }
    return SPEECH_STATUS_APPLIED;
}

/* Разбор одинаков для отдельной команды и команды после озвучки. */
static SpeechStatus_t ApplyVoiceText(App_t *app, const char *text, bool confirmed)
{
    if (!strncmp(text, "PLAN ", sizeof("PLAN ") - 1))
        return ApplyVoicePlan(app, text, false, confirmed);
    VoiceMusicAction_t action = VoiceCommand_Music(text);
    VoiceCommand_t command = action.kind == VOICE_MUSIC_NONE ? VoiceCommand_Parse(text) : VOICE_COMMAND_NONE;
    unsigned previous_volume = PetSounds(app) ? Setting_Value(&app->settings, SET_VOLUME) : 0;
    SpeechStatus_t result = action.kind != VOICE_MUSIC_NONE ? ApplyVoiceMusic(app, action, confirmed) :
        ApplyVoiceCommand(app, command, 0, confirmed);
    if (!confirmed || result == SPEECH_STATUS_ERROR || result == SPEECH_STATUS_UNKNOWN || result == SPEECH_STATUS_BUSY)
        SpeakVoiceAction(app, command, action, 0, result, previous_volume);
    return result;
}

/* Озвученная команда исполняется один раз после выхода последнего PCM в динамик. */
static void CompleteVoiceAction(App_t *app)
{
    uint32_t request = app->speech_action_request;
    if (!request)
        return;
    if (request != app->speech_serial || app->audio.speech_reply_failed == request) {
        app->speech_action_request = 0;
        if (app->audio.mode != AUDIO_SPEECH) {
            app->speech_report = SPEECH_STATUS_ERROR;
            Audio_Command(AUDIO_ACTION_VOICE, ACTION_VOICE_UNAVAILABLE);
        }
        return;
    }
    if (app->audio.speech_reply_completed != request)
        return;
    app->speech_action_request = 0;
    if (!strcmp(app->speech_action, "DIALOGUE END")) {
        app->speech_end_requested = true;
        return;
    }
    app->speech_report = ApplyVoiceText(app, app->speech_action, true);
    if (app->voice_schedule_write && app->speech_report == SPEECH_STATUS_APPLIED &&
        !app->message_composing && app->voice_view == VOICE_VIEW_NONE)
        app->speech_report = SPEECH_STATUS_SENDING;
    else
        app->voice_schedule_write = 0;
    if (app->message_composing)
        app->speech_report = SPEECH_STATUS_IDLE;
}

/* Фоновое действие остаётся привязано к выбору плеера до конца подтверждения. */
static void CompleteMusicAction(App_t *app)
{
    uint32_t request = app->music_action_request;
    if (!request)
        return;
    if (request != app->audio.music_command_request || app->audio.music_reply_failed == request) {
        app->music_action_request = 0;
        return;
    }
    if (app->audio.music_reply_completed != request)
        return;
    app->music_action_request = 0;
    ApplyVoicePlan(app, app->music_action, true, true);
}

static void UpdateSpeech(App_t *app)
{
    /* Снимок службы включает завершение и более поздней объединённой записи. */
    if (app->voice_schedule_write && app->sensors.settings_write &&
        (int32_t)(app->sensors.settings_write - app->voice_schedule_write) >= 0) {
        app->voice_schedule_write = 0;
        app->speech_report = app->sensors.storage_error ? SPEECH_STATUS_ERROR : SPEECH_STATUS_APPLIED;
        if (app->sensors.storage_error)
            Audio_Command(AUDIO_ACTION_VOICE, ACTION_VOICE_UNAVAILABLE);
    }
    SpeechGatewayResponse_t response;
    bool received = SpeechGateway_Response(&response);
    if (received && response.music_only && response.result == NETWORK_HTTPS_OK &&
        response.request == app->audio.music_command_request) {
        if (response.audio) {
            VoicePlan_t plan;
            if (!strncmp(response.text, "ACTION ", sizeof("ACTION ") - 1) &&
                VoiceCommand_MusicPlan(response.text + sizeof("ACTION ") - 1, &plan)) {
                strlcpy(app->music_action, response.text + sizeof("ACTION ") - 1, sizeof(app->music_action));
                app->music_action_request = response.request;
            }
        } else if (!strncmp(response.text, "HEARD:", sizeof("HEARD:") - 1)) {
            if (app->audio.mode == AUDIO_MUSIC && !app->speech_auto_send && !app->speech_pending && !app->speech_action_request &&
                NameWake_MatchesText(app->settings.pet_name, response.text + sizeof("HEARD:") - 1))
                Audio_ConfirmMusicWake();
        } else
            ApplyVoicePlan(app, response.text, true, false);
    }
    if (received && !response.music_only && app->speech_pending && response.request == app->speech_serial) {
        app->speech_pending = false;
        if (app->speech_name_input) {
            Audio_SpeechResolved(response.request);
            app->speech_report = SPEECH_STATUS_ERROR;
            if (response.result == NETWORK_HTTPS_OK && !response.audio &&
                !strncmp(response.text, "NAME ", sizeof("NAME ") - 1)) {
                const char *name = response.text + sizeof("NAME ") - 1;
                if (Settings_PetNameEditValid(name)) {
                    strlcpy(app->speech_answer, name, sizeof(app->speech_answer));
                    app->speech_report = SPEECH_STATUS_ANSWER;
                }
            }
            return;
        }
        // Молчаливый ответ на перебивание и «Слушаю» возвращают пользователя к захвату.
        app->speech_listen_requested = !app->message_composing && response.result == NETWORK_HTTPS_OK &&
            (!strcmp(response.text, "ANSWER Слушаю.") ||
             (app->speech_listen_requested && !strcmp(response.text, "NO_COMMAND")));
        if (!response.audio)
            Audio_SpeechResolved(response.request);
        app->speech_reply_kind = response.result == NETWORK_HTTPS_OK ? response.kind : SPEECH_MESSAGE_AUTO;
        if (response.speech_unrecognized) {
            // Только уже отправленная фраза получает просьбу повторить. Пустое окно завершится как прежде.
            bool retry = !app->speech_retry_used && !app->message_composing && app->audio.mode == AUDIO_QUIET;
            app->speech_retry_used = true;
            app->speech_report = retry ? SPEECH_STATUS_ANSWER : SPEECH_STATUS_EMPTY;
            Audio_Command(AUDIO_ACTION_VOICE, retry ? ACTION_VOICE_RETRY : ACTION_VOICE_NOT_HEARD);
        }
        else if (response.result != NETWORK_HTTPS_OK) {
            switch (response.result) {
            case NETWORK_HTTPS_OFFLINE:
                app->speech_report = SPEECH_STATUS_OFFLINE;
                break;
            case NETWORK_HTTPS_CLOCK_UNAVAILABLE:
                app->speech_report = SPEECH_STATUS_SYNC_TIME;
                break;
            case NETWORK_HTTPS_TIMEOUT:
                app->speech_report = SPEECH_STATUS_TIMEOUT;
                break;
            default:
                app->speech_report = SPEECH_STATUS_GATEWAY_ERROR;
                break;
            }
        }
        else if (!response.audio && !app->message_composing && !strcmp(response.text, "DIALOGUE END")) {
            app->speech_end_requested = true;
            return;
        }
        else if (!strcmp(response.text, "NO_COMMAND")) {
            app->speech_retry_used = false;
            app->speech_answer[0] = 0;
            app->speech_report = SPEECH_STATUS_ANSWER;
        }
        else if (response.audio) {
            app->speech_retry_used = false;
            app->speech_answer[0] = 0;
            app->speech_report = SPEECH_STATUS_ANSWER;
            if (!app->message_composing && !strncmp(response.text, "ACTION ", sizeof("ACTION ") - 1)) {
                strlcpy(app->speech_action, response.text + sizeof("ACTION ") - 1, sizeof(app->speech_action));
                app->speech_action_request = response.request;
            }
        }
        else {
            app->speech_retry_used = false;
            const char *answer = VoiceCommand_Answer(response.text);
            if (answer) {
                strlcpy(app->speech_answer, answer, sizeof(app->speech_answer));
                app->speech_report = SPEECH_STATUS_ANSWER;
            }
            else
                app->speech_report = ApplyVoiceText(app, response.text, false);
        }
        if (app->voice_schedule_write && app->speech_report == SPEECH_STATUS_APPLIED &&
            !app->message_composing && app->voice_view == VOICE_VIEW_NONE) {
            app->speech_report = SPEECH_STATUS_SENDING;
            return;
        }
        app->voice_schedule_write = 0;
        if (app->message_composing)
            app->speech_report = SPEECH_STATUS_IDLE;
        if (!app->message_composing && app->voice_view == VOICE_VIEW_NONE && app->speech_report != SPEECH_STATUS_ANSWER &&
            app->speech_report != SPEECH_STATUS_APPLIED && !response.speech_unrecognized &&
            !(response.result == NETWORK_HTTPS_OK && (app->speech_report == SPEECH_STATUS_BUSY ||
                app->speech_report == SPEECH_STATUS_ERROR || app->speech_report == SPEECH_STATUS_UNKNOWN)) && PetSounds(app)) {
            SpeechStatus_t reply = response.result == NETWORK_HTTPS_OK || response.speech_unrecognized ?
                app->speech_report : SPEECH_STATUS_GATEWAY_ERROR;
            Audio_Command(AUDIO_SPEECH_REPLY, reply);
        }
    }
    if (app->speech_pending && app->audio.speech_request == app->speech_serial && !app->audio.speech_sent &&
        app->audio.speech_reply_completed != app->speech_serial && app->audio.speech_reply_failed != app->speech_serial) {
        app->speech_pending = false;
        app->speech_report = SPEECH_STATUS_GATEWAY_ERROR;
        if (!app->speech_name_input && PetSounds(app))
            Audio_Command(AUDIO_SPEECH_REPLY, app->speech_report);
    }
    CompleteVoiceAction(app);
    CompleteMusicAction(app);
}

void App_DeleteRecording(App_t *app, unsigned number)
{
    if (app->audio.ready && number == app->audio.archive_number)
        Audio_Command(AUDIO_ARCHIVE_DELETE, number);
}

static bool BackupBusy(const App_t *app)
{
    return app->backup_status == BACKUP_SAVING || app->backup_status == BACKUP_READING ||
        app->backup_status == BACKUP_APPLYING;
}

void App_BackupOpen(App_t *app)
{
    if (BackupBusy(app))
        return;

    app->backup_status = SettingsBrowser_TakeBackup(&app->backup_settings) ? BACKUP_BROWSER_FOUND : BACKUP_IDLE;
}

void App_BackupRequest(App_t *app, bool load)
{
    if (BackupBusy(app))
        return;
    if (!app->audio.card)
        app->backup_status = BACKUP_NO_CARD;
    else if (!BackupIo_Request(load, &app->settings))
        app->backup_status = BACKUP_BUSY;
    else
        app->backup_status = load ? BACKUP_READING : BACKUP_SAVING;
}

void App_BackupPrepareReset(App_t *app)
{
    if (BackupBusy(app) || app->backup_status == BACKUP_FOUND || app->backup_status == BACKUP_BROWSER_FOUND)
        return;

    Settings_Decode(&app->backup_settings, NULL, 0);
    app->backup_status = BACKUP_RESET_READY;
}

void App_BackupCancelReset(App_t *app)
{
    if (app->backup_status == BACKUP_RESET_READY)
        app->backup_status = BACKUP_IDLE;
}

void App_BackupApply(App_t *app)
{
    if (app->backup_status != BACKUP_FOUND && app->backup_status != BACKUP_BROWSER_FOUND &&
        app->backup_status != BACKUP_RESET_READY)
        return;
    if (app->audio.mode != AUDIO_QUIET || app->alarms.ringing) {
        app->backup_status = BACKUP_BUSY;
        return;
    }
    if (++app->backup_request == 0)
        ++app->backup_request;
    app->backup_status = Services_RestoreAndRestart(&app->backup_settings, app->backup_request) ?
        BACKUP_APPLYING : BACKUP_ERROR;
}

/* Чтение предлагает копию, память меняется отдельной командой. */
static void UpdateBackup(App_t *app)
{
    BackupIoResult_t result;
    if (BackupIo_Result(&result)) {
        static const SettingsBackupStatus_t status[] = { // Состояние экрана по BackupIoStatus_t
            [BACKUP_IO_SAVED] = BACKUP_SAVED, [BACKUP_IO_LOADED] = BACKUP_FOUND, [BACKUP_IO_BUSY] = BACKUP_BUSY,
            [BACKUP_IO_NO_CARD] = BACKUP_NO_CARD, [BACKUP_IO_MISSING] = BACKUP_MISSING,
            [BACKUP_IO_INVALID] = BACKUP_INVALID, [BACKUP_IO_ERROR] = BACKUP_ERROR
        };
        app->backup_status = status[result.status];
        if (result.status == BACKUP_IO_LOADED)
            app->backup_settings = result.settings;
    }
    if (app->backup_status == BACKUP_APPLYING && app->sensors.restore_failed == app->backup_request)
        app->backup_status = BACKUP_ERROR;
}

/* Одинаковая ориентация для взгляда и индикатора на экране */
static int SoundProjection(const App_t *app, SoundBearing_t projection)
{
    if (projection == BEARING_UNKNOWN)
        return 0;
    return app->settings.values[SET_MIC_FLIP] ? -projection : projection;
}

int App_SoundProjection(const App_t *app)
{
    return SoundProjection(app, app->audio.bearing);
}

/* Испуг наклоняет взгляд сильнее тихого фонового звука. */
static void LookAtSound(App_t *app, SoundBearing_t bearing, int64_t now, bool startled)
{
    int projection = SoundProjection(app, bearing);
    app->pet.gaze_x = projection * (startled ? 32 : 21) / 100;
    app->pet.gaze_y = -projection * (startled ? 11 : 7) / 100;
    app->pet.glance_ms = now + 1900;
}

void App_Activity(App_t *app, int64_t now_ms)
{
    app->pet.contact_ms = now_ms;
}

enum { FIRMWARE_IDLE_MS = 60000, FIRMWARE_ALARM_MIN = 3 };

/* Окно охватывает скачивание, проверку и первый запуск новой прошивки. */
static bool ScheduleSoon(const AlarmState_t *state, const AlarmConfig_t *slots, const uint32_t *dates,
    unsigned count, const Sensors_t *sensors, int64_t now)
{
    const struct tm *date = &sensors->date;
    int minute_now = date->tm_hour * 60 + date->tm_min;
    int32_t day = date->tm_year * 512 + date->tm_yday;
    for (unsigned slot = 0; slot < count; ++slot) {
        if (state->snooze_ms[slot] && state->snooze_ms[slot] - now <= FIRMWARE_ALARM_MIN * 60000)
            return true;
        const AlarmConfig_t *alarm = &slots[slot];
        if (!alarm->enabled)
            continue;
        if (!sensors->clock_valid)
            return true;
        int left = alarm->hour * 60 + alarm->minute - minute_now;
        bool tomorrow = left < 0;
        if (tomorrow)
            left += 24 * 60;
        if (left > FIRMWARE_ALARM_MIN || (!tomorrow && state->last_day[slot] == day))
            continue;
        unsigned weekday = (date->tm_wday + tomorrow) % 7;
        if (alarm->days && !(alarm->days & (1u << weekday)))
            continue;
        if (!dates[slot] || dates[slot] == Alarm_Date(date, tomorrow))
            return true;
    }
    return false;
}

bool App_FirmwareReady(const App_t *app)
{
    int64_t now = App_Now();
    if (now - app->pet.contact_ms < FIRMWARE_IDLE_MS || app->pet.tracking || !app->audio.startup_ready || !app->audio.ready ||
        app->audio.mode != AUDIO_QUIET || app->audio.music_buffering || app->audio.music_seeking ||
        app->speech_auto_send || app->speech_pending || app->speech_action_request || app->music_action_request ||
        app->audio.speech_playing || app->audio.speech_reply || app->audio.speech_action_pending ||
        app->message_composing || Messages_Current(&app->messages) || app->music_dialogue_requested ||
        app->running || app->stopwatch.running || app->pomodoro.state == POMODORO_RUNNING ||
        app->alarms.ringing || now < app->reminder_until_ms || SettingsBrowser_Busy() || app->voice_schedule_write ||
        BackupBusy(app) ||
        (app->sensors.battery.mode == BAT_CONNECTED && app->sensors.battery.percent <= 5))
        return false;
    return !ScheduleSoon(&app->alarms, app->settings.alarms, app->settings.alarm_dates, ALARM_COUNT, &app->sensors, now) &&
        !ScheduleSoon(&app->reminders, app->settings.reminders, app->settings.reminder_dates, REMINDER_COUNT, &app->sensors, now);
}

/* Обслуживает все события без ожидания периферии */
void App_Update(App_t *app, bool face_visible)
{
    app->pet_face_visible = face_visible;
    Audio_PetFace(face_visible);
    int64_t now = App_Now();
    bool ready = app->audio.ready;
    bool was_music = app->audio.mode == AUDIO_MUSIC;
    uint32_t previous_look = app->audio.look_serial;
    uint32_t previous_noise = app->audio.noise_serial;
    PetMood_t previous_mood = app->pet.mood;
    static bool battery_low;
    bool sleep_requested = false;
    Audio_Status(&app->audio);
    if (OtaUpdate_Busy()) {
        // Запись и календарь продолжают работу, новые жесты и реакции ждут завершения OTA.
        while (Services_Button() != BUTTON_NONE) {}
        Services_Read(&app->sensors);
        Audio_PersonalDate(app->sensors.clock_valid ? &app->sensors.date : NULL);
        UpdateBackup(app);
        SyncClock(app, now);
        SettingsBrowser_Update(app);
        UpdateTimer(app, now);
        UpdateAlarms(app, now);
        if (Pomodoro_Update(&app->pomodoro, now))
            PomodoroNotice(app, now);
        Audio_PetState(SOUND_NONE, false, false);
        return;
    }
    if (app->speech_auto_send && app->audio.speech_stream_request == app->speech_serial && app->speech_serial) {
        app->speech_auto_send = false;
        app->speech_pending = true;
    }
    UpdateSpeech(app);
    if (app->speech_auto_send) {
        SpeechStatus_t status = App_SpeechStatus(app);
        if (App_CanSendSpeech(app) && AutoSpeechReady(app)) {
            app->speech_auto_send = false;
            App_SendSpeech(app);
        }
        else if (status == SPEECH_STATUS_EMPTY || status == SPEECH_STATUS_BUSY ||
            status == SPEECH_STATUS_ERROR || status == SPEECH_STATUS_INTERRUPTED)
            app->speech_auto_send = false;
    }
    Services_Read(&app->sensors);
    Audio_PersonalDate(app->sensors.clock_valid ? &app->sensors.date : NULL);
    UpdateBackup(app);
    SyncClock(app, now);
    SettingsBrowser_Update(app);
    if (!ready && app->audio.ready)
        Effect(app, SOUND_HELLO);

    /* Физическая кнопка управляет приложением с любого экрана */
    ButtonEvent_t event;
    while ((event = Services_Button()) != BUTTON_NONE) {
        App_Activity(app, now);
        if (event == BUTTON_SHORT && app->alarms.ringing)
            App_AlarmAcknowledge(app, false);
        else if (event == BUTTON_SHORT && app->audio.mode == AUDIO_MUSIC)
            app->music_dialogue_requested = true;
        else if (event == BUTTON_SHORT)
            App_Contact(app, PET_HAPPY, SOUND_JOY);
        else if (app->pet.mood == PET_SLEEP)
            App_Contact(app, PET_WAKE, SOUND_WAKE);
        else {
            if (app->audio.mode == AUDIO_MUSIC)
                App_Audio(app, AUDIO_MUSIC_STOP);
            sleep_requested = true;
            Pet_React(&app->pet, PET_SLEEP, now, true);
        }
    }

    /* Снимок звука обновляется в меню, но события получают реакцию только на лице. */
    bool listens = face_visible && !app->pet.tracking && !app->settings.dnd;
    bool new_startle = false;
    if (listens && previous_noise != app->audio.noise_serial) {
        bool sleeping = app->pet.mood == PET_SLEEP;
        if (app->audio.noise == NOISE_VOICE) {
            if (sleeping)
                Contact(app, PET_WAKE, SOUND_WAKE, false);
            else
                Pet_React(&app->pet, PET_LISTEN, now, true);
        }
        else if (!app->alarms.ringing) {
            bool clap = app->audio.noise == NOISE_CLAP;
            Pet_React(&app->pet, clap || sleeping ? PET_SURPRISED : PET_LOUD, now, true);
            Effect(app, clap && !sleeping ? SOUND_SURPRISE : SOUND_STARTLE);
            LookAtSound(app, app->audio.noise_bearing, now, true);
            app->startle_look_pending = app->audio.noise_bearing == BEARING_UNKNOWN;
            new_startle = true;
        }
    }
    /* Испуг принимает позднюю оценку того же звука, дальше взгляд держится до конца реакции. */
    if (listens && !new_startle && previous_look != app->audio.look_serial && app->pet.mood != PET_SLEEP) {
        bool startled = app->pet.mood == PET_SURPRISED || app->pet.mood == PET_LOUD;
        int64_t delay = app->audio.bearing_ms - app->audio.noise_ms;
        if (!startled || (app->startle_look_pending && app->audio.noise_ms && delay >= 0 && delay <= 230)) {
            LookAtSound(app, app->audio.bearing, now, startled);
            app->startle_look_pending = false;
        }
    }

    if (!battery_low && app->sensors.battery.mode == BAT_CONNECTED && app->sensors.battery.percent <= 5) {
        battery_low = true;
        if (app->pet.mood == PET_IDLE)
            Pet_React(&app->pet, PET_DROWSY, now, false);
    }
    else if (app->sensors.battery.mode != BAT_CONNECTED || app->sensors.battery.percent >= 8)
        battery_low = false;
    static const unsigned activity[TEMPERAMENT_COUNT] = {70, 100, 160}; // Темп по характеру, проценты
    Pet_SetActivity(&app->pet, activity[app->settings.temperament], now);
    bool occupied = app->speech_auto_send || app->speech_pending || app->speech_action_request || app->audio.speech_playing ||
        app->audio.speech_reply || app->audio.speech_action_pending ||
        app->audio.mode == AUDIO_SPEECH || app->audio.mode == AUDIO_RECORD ||
        app->audio.mode == AUDIO_REPLAY || app->audio.mode == AUDIO_MUSIC || app->alarms.ringing;
    if (occupied && !sleep_requested)
        App_Activity(app, now);
    UpdateLaughRelease(app, now);
    bool music = !sleep_requested && !app->alarms.ringing && app->audio.mode == AUDIO_MUSIC;
    if (music && !was_music)
        Pet_React(&app->pet, PET_DANCE, now, true);
    else if (!app->laugh_releasing && !TapLaughActive(app, now))
        Pet_Update(&app->pet, now, app->settings.values[SET_SLEEP], Night(app), music && app->pet.mood != PET_SLEEP);
    if (previous_mood != PET_SLEEP && app->pet.mood == PET_SLEEP)
        Effect(app, SOUND_SLEEP);
    else if (previous_mood != PET_DROWSY && app->pet.mood == PET_DROWSY)
        Effect(app, SOUND_DROWSY);

    /* Однократный сигнал не зависит от открытого экрана */
    UpdateTimer(app, now);
    UpdateAlarms(app, now);
    if (Pomodoro_Update(&app->pomodoro, now))
        PomodoroNotice(app, now);
    UpdateMessages(app);
    Audio_PetState(HeldVoice(app, now), PetSounds(app), face_visible && app->pet.mood == PET_SLEEP);
}
