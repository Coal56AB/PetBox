#include "app.h"

#include <math.h>
#include <string.h>
#include "display/display_port.h"
#include "input/gesture.h"
#include "esp_timer.h"

/* Таймер устройства не зависит от перевода часов RTC */
int64_t App_Now(void)
{
    return esp_timer_get_time() / 1000;
}

/* Тихий ночной режим подавляет короткие звуки персонажа */
static bool Night(const App_t *app)
{
    return app->sensors.clock_valid && (app->sensors.date.tm_hour < 7 || app->sensors.date.tm_hour >= 22);
}

/* Уведомление таймера управляется общей громкостью */
static void Effect(App_t *app, Sound_t sound)
{
    if (sound == SOUND_TIMER || (sound != SOUND_NONE && app->settings.values[SET_SOUNDS] && !Night(app)))
        Audio_Command(AUDIO_CHIME, sound);
}

/* Реакция удерживается движением пальца, а не неподвижным касанием */
static bool TapLaughActive(const App_t *app, int64_t now)
{
    return app->pet.mood == PET_GIGGLE && now <= app->tap_laugh_until_ms && app->tap_laugh_until_ms > 0;
}

static Sound_t HeldVoice(const App_t *app, int64_t now)
{
    if (TapLaughActive(app, now))
        return SOUND_GIGGLE;
    if (!app->pet.tracking || app->pet.touch_expression != PET_TOUCH_HELD ||
        (uint32_t)now - app->touch_motion_ms >= 350)
        return SOUND_NONE;
    switch (app->pet.mood) {
    case PET_GIGGLE: return SOUND_GIGGLE;
    case PET_LOVE: return SOUND_PURR;
    case PET_DIZZY: return SOUND_DIZZY;
    default: return SOUND_NONE;
    }
}

/* Начальный снимок явно обозначает отсутствие измерений */
void App_Init(App_t *app)
{
    app->duration_min = 5;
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

/* Параметры с одинаковыми границами применяются одинаково для всех источников команд */
void App_Adjust(App_t *app, Setting_t field, int delta)
{
    if ((unsigned)field >= SET_COUNT)
        return;
    int old = app->settings.values[field];
    int value = old + delta;
    if (value < (int)Setting_Min(field))
        value = Setting_Min(field);
    if (value > (int)Setting_Max(field))
        value = Setting_Max(field);
    if (value == old)
        return;
    app->settings.values[field] = (uint16_t)value;
    if (field == SET_LIGHT)
        Display_Brightness(value);
    else if (field == SET_VOLUME)
        Audio_Command(AUDIO_VOLUME, value);
    else if (field == SET_SENSE)
        Audio_Command(AUDIO_SENSITIVITY, value);
    Services_Save(&app->settings);
}

/* Отдельный образец владельца сохраняется при завершении замера */
void App_SetPace(App_t *app, PaceSample_t field, uint16_t speed)
{
    if ((unsigned)field >= PACE_COUNT || !speed || app->settings.pace[field] == speed)
        return;
    app->settings.pace[field] = speed;
    Services_Save(&app->settings);
}

void App_SetPalette(App_t *app, const uint32_t colors[PET_COLOR_COUNT])
{
    if (memcmp(app->settings.colors, colors, sizeof(app->settings.colors)) == 0)
        return;
    memcpy(app->settings.colors, colors, sizeof(app->settings.colors));
    Services_Save(&app->settings);
}

/* Остановленный таймер принимает длительность от минуты до трех часов */
void App_Duration(App_t *app, int minutes)
{
    if (app->running || minutes < 1 || minutes > 180)
        return;
    app->duration_min = minutes;
    App_TimerReset(app);
}

/* Сброс сохраняет предыдущее значение регулятора */
void App_TimerReset(App_t *app)
{
    app->running = false;
    app->finished = false;
    app->left_ms = app->duration_min * 60000LL;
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
    Effect(app, app->pomodoro.phase == POMODORO_WORK ? SOUND_WAKE : SOUND_DROWSY);
}

void App_PomodoroToggle(App_t *app)
{
    int64_t now = App_Now();
    if (Pomodoro_Toggle(&app->pomodoro, now))
        PomodoroNotice(app, now);
}

bool App_AlarmSave(App_t *app, unsigned slot, AlarmConfig_t config)
{
    if (slot >= ALARM_COUNT || !Alarm_Valid(config))
        return false;
    if (memcmp(&app->settings.alarms[slot], &config, sizeof(config)) != 0) {
        app->settings.alarms[slot] = config;
        app->alarms.snooze_ms[slot] = 0;
        Services_Save(&app->settings);
    }
    return true;
}

void App_AlarmAcknowledge(App_t *app, bool snooze)
{
    Alarm_Acknowledge(&app->alarms, App_Now(), snooze);
    Audio_Alarm(0);
}

/* Выбирает громкость среди совпавших сигналов и сохраняет отключенные разовые будильники */
static void UpdateAlarms(App_t *app, int64_t now)
{
    uint8_t due = Alarm_Update(&app->alarms, app->settings.alarms,
        app->sensors.clock_valid ? &app->sensors.date : NULL, now);
    unsigned volume = 0;
    bool changed = false;
    for (unsigned slot = 0; slot < ALARM_COUNT; ++slot) {
        AlarmConfig_t *alarm = &app->settings.alarms[slot];
        unsigned bit = 1u << slot;
        if ((app->alarms.ringing & bit) && alarm->volume > volume)
            volume = alarm->volume;
        if ((due & bit) && alarm->enabled && !alarm->days) {
            alarm->enabled = 0;
            changed = true;
        }
    }
    if (changed)
        Services_Save(&app->settings);
    if (due) {
        app->pet.tracking = false;
        Pet_React(&app->pet, PET_SURPRISED, now, true);
    }
    Audio_Alarm(volume);
}

/* Воспроизведение и запись доступны любому источнику команд */
void App_Audio(App_t *app, AudioCommand_t command)
{
    if (app->audio.ready)
        Audio_Command(command, 0);
}

/* Одинаковая ориентация для взгляда и индикатора на экране */
int App_SoundProjection(const App_t *app)
{
    int projection = app->audio.bearing;
    if (projection == BEARING_UNKNOWN)
        return 0;
    return app->settings.values[SET_MIC_FLIP] ? -projection : projection;
}

/* Обслуживает все события без ожидания периферии */
void App_Update(App_t *app)
{
    int64_t now = App_Now();
    bool ready = app->audio.ready;
    uint32_t previous_look = app->audio.look_serial;
    uint32_t previous_noise = app->audio.noise_serial;
    PetMood_t previous_mood = app->pet.mood;
    static bool battery_low;
    bool sleep_requested = false;
    Audio_Status(&app->audio);
    Services_Read(&app->sensors);
    if (!ready && app->audio.ready)
        Effect(app, SOUND_HELLO);

    /* Физическая кнопка управляет приложением с любого экрана */
    ButtonEvent_t event;
    while ((event = Services_Button()) != BUTTON_NONE) {
        if (event == BUTTON_SHORT && app->alarms.ringing)
            App_AlarmAcknowledge(app, false);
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

    if (previous_noise != app->audio.noise_serial && !app->pet.tracking) {
        if (app->pet.mood == PET_SLEEP)
            Contact(app, PET_WAKE, SOUND_WAKE, false);
        else if (app->audio.noise == NOISE_VOICE)
            Pet_React(&app->pet, PET_LISTEN, now, true);
        else
            Contact(app, app->audio.noise == NOISE_CLAP ? PET_SURPRISED : PET_LOUD,
                app->audio.noise == NOISE_CLAP ? SOUND_SURPRISE : SOUND_STARTLE, false);
    }
    /* Слабый боковой звук ведет взгляд, касание и сон сохраняют приоритет */
    if (previous_look != app->audio.look_serial && !app->pet.tracking && app->pet.mood != PET_SLEEP) {
        int projection = App_SoundProjection(app);
        app->pet.gaze_x = projection * 21 / 100;
        app->pet.gaze_y = -projection * 7 / 100;
        app->pet.glance_ms = now + 1900;
    }

    if (!battery_low && app->sensors.battery.mode == BAT_CONNECTED && app->sensors.battery.percent <= 5) {
        battery_low = true;
        if (app->pet.mood == PET_IDLE)
            Pet_React(&app->pet, PET_DROWSY, now, false);
    }
    else if (app->sensors.battery.mode != BAT_CONNECTED || app->sensors.battery.percent >= 8)
        battery_low = false;
    if (!TapLaughActive(app, now))
        Pet_Update(&app->pet, now, app->settings.values[SET_SLEEP], Night(app),
            !sleep_requested && !app->alarms.ringing && app->pet.mood != PET_SLEEP && app->audio.mode == AUDIO_MUSIC);
    if (previous_mood != PET_SLEEP && app->pet.mood == PET_SLEEP)
        Effect(app, SOUND_SLEEP);
    else if (previous_mood != PET_DROWSY && app->pet.mood == PET_DROWSY)
        Effect(app, SOUND_DROWSY);

    /* Однократный сигнал не зависит от открытого экрана */
    UpdateTimer(app, now);
    UpdateAlarms(app, now);
    if (Pomodoro_Update(&app->pomodoro, now))
        PomodoroNotice(app, now);
    Audio_PetState(HeldVoice(app, now), app->settings.values[SET_SOUNDS] && !Night(app));
}
