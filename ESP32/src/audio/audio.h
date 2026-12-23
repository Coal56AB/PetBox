#pragma once

#include <stddef.h>
#include <stdint.h>
#include <time.h>
#include "board/board.h"
#include "acoustics.h"
#include "app/messages.h"
#include "app/message_archive.h"
#include "welcome_voice.h"
#include "network/message_wire.h"
#include "speech_message.h"
#include "speech_status.h"
#include "track_page.h"

typedef enum { SOUND_NONE, SOUND_HELLO, SOUND_WAKE, SOUND_JOY, SOUND_SURPRISE, SOUND_PURR,
    SOUND_SLEEP, SOUND_STARTLE, SOUND_WINK, SOUND_CURIOSITY, SOUND_SHY, SOUND_GIGGLE,
    SOUND_DIZZY, SOUND_DROWSY, SOUND_TIMER, SOUND_MELODY, SOUND_DIALOGUE_END, SOUND_WHEEL_TICK,
    SOUND_DIALOGUE_START } Sound_t;
typedef enum { AUDIO_QUIET, AUDIO_EFFECT, AUDIO_MUSIC, AUDIO_RECORD, AUDIO_REPLAY, AUDIO_SPEECH } AudioMode_t;
typedef enum { AUDIO_STOP, AUDIO_MUSIC_TOGGLE, AUDIO_MUSIC_STOP, AUDIO_NEXT, AUDIO_PREVIOUS, AUDIO_CAPTURE, AUDIO_LAST, AUDIO_CHIME,
    AUDIO_VOLUME, AUDIO_SENSITIVITY, AUDIO_NOTICE,
    AUDIO_ARCHIVE_PREVIOUS, AUDIO_ARCHIVE_NEXT, AUDIO_ARCHIVE_PLAY, AUDIO_ARCHIVE_DELETE,
    AUDIO_TRACK_PAGE, AUDIO_TRACK_SELECT, AUDIO_MUSIC_ORDER_NEXT, AUDIO_MUSIC_SEEK,
    AUDIO_SPEECH_START, AUDIO_SPEECH_WAKE, AUDIO_SPEECH_CANCEL, AUDIO_SPEECH_REPLAY, AUDIO_SPEECH_SEND, AUDIO_SPEECH_REPLY,
    AUDIO_ACTION_VOICE,
    AUDIO_PERSONAL_TOGGLE, AUDIO_PERSONAL_STOP, AUDIO_MESSAGE_PLAY, AUDIO_MESSAGE_STOP, AUDIO_MESSAGE_DRAFT,
    AUDIO_MESSAGE_EVENT, AUDIO_DIALOGUE_PURR, AUDIO_TRACK_PLAY, AUDIO_HOSTED_TRACK_PLAY, AUDIO_MUSIC_ORDER_SET, AUDIO_MUSIC_SOURCE,
    AUDIO_MUSIC_SHUFFLE_TOGGLE, AUDIO_MUSIC_REPEAT_NEXT, AUDIO_MUSIC_START_SOURCE, AUDIO_MUSIC_FIND,
    AUDIO_MUSIC_PLAY, AUDIO_MUSIC_PAUSE, AUDIO_SPEECH_FINISH, AUDIO_MESSAGE_RECORD, AUDIO_VOICE_MUSIC_PLAY,
    AUDIO_STARTUP_CHIME } AudioCommand_t;

typedef enum {
    AUDIO_MESSAGE_IDLE, AUDIO_MESSAGE_PLAYING, AUDIO_MESSAGE_FINISHED, AUDIO_MESSAGE_INTERRUPTED, AUDIO_MESSAGE_ERROR
} AudioMessageStatus_t;

typedef enum {
    AUDIO_MESSAGE_ERROR_NONE, AUDIO_MESSAGE_ERROR_VOLUME, AUDIO_MESSAGE_ERROR_CARD,
    AUDIO_MESSAGE_ERROR_FILE, AUDIO_MESSAGE_ERROR_UNAVAILABLE, AUDIO_MESSAGE_ERROR_BUSY,
    AUDIO_MESSAGE_ERROR_SIGNAL, AUDIO_MESSAGE_ERROR_READ
} AudioMessageError_t;

typedef struct {
    Message_t entry; // Метаданные принятого сообщения
    void *wav;       // Буфер WAV, владельцем после приема становится аудиозадача
    size_t wav_size; // Размер вложения, байты
} AudioMessageStore_t;

typedef struct {
    Message_t entry; // Метаданные из локального архива
    bool notify;    // Сообщение сохранено в текущем сеансе
} AudioMessageIncoming_t;

typedef struct {
    MessageWireEnvelope_t envelope; // Метаданные сохраненного исходящего
    void *wav; // WAV из PSRAM, освобождает сетевой владелец
    size_t wav_size; // Размер вложения, байты
} AudioMessageOutgoing_t;

enum { AUDIO_MESSAGE_HISTORY_PAGE = 4 };
typedef struct {
    MessageArchiveCursor_t before; // Курсор запрошенной страницы
    uint32_t serial; // Номер запроса страницы
    size_t count; // Число записей
    bool has_older; // Архив содержит еще более старые записи
    bool ready; // Страница считана без ошибки
    MessageArchiveEntry_t entries[AUDIO_MESSAGE_HISTORY_PAGE]; // Страница от новых к старым
} AudioMessageHistory_t;
typedef struct {
    char id[MESSAGE_ID_BYTES]; // ID после явного подтверждения
    bool removed; // Отметка удаления записана
} AudioMessageDeletion_t;

typedef struct {
    AudioMode_t mode;         // Текущая операция тракта
    Noise_t noise;            // Тип последнего акустического события
    SoundBearing_t noise_bearing; // Направление именно последнего звукового события
    int64_t noise_ms;         // Время последнего звукового события, мс
    SoundBearing_t bearing;   // Направление относительно микрофонов платы
    int64_t bearing_ms;       // Последнее распознанное направление, мс
    int64_t signal_ms;        // Последний блок выше порога, мс
    bool locating;            // Направление доступно для оценки в текущем режиме
    uint32_t look_serial;     // Номер последнего перевода взгляда
    uint32_t noise_serial;    // Номер последнего события
    unsigned level;           // Амплитуда микрофона или музыки, 0-100
    unsigned voice_gate;      // Порог амплитуды речи, десятые доли процента PCM16
    unsigned voice_level;     // Средний модуль отсчетов микрофона, десятые доли процента PCM16
    bool giggle_sustained;    // В I2S еще идет смех до первого блока затухания
    unsigned recorded_ms;     // Длительность записи, мс
    SpeechStatus_t speech_status; // Состояние ручной сессии речи
    unsigned speech_ms;       // Длительность выделенной фразы, мс
    bool speech_playing;       // Идет прослушивание фразы
    bool welcome_voice_busy;   // Реплика знакомства ожидает сеть или воспроизводится
    bool welcome_voice_playing; // Озвучка знакомства в динамике
    uint32_t welcome_voice_frames; // Отсчёты PCM в полной реплике, 16 кГц
    uint32_t welcome_voice_played; // Отсчёты после оценки задержки DMA, 16 кГц
    unsigned welcome_voice_symbols; // Число приблизительно произнесённых символов UTF-8
    bool welcome_voice_ok;     // Последняя реплика знакомства прозвучала полностью
    char welcome_message_request_id[MESSAGE_ID_BYTES]; // Базовый ID запроса знакомства
    char welcome_message_id[MESSAGE_ID_BYTES]; // Фактический ID сохранённой записи знакомства
    bool welcome_message_saved; // Запись знакомства сохранена либо уже существует
    bool speech_reply;         // Звучит готовый ответ питомца
    bool speech_action_pending; // Звучит подтверждение или плеер ждёт начало трека
    uint32_t music_command_request; // Текущий номер фоновой команды плеера
    uint32_t music_reply_completed; // Номер фонового подтверждения после выхода звука
    uint32_t music_reply_failed; // Номер прерванного или недоступного подтверждения
    unsigned speech_output_level; // Пик отправленного речевого PCM с громкостью, 0-100
    bool speech_gateway;       // На карте задан адрес голосового шлюза
    uint32_t speech_request;    // Последняя обработанная команда отправки
    uint32_t speech_reply_completed; // Номер последнего штатно доигранного ответа шлюза
    uint32_t speech_reply_failed; // Номер последнего отменённого или недоступного ответа шлюза
    uint32_t speech_stream_request; // Номер захвата, отправляемого параллельно записи
    bool speech_sent;          // Буфер последней отправки принят работником
    unsigned archive_number;  // Выбранный номер файла, 0 для записи в RAM
    unsigned archive_ms;      // Длительность выбранной записи, мс
    unsigned archive_count;   // Число доступных записей
    bool archive_playing;     // Идет прослушивание из списка
    bool personal_audio;      // Голосовой фрагмент на карте доступен
    bool personal_playing;    // Звучит голосовой фрагмент
    uint32_t message_attempt; // Номер последней попытки проигрывания сообщения
    AudioMessageStatus_t message_status; // Результат попытки или текущий вывод
    AudioMessageError_t message_error_reason; // Причина ошибки той же попытки
    uint32_t message_archive_generation; // Поколение опубликованной истории
    uint32_t message_event_serial; // Номер обработанного запроса на отправку события
    bool message_event_saved; // Событие записано в исходящие
    bool ready;               // Кодеки открыты
    bool card;                // Файловая система SD доступна
    bool card_checked;        // Проверка microSD завершена
    bool startup_ready;       // Инициализированы локальные источники и голосовая модель
    bool saved;               // Последняя запись доступна
    int64_t music_beat_ms; // Расчетный выход удара на динамик, мс
    unsigned music_period_ms; // Период зафиксированного ритма, мс, ноль без темпа
    uint32_t music_elapsed_s; // Позиция композиции, секунды
    uint32_t music_duration_s; // Длительность композиции, секунды, ноль если неизвестна
    bool music_track_error; // Плашка ошибки текущей композиции
    bool music_paused;        // Позиция выбранной композиции сохранена
    bool music_buffering;     // Сетевой поток временно без звуковых данных
    bool music_seekable;      // Источник плеера поддерживает смещение позиции
    bool music_seeking;       // Идет поиск и прогрев MP3 перед выдачей
    MusicOrigin_t music_origin; // Источник плеера в текущем сеансе
    bool music_service_configured; // Запущен клиент веб-плеера
    uint64_t music_selection_revision; // Номер команды запущенного трека либо ноль
    uint64_t music_cover_revision; // Номер команды с обложкой либо ноль
    bool music_service_selected; // Есть доступный выбор веб-плеера
    bool music_shuffle;       // Случайный порядок треков
    PlayOrder_t play_order;   // Порядок автоматического воспроизведения
    unsigned track_number;    // Порядковый номер композиции выбранного источника
    unsigned track_total;     // Число доступных композиций выбранного источника
    uint32_t track_generation; // Поколение голосового списка, 0 до первого снимка
    bool error;               // Последняя операция завершилась ошибкой
    char title[AUDIO_TRACK_TITLE_BYTES]; // Байт UTF-8 по позиции в имени композиции
} AudioStatus_t;

typedef enum { AUDIO_WAKE_QUIET, AUDIO_WAKE_DUCK_MUSIC } AudioWakeMusic_t;

/* Открывает очередь и запускает рабочего владельца кодеков */
bool Audio_Init(Board_t *board, int volume, int sensitivity, MusicOrigin_t origin);
/* Передает команду без ожидания файловой системы */
void Audio_PreviewVolume(unsigned percent);
typedef enum {
    ACTION_VOICE_NONE,
#define ACTION_CLIP(name, offset, frames) ACTION_VOICE_##name,
#include "action_voice_data.inc"
#undef ACTION_CLIP
    ACTION_VOICE_COUNT,
} AudioActionVoice_t;

bool Audio_Command(AudioCommand_t command, int value);
bool Audio_CommandConfirmed(AudioCommand_t command, int value);
typedef enum { ACTION_VALUE_NONE, ACTION_VALUE_MINUTES, ACTION_VALUE_SECONDS, ACTION_VALUE_CLOCK } AudioActionValue_t;
/* Передает реплику действия, параметр и громкость до выключения звука (0 означает обычную). */
void Audio_SetPetVoiceStyle(int style);
bool Audio_WelcomeSpeak(WelcomeVoice_t line);
void Audio_WelcomeCancel(void);
bool Audio_WelcomeMessage(const char *id);
bool Audio_ActionVoice(AudioActionVoice_t phrase, int number, AudioActionValue_t units, unsigned previous_volume);
/* Передает номер фразы и выбор типа одним сообщением очереди. */
bool Audio_SendSpeech(uint32_t request, SpeechMessageKind_t kind);
/* Получение текстового ответа освобождает аудиотракт для принятых команд. */
void Audio_SpeechResolved(uint32_t request);
/* Голосовой разговор заранее выделяет номер для потоковой отправки. */
bool Audio_WakeSpeech(bool announce, uint32_t request, AudioWakeMusic_t music, const char *reason);
/* Забирает одно локальное срабатывание слова активации. */
bool Audio_TakeWake(void);
bool Audio_TakeReplyBarge(void);
/* Результат шлюза проходит тот же вход в диалог, что и локальная активация. */
void Audio_ConfirmMusicWake(void);
/* Запускает сохраненное вложение или останавливает указанную попытку. */
bool Audio_PlayMessage(uint32_t attempt, const Message_t *entry);
bool Audio_StopMessage(uint32_t attempt);
/* Записывает явно подтвержденную фразу в исходящие для настроенной пары. */
bool Audio_DraftMessage(SpeechMessageKind_t kind, const char *reply_to);
/* Передает подтвержденное текстовое пожелание владельцу карты. */
bool Audio_SendMessageEvent(uint32_t serial, MessageEvent_t event);
/* Передает сохранение владельцу microSD и читает результат или очередное непрослушанное. */
bool Audio_StoreMessage(const AudioMessageStore_t *request);
bool Audio_StoreMessageResult(bool *stored);
bool Audio_NextMessage(AudioMessageIncoming_t *incoming);
/* Сетевой владелец запрашивает одно вложение или подтверждает сохранение сервером. */
void Audio_RequestOutgoing(void);
bool Audio_TakeOutgoing(AudioMessageOutgoing_t *outgoing);
bool Audio_MarkOutgoingSaved(const char *id);
void Audio_RequestMessageReceipt(void);
bool Audio_TakeMessageReceipt(char id[MESSAGE_ID_BYTES]);
bool Audio_MarkMessageDelivered(const char *id);
bool Audio_RequestMessageHistory(MessageArchiveCursor_t before);
bool Audio_TakeMessageHistory(AudioMessageHistory_t *history);
bool Audio_DeleteMessage(const char *id);
bool Audio_TakeMessageDeletion(AudioMessageDeletion_t *deletion);
/* Передает актуальное состояние долгой реакции и разрешение звуков питомца */
void Audio_PetState(Sound_t held, bool enabled, bool sleeping);
/* Передает последний выбранный образец реакции с заменой текущего звука. */
void Audio_PreviewPet(Sound_t effect);
/* Разрешает фоновые вокализации на обычном лице. */
void Audio_PetFace(bool visible);
/* Во время заставки доступны только явные стартовые реакции, распознавание ждёт обычного экрана. */
void Audio_StartupActive(bool active);
/* Передает уровень непрерывного уведомления будильника, 0-100 процентов */
void Audio_Alarm(unsigned volume);
void Audio_AlarmPreview(unsigned volume);
/* Копирует согласованный снимок состояния */
void Audio_Status(AudioStatus_t *status);
/* Проверяет условие даты. NULL соответствует недостоверному RTC. */
bool Audio_PersonalAvailableAt(const struct tm *date);
/* Публикует достоверную дату RTC аудиозадаче или NULL при отсутствии даты. */
void Audio_PersonalDate(const struct tm *date);
/* Возвращает доступную записку, прочитанную при запуске, или NULL. Строка неизменна. */
const char *Audio_PersonalNote(void);
/* Копирует последнюю страницу списка по запросу AUDIO_TRACK_PAGE. */
bool Audio_TrackPage(AudioTrackPage_t *page);
/* Возвращает согласованный список и состояние плеера или false до загрузки. */
bool Audio_MusicCatalog(AudioMusicCatalog_t *catalog);
/* Ставит команду запуска трека только для указанного поколения списка. */
bool Audio_PlayTrack(uint32_t generation, unsigned index);
bool Audio_PlayTrackConfirmed(uint32_t generation, unsigned index);
bool Audio_PlayHostedTrack(MusicOrigin_t origin, unsigned index, unsigned playlist);
bool Audio_PlayFoundTrack(MusicOrigin_t origin, const char *ticket);
bool Audio_PlayFoundTrackConfirmed(MusicOrigin_t origin, const char *ticket);
