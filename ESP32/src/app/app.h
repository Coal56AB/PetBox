#pragma once

#include "audio/audio.h"
#include "network/speech_gateway.h"
#include "sensors/services.h"
#include "pet/pet.h"
#include "stopwatch.h"
#include "pomodoro.h"
#include "settings_backup_io.h"
#include "messages.h"
#include "voice_command.h"

typedef struct {
    Settings_t settings;       // Текущие параметры
    Sensors_t sensors;         // Снимок RTC и измерений
    AudioStatus_t audio;       // Снимок звукового тракта
    bool pet_face_visible;     // Экран разрешает фоновые реакции питомца
    SpeechStatus_t speech_report; // Состояние отправки и разбора фразы
    char speech_answer[SPEECH_GATEWAY_TEXT_BYTES]; // Короткий ответ шлюза, UTF-8 по позиции байта
    uint32_t speech_serial;    // Номер последнего запроса голосового шлюза
    SpeechMessageKind_t speech_kind; // Выбор перед отправкой
    SpeechMessageKind_t speech_reply_kind; // Тип принятого ответа
    bool speech_pending;       // Ответ еще может исполнить команду
    uint32_t speech_action_request; // Номер команды, ожидающей конца озвучки
    char speech_action[SPEECH_GATEWAY_TEXT_BYTES]; // Команда после голосового подтверждения, UTF-8 по позиции байта
    uint32_t music_action_request; // Номер фоновой команды, ожидающей конца подтверждения
    char music_action[SPEECH_GATEWAY_TEXT_BYTES]; // Текст фоновой команды после озвучки
    bool speech_name_input;    // Захват и ответ относятся к явному вводу имени
    bool speech_auto_send;     // Слово активации разрешило отправку одного вопроса
    bool speech_listen_requested; // После перебивания или короткого подтверждения диалог продолжает слушать
    bool speech_retry_used; // Диалог уже предлагал повтор нераспознанной реплики
    bool speech_end_requested; // Явная голосовая команда завершения разговора
    VoiceView_t voice_view;    // Экран, запрошенный голосовой командой
    bool music_dialogue_requested; // Короткое нажатие во время музыки
    uint32_t voice_schedule_write; // Запись расписания, ожидающая результата NVS
    int64_t speech_clock_until_ms; // Монотонный предел ожидания сетевых часов перед автоотправкой, мс
    Messages_t messages;       // Текущие метаданные личных сообщений
    SpeechMessageKind_t message_notice; // Самая свежая ожидающая реакция
    bool message_notice_handled; // Звуковое уведомление обработано в утилите
    bool message_actions;      // Доступны команды только что прослушанного сообщения
    AudioMessageError_t message_error; // Причина последней ошибки воспроизведения
    char message_error_id[MESSAGE_ID_BYTES]; // ID сообщения, к которому относится ошибка
    bool message_error_from_archive; // Ошибка относится к открытому сообщению в истории
    bool message_play_from_archive; // Текущая попытка воспроизведения начата из истории
    bool message_composing;    // Речь адресована сопряженному устройству
    char message_reply_to[MESSAGE_ID_BYTES]; // ID исходного сообщения, пусто для нового
    SettingsBackupStatus_t backup_status; // Состояние работы с копией
    Settings_t backup_settings; // Проверенный снимок до подтверждения
    uint32_t backup_request;   // Номер последнего запроса записи копии в NVS
    AlarmState_t alarms;       // Текущие сигналы и отсрочки
    AlarmState_t reminders;    // Календарные отметки напоминаний
    int64_t reminder_until_ms; // Монотонный срок показа напоминания, мс
    uint8_t reminder_notice;   // Биты показанных напоминаний по номеру
    uint32_t clock_sync_used;  // Последняя обработанная сетевая отметка времени
    int clock_offset_used;     // Смещение последней записи RTC, секунды
    int64_t clock_check_ms;    // Монотонный срок проверки новых данных, мс
    Stopwatch_t stopwatch;     // Независимый отсчет секундомера
    Pomodoro_t pomodoro;       // Рабочие интервалы и перерывы
    Pet_t pet;                 // Поведение персонажа
    uint32_t touch_motion_ms;  // Последнее движение пальца по лицу, мс
    int64_t tap_laugh_until_ms; // Монотонный срок смеха от серии касаний, мс
    bool laugh_releasing;      // Смех еще ждет первого блока затухания
    bool startle_look_pending; // Испуг ожидает первую достоверную сторону звука
    unsigned duration_seconds; // Заданная длительность таймера, с
    int64_t left_ms;           // Остаток таймера, мс
    int64_t deadline_ms;       // Монотонный срок окончания, мс
    bool running;              // Таймер отсчитывает время
    bool finished;             // Таймер достиг нуля
} App_t;

typedef enum { APP_STARTUP_LOCAL, APP_STARTUP_NETWORK, APP_STARTUP_SERVICES, APP_STARTUP_READY } AppStartupPhase_t;

/* Проверка запуска использует только опубликованные состояния владельцев ресурсов. */
AppStartupPhase_t App_StartupPhase(const App_t *app, bool first_setup);
/* Любопытство при первом появлении из-за нижнего края. */
bool App_StartupCuriosity(const App_t *app);
/* Лицо радуется после подготовки устройства. */
void App_StartupPresented(App_t *app, bool greet);

/* Возвращает монотонное время, мс */
int64_t App_Now(void);
/* Задает начальную длительность таймера и состояние питомца */
void App_Init(App_t *app);
/* Проекция вдоль оси платы с учетом зеркальности, от -100 до 100 процентов */
int App_SoundProjection(const App_t *app);
/* Принимает события BOOT, звука, времени и питания. Мимика от звука доступна на лице. */
void App_Update(App_t *app, bool face_visible);
/* Действие пользователя начинает отсчёт бездействия заново. */
void App_Activity(App_t *app, int64_t now_ms);
/* Прикладные ресурсы свободны для автоматического обновления и ближайшего перезапуска. */
bool App_FirmwareReady(const App_t *app);
/* Открывает экран копии, сохраняя уже запущенную операцию. */
void App_BackupOpen(App_t *app);
/* Передает владельцу карты запись или чтение. */
void App_BackupRequest(App_t *app, bool load);
/* Подтверждает замену настроек проверенной копией. */
void App_BackupApply(App_t *app);
/* Готовит исходные параметры в RAM до отдельного подтверждения. */
void App_BackupPrepareReset(App_t *app);
void App_BackupCancelReset(App_t *app);
/* Применяет параметр к устройству и сохраняет изменение */
uint32_t App_Adjust(App_t *app, Setting_t field, int delta);
/* Сохраняет измеренную скорость выбранного движения, пиксели/с */
void App_SetPace(App_t *app, PaceSample_t field, uint16_t speed);
/* Сохраняет палитру после завершенного изменения */
uint32_t App_SetPalette(App_t *app, const uint32_t colors[PET_COLOR_COUNT]);
/* Сохраняет подтвержденное имя питомца. */
bool App_SetPetName(App_t *app, const char *name, uint32_t *write_serial);
/* Передает имя из настроек локальному распознавателю и голосовому шлюзу. */
void App_SetPetMale(App_t *app, bool male);
void App_ApplyPetProfile(const App_t *app);
/* Сохраняет границы ночного режима в минутах от полуночи. */
void App_SetNightSchedule(App_t *app, unsigned start, unsigned end);
/* Меняет длительность остановленного таймера */
void App_Duration(App_t *app, int minutes);
void App_DurationSeconds(App_t *app, unsigned seconds);
/* Переключает запуск и паузу */
void App_TimerToggle(App_t *app);
/* Возвращает таймер к выбранной длительности */
void App_TimerReset(App_t *app);
/* Сохраняет смещение UTC в четвертях часа и выбор автовремени */
uint32_t App_ClockZone(App_t *app, int quarters, bool automatic, bool by_city);
/* Возвращает смещение из прогноза для выбранного места, секунды. */
bool App_ClockCityOffset(int *seconds);
/* Действующее смещение местного времени относительно UTC, секунды. */
int App_ClockOffset(const Settings_t *settings);
/* Запускает, приостанавливает или продолжает текущий интервал */
void App_PomodoroToggle(App_t *app);
/* Сохраняет расписание и при необходимости возвращает номер записи, 0 без изменений. */
bool App_ScheduleSave(App_t *app, bool reminder, unsigned slot, AlarmConfig_t config, uint32_t *write_serial);
bool App_ScheduleSaveDated(App_t *app, bool reminder, unsigned slot, AlarmConfig_t config, uint32_t date,
    uint32_t *write_serial);
/* Удаляет будильник, освобождает его слот и возвращает номер сохранения. */
bool App_AlarmDeleteTracked(App_t *app, unsigned slot, uint32_t *write_serial);
bool App_AlarmDelete(App_t *app, unsigned slot);
/* Останавливает активные будильники или переносит их на десять минут */
void App_AlarmAcknowledge(App_t *app, bool snooze);
/* Реагирует на контакт и выбирает звуковое сопровождение */
void App_Contact(App_t *app, PetMood_t mood, Sound_t sound);
/* Показывает эмоциональную реакцию выбранного характера. */
void App_PreviewTemperament(App_t *app);
/* Продлевает смех от серии коротких касаний */
void App_TapLaugh(App_t *app);
/* Отпускание щекотки согласует возврат лица с аудиозадачей. */
void App_ReleaseTouch(App_t *app, int64_t now_ms, bool settle);
/* Раздельные команды диктофона и плеера используют общий аудиотракт */
void App_Audio(App_t *app, AudioCommand_t command);
/* Сохраняет принятый выбор источника или отправляет команду смены из плеера. */
void App_RememberMusicOrigin(App_t *app, MusicOrigin_t origin);
void App_SelectMusicOrigin(App_t *app, MusicOrigin_t origin);
bool App_SelectTrack(const App_t *app, unsigned number);
bool App_SeekMusic(const App_t *app, int seconds);
/* Явные действия на экране ручного голосового ввода. */
void App_ToggleSpeech(App_t *app);
bool App_BeginNameInput(App_t *app);
bool App_NameInputResult(App_t *app, char *name, size_t capacity);
bool App_BeginWakeSpeech(App_t *app, bool first_question, bool music_button, bool wake_over_music);
void App_ContinueAfterBarge(App_t *app);
void App_FinishWakeSpeech(App_t *app, bool cue);
void App_EndSpeech(App_t *app, bool cue);
void App_SendSpeech(App_t *app);
MessageReceive_t App_MessageReceive(App_t *app, const Message_t *entry);
bool App_MessagePlay(App_t *app, bool repeat);
bool App_MessagePlayArchive(App_t *app, const MessageArchiveEntry_t *entry);
const char *App_MessagePlaybackError(const App_t *app, const char *id);
void App_ClearMessagePlaybackError(App_t *app);
bool App_MessageStop(App_t *app);
bool App_MessageCanCompose(const App_t *app, bool reply);
bool App_MessageSendEvent(const App_t *app, uint32_t serial, MessageEvent_t event);
bool App_MessageCompose(App_t *app, bool reply);
void App_CancelSpeech(App_t *app);
void App_LeaveSpeech(App_t *app, bool cue);
SpeechStatus_t App_SpeechStatus(const App_t *app);
/* Готовая локальная фраза доступна для отправки или повтора. */
bool App_CanSendSpeech(const App_t *app);
/* Удаляет запись с подтвержденным номером, ноль означает запись в RAM */
void App_DeleteRecording(App_t *app, unsigned number);
