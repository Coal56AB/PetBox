#include "audio.h"
#include "app/settings_backup_io.h"
#include "app/settings_browser.h"
#include "display/emoji_asset.h"
#include "recordings.h"
#include "id3.h"
#include "mp3_source.h"
#include "radio_playback.h"
#include "music_beat.h"
#include "network/hosted_music.h"
#include "speech_segment.h"
#if defined(PETBOX_MUSIC_VOICE)
#include "speech_interrupt.h"
#define SPEECH_INTERRUPT_ENABLED 1
#endif
#if defined(SPEECH_INTERRUPT_ENABLED) && defined(PETBOX_MUSIC_VOICE)
#define MUSIC_VOICE_ENABLED 1
#endif
#include "wake_word.h"
#include "wav_source.h"
#include "network/radio_stream.h"
#include "network/speech_gateway.h"
#include "app/messages.h"
#include "app/message_archive.h"
#include "network/service_profile.h"
#include "message_storage.h"
#include "message_outbox.h"
#include "network/message_service.h"
#include "network/network.h"
#include "network/network_clock.h"
#include "network/remote_settings.h"
#include "diagnostics/diagnostic_log.h"
#include "network/ota_update.h"

#include <dirent.h>
#include <fcntl.h>
#include <errno.h>
#include <math.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>
#include "codec.h"
#include "diagnostics/audio_probe.h"
#include "pet_voice.h"
#include "sensors/services.h"
#include "wav.h"
#include "esp_log.h"
#include "esp_heap_caps.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"

enum { RATE = MIC_RATE_HZ, BLOCK = CODEC_BLOCK_FRAMES, RAM_SECONDS = 30, MAX_TRACKS = AUDIO_TRACK_LIMIT - 1, PATH_BYTES = 272 };
enum { PLAYLIST_SCAN_BYTES = 4096 };
enum { PET_MUTED = -1, PET_EVENT_MAX_US = 180000, PET_GAP_US = 220000 };
enum { PRESS_LOOKAHEAD_BLOCKS = 3 };
enum { REPLAY_UNITY = 256, REPLAY_LIMIT = 8, REPLAY_TARGET = 15000 };
enum { RING_SIGNAL_FRAMES = RATE * 2, RING_PERIOD_FRAMES = RATE * 3, CUE_FRAMES = RATE / 10 };
enum { WAKE_CUE_FRAMES = RATE * 30 / 100, END_CUE_FRAMES = RATE * 26 / 100, WAKE_CUE_TAIL_US = 60000 };
enum { MUSIC_DIALOGUE_GAIN_PERCENT = 18, MUSIC_DIALOGUE_WAIT_US = 10000000 };
enum { VOICE_PROBE_MUSIC_GRACE_US = 5000000 }; // Пауза между музыкой и фоновой пробой, мкс
enum { MUSIC_ANALOG_VOLUME_MIN = 50 };
enum { REPLY_BARGE_TAIL_US = 40000, REPLY_BARGE_CHECK_US = 190000,
    REPLY_BARGE_RETRY_US = 650000, REPLY_BARGE_NEAR_RETRY_US = 250000,
    REPLY_BARGE_VOTES = 5, REPLY_BARGE_FAST_VOTES = 2,
    REPLY_BARGE_WEAK_SILENCE = 5, REPLY_BARGE_LOW_VOTE_SILENCE = 7,
    REPLY_BARGE_WEAK_RETRY_US = 1500000 };
enum { REPLY_BARGE_BLOCKS = SPEECH_INTERRUPT_REPLY_HISTORY + REPLY_BARGE_CHECK_US / 10000 }; // Блоки предыстории и паузы
enum { REPLY_BARGE_BRIDGE_BLOCKS = 5 }; // Блоки сырого входа для стыка с асинхронным AEC
enum { REPLY_BARGE_STRONG_PCM = 120, REPLY_BARGE_NEAR_PCM = 80 }; // Средний модуль внешней речи PCM16
enum { REPLY_BARGE_NEAR_VOTES = 4 }; // Число уверенных речевых блоков в последних 160 мс
enum { REPLY_BARGE_RETRY_NEAR_VOTES = 3 }; // Число речевых блоков для ранней повторной проверки
enum { DIALOGUE_PURR_OFFSET = RATE * 18 / 100, DIALOGUE_PURR_FRAMES = RATE * 12 / 100, DIALOGUE_PURR_GAIN = 65 };
enum { PERSONAL_NOTE_BYTES = 360, PERSONAL_AUDIO_FRAMES = RATE * 60 };
enum { HOSTED_AUDIO_SETUP_TIMEOUT_MS = 11000 }; // Срок ответа музыкального реле с учётом подготовки потока, мс
enum { HOSTED_SELECTION_MAX_US = 120000000, MUSIC_ERROR_US = 2500000, MUSIC_END_TOLERANCE_S = 5 };
enum {
    DANCE_HOLD_MS = 4000, // Продолжение известного темпа во время звучания, мс
    DANCE_SILENCE_MS = 700, // Допустимый разрыв звучания перед остановкой, мс
    DANCE_SIGNAL_MIN = 24 // Минимальный средний модуль отсчетов PCM
};
typedef struct {
    AudioCommand_t command; // Операция рабочего потока
    int value;              // Параметр операции, для перемотки в секундах
    int64_t queued_us;      // Монотонное время команды, мкс
    SpeechMessageKind_t speech_kind; // Тип голосового сообщения для отправки
    uint32_t track_generation; // Поколение списка для голосового выбора композиции
    uint32_t wake_request;    // Номер потенциальной потоковой отправки
    const char *wake_reason; // Постоянная метка причины захвата
    AudioWakeMusic_t wake_music; // Действие с плеером перед началом диалога
    uint32_t message_attempt; // Номер попытки проигрывания вложения
    int action_number; // Число для голосового подтверждения либо -1
    AudioActionValue_t action_units; // Единицы параметра голосового подтверждения
    unsigned action_volume; // Громкость до выключения звука либо обычная при нуле
    bool action_confirmed; // Голосовое подтверждение уже прозвучало из ответа шлюза
    union {
        char message_audio[MESSAGE_ID_BYTES]; // ID вложения по позиции байта
        char music_ticket[MUSIC_TICKET_BYTES]; // Разрешение поиска по позиции байта
        struct {
            MusicOrigin_t origin; // Источник открытого списка
            unsigned playlist; // Номер списка либо избранное при нуле
        } hosted_track;
    };
    char message_id[MESSAGE_ID_BYTES]; // ID сообщения по позиции байта
} Request_t;

typedef struct {
    AcousticBlock_t block;   // Уровень и спектральные признаки
    SoundBearing_t bearing;  // Сглаженная оценка по последовательности блоков
    SoundBearing_t onset;    // Быстрая оценка текущего блока для фронта импульса
    bool signal;             // Звуковой сигнал, в том числе без известного направления
    int64_t time_ms;         // Время приема блока, мс
} ListenBlock_t;

typedef struct {
    Mp3Source_t *mp3;   // Декодер композиции MP3
    WavSource_t *wav;   // Источник композиции WAV
    bool radio;         // Плеер владеет текущим сетевым потоком
} MusicSource_t;

typedef struct {
    FILE *stream;       // Открытый файл композиции, NULL у встроенной мелодии
    MusicSource_t source; // Декодер и фаза преобразования на паузе
    uint32_t position;  // Следующий кадр композиции
    uint32_t total;     // Длина композиции, кадры
    bool active;        // Сохранён открытый источник
} MusicPause_t;

static QueueHandle_t requests, snapshots, track_pages;
typedef struct {
    WelcomeVoice_t line; // Номер фразы знакомства
    bool male; // Снимок выбранного пола на момент передачи
} WelcomeVoiceJob_t;
static QueueHandle_t welcome_voice_jobs; // Локальная реплика знакомства
static atomic_bool welcome_voice_cancel; // Запрос отмены нынешней подсказки
static atomic_bool welcome_voice_busy; // Локальная реплика ожидает вывод или звучит
static atomic_int welcome_voice_style; // Последний голосовой стиль, снимок пола для очереди
static QueueHandle_t welcome_message_jobs; // ID локальной записи знакомства
enum { WELCOME_VOICE_REQUEST = INT32_MAX }; // Отдельный номер, вне диалога владельца
static bool welcome_voice_discard; // Локальный клип отменён до полного вывода
enum { WELCOME_DMA_BLOCKS = CODEC_DMA_WINDOW_FRAMES / CODEC_BLOCK_FRAMES,
    WELCOME_WEIGHT_SLOTS = WELCOME_DMA_BLOCKS + 2 };
static uint32_t welcome_weight_total, welcome_weight_written; // Вес полного WAV и отправленных отсчётов
static uint32_t welcome_weight_history[WELCOME_WEIGHT_SLOTS]; // Накопленные веса по номеру блока DMA
static unsigned welcome_blocks, welcome_symbol_total; // Выданные блоки и символы реплики
static uint32_t welcome_frames_written; // Успешно переданные отсчёты PCM
static bool welcome_voice_active; // Локальная реплика готова и ожидает завершения DMA
static SemaphoreHandle_t music_catalog_lock; // Снимок читает сетевая задача
static AudioMusicCatalog_t *music_catalog; // Названия и состояние плеера в PSRAM
static uint32_t track_generation = 1; // Поколение списка в текущем сеансе
static Codec_t codec;
static AudioStatus_t state;
static MusicBeat_t music_beat; // Детектор ударов текущей композиции
static int64_t music_signal_ms; // Момент последнего звучащего блока, мс
static int music_direction = 1; // Направление ручного или автоматического перехода
static unsigned failed_music_tracks; // Число ошибок подряд от последней команды
static int64_t music_error_until; // Момент завершения показа ошибки, мкс
enum { HOSTED_RECOVERY_MAX_ATTEMPTS = 5, HOSTED_RECOVERY_WINDOW_US = 90000000 };
enum { HOSTED_RECOVERY_VOICE_WAIT_US = 8000000 }; // Срок уже отправленной команды при обрыве потока, мкс
static bool hosted_resume_pending; // Команда пуска ждет обновленного адреса
static HostedMusicSelection_t hosted_selection; // Последний выбор текущего сервиса
static struct {
    uint32_t cursor; // Абсолютная позиция восстановления, с
    unsigned attempts; // Число попыток без устойчивого воспроизведения
    int64_t retry_at, deadline; // Следующая попытка и предел ожидания сети, мкс
    bool pending; // Восстановление ожидает сеть или ответ
    bool inflight; // Запрос нового адреса принят сетевой задачей
    bool held; // Позиция сохранена после отказа
    bool manual_refresh; // Адрес обновляется по новой ручной команде
    int navigation; // Последнее переключение в ожидании восстановления: -1 или 1
    int64_t voice_until; // Время ожидания отправленной голосовой команды, мкс
} hosted_recovery;
static struct {
    char title[AUDIO_TRACK_TITLE_BYTES]; // Последнее название и исполнитель, UTF-8 по байту
    uint64_t revision;                  // Номер последнего выбора сервиса
    uint64_t cover_revision;            // Номер обложки либо ноль
    uint32_t duration_s;                // Длительность, с
    unsigned playlist;                  // Номер плейлиста либо избранное при нуле
} last_track[MUSIC_ORIGIN_COUNT]; // Метаданные по источнику музыки
static int volume, sensitivity;
static atomic_uint preview_volume; // Процент плюс один, ноль без нового уровня
static unsigned selected, track_count, record_number, last_number;
static uint64_t shuffled_tracks; // Бит номера трека от 0, прозвучавшего в цикле
static char (*tracks)[PATH_BYTES];
static RecordingIndex_t *recordings;
static char record_path[48];
static int16_t *memory;
static const int16_t *replay_samples; // Текущий источник воспроизведения из RAM
static int16_t *speech_pcm; // Блоки ручной сессии, моно PCM16 в PSRAM
static SpeechSegment_t speech;
static bool speech_from_wake; // После слова активации применяется более мягкий порог
enum { WAKE_QUIET_THRESHOLD = 48 }; // Порог WakeNet при выключенном динамике, сотые доли
static uint32_t wake_stream_candidate; // Номер текущего вопроса после пробуждения
static uint32_t streaming_speech; // Аудиозадача ещё передаёт отсчёты этого вопроса
#ifdef MUSIC_VOICE_ENABLED
enum { MUSIC_VOICE_BLOCKS = 400, MUSIC_VOICE_TAIL_BLOCKS = 55 }; // Захват команды и хвост тишины, блоки по 10 мс
static bool music_listener; // Состояние опорного канала во время музыки
static SpeechInterruptProfile_t music_profile; // Текущий режим микрофонов и эхоподавления
static bool music_wake_listening; // Непрерывная подача разрешена в текущем такте
enum { MUSIC_VOICE_MIC_DELAY = 64 }; // Отсчёты микрофона между DMA и входом AEC, 4 мс
enum { MUSIC_WAKE_VOLUME_MAX = 25, MUSIC_WAKE_GAIN_DB = 21 }; // Громкость плеера в процентах и усиление микрофонов в дБ
enum { MUSIC_ANALOG_GAIN_DB = 18 }; // Усиление микрофонов на аналоговой опоре, дБ
enum {
    MUSIC_GAIN_STEP_DB = 6,     // Снижение усиления микрофонов на громкой композиции, дБ
    MUSIC_GAIN_CLIP_LEVEL = 30000, // Модуль отсчёта PCM16 около границы насыщения
    MUSIC_GAIN_CLIP_SAMPLES = 4, // Минимум ограниченных отсчётов в блоке
    MUSIC_GAIN_CLIP_BLOCKS = 20, // Окно насыщения, блоки по 10 мс
    MUSIC_GAIN_CLIP_VOTES = 3,  // Блоки с насыщением в окне
    MUSIC_GAIN_NEAR_US = 200000 // Пауза после внешней речи до смены усиления, мкс
};
static struct {
    unsigned applied, base;     // Действующее и исходное усиление микрофонов, дБ
    uint32_t clips;              // Признаки насыщенных блоков в окне
    int64_t near_at;             // Последний блок внешней речи, мкс
    bool pending, reduced;       // Снижение ожидает конца реплики или уже применено
} music_gain;
enum { REPLY_CLIP_VOLUME_MIN = 90 }; // Громкость ответа, при которой требуется запас входа, %
enum { MUSIC_ANALOG_QUIET_MIN = 5, MUSIC_ANALOG_QUIET_MAX = 15 }; // Границы аналоговой опоры при тихой музыке, %
enum { MUSIC_ANALOG_REF_SLOT = 0, MUSIC_ANALOG_REF_GAIN = 16 }; // Слот отвода MIC3 и масштаб к PCM цифровой опоры
#ifdef PETBOX_AUDIO_DIAG
enum { MUSIC_VOICE_HISTORY = PROBE_MIC_DELAY_MAX }; // Предельная задержка стенда, отсчёты
#else
enum { MUSIC_VOICE_HISTORY = MUSIC_VOICE_MIC_DELAY }; // Задержка рабочего входа, отсчёты
#endif
static int16_t music_voice_history[MUSIC_VOICE_HISTORY]; // История первого микрофона, PCM16
static int16_t music_voice_second_history[MUSIC_VOICE_HISTORY]; // История второго микрофона, PCM16
static bool music_aligned; // Непрерывная опора проходит в фильтр
static int16_t *music_phrase; // Выделенная очищенная реплика
static unsigned music_phrase_blocks, music_phrase_tail; // Позиция записи и тихий хвост, блоки
static unsigned music_wake_blocks; // Число очищенных блоков, переданных WakeNet
#ifdef PETBOX_AUDIO_DIAG
static unsigned music_phrase_sequence[MUSIC_VOICE_BLOCKS]; // Номер исходного блока для каждого блока фразы
#endif
static uint32_t music_voice_serial = UINT32_C(0x40000000); // Номера фоновых запросов
#endif
static float speech_background; // Оценка фона вопроса, единицы PCM16
static bool speech_personal; // Ручная запись для личного сообщения
static int64_t speech_after_us; // Начало приема после касания и остаточного звука, мкс
static uint32_t speech_overruns; // Счетчик потерь DMA на момент начала сессии
enum { SPEECH_CANCEL = 1u, SPEECH_END_CUE = 2u }; // Биты запроса закрытия
static atomic_uint speech_cancel; // Отмена сессии обходит заполненную очередь
static atomic_uint speech_resolved; // Текстовый ответ шлюза принят приложением, номер запроса
static const char *speech_entry_reason; // Причина текущего захвата, принадлежит аудиозадаче
static atomic_bool wake_detected; // Локальное срабатывание для задачи интерфейса
static atomic_bool personal_stop; // Выход из записки обходит заполненную очередь
static atomic_bool personal_note_ready; // Признак публикации неизменяемой строки
static atomic_uint personal_open_day = UINT32_MAX; // ГГГГММДД, 0 без даты, UINT32_MAX при ошибке или до чтения
static atomic_uint personal_clock_day; // ГГГГММДД по достоверному RTC, 0 при отсутствии даты
static char personal_note[PERSONAL_NOTE_BYTES + 1]; // Байты UTF-8 по позиции в записке
static const char personal_audio_path[] = "/sd/PETBOX/NOTE.WAV";
static char speech_url[SPEECH_GATEWAY_URL_BYTES]; // Адрес из VOICE.URL, байты UTF-8
static const char *speech_ca; // Доверенный PEM из VOICE.CRT живет до выключения
static const char *speech_key; // Необязательный пароль VOICE.KEY живет до выключения
static bool last_in_ram;
static unsigned last_recorded_ms;
static unsigned alarm_left;
static unsigned cue_left;
static PetVoice_t dialogue_purr;       // Огибающая мурчания
static bool dialogue_purr_requested;    // Жест ждет блока входа
static bool dialogue_purr_output;       // DMA еще выводит мурчание
static unsigned wake_cue_left; // Отсчёты оставшейся ноты активации
static int64_t music_speech_until; // Момент возврата громкости при отсутствии команды, мкс
static bool music_speech_captured; // Принятая поверх музыки фраза ожидает ответ шлюза
static bool dialogue_paused_music; // Музыка временно остановлена на время голосового ответа
static int64_t reply_barge_check_at, reply_barge_retry_at; // Начало проверки и следующая попытка, мкс
static int64_t reply_barge_weak_retry_at; // Повтор слабого кандидата после тишины, мкс
static uint16_t reply_barge_near; // Речевые признаки AEC в последних 16 блоках текущей попытки
static atomic_bool reply_barged; // Голосовой ответ прерван внешней фразой
static int cue_volume;
static unsigned wheel_ticks; // Щелчки колеса, по одному на аудиоблок
static Sound_t cue_sound; // Тембр короткого сигнала
static atomic_uint ring_volume;
static atomic_uint alarm_preview_volume;
static FILE *stream;
static const char message_directory[] = "/sd/PETBOX/MESSAGES"; // Каталог общего архива
static const char message_outbox_directory[] = "/sd/PETBOX/MESSAGES/OUTBOX"; // Каталог исходящих
static char playing_message_id[MESSAGE_ID_BYTES]; // ID файла метаданных активного WAV
static char last_draft_id[MESSAGE_ID_BYTES]; // ID записи, статус которой открыт на лице
static QueueHandle_t message_store_jobs, message_store_results, message_unheard; // Обмен с сетью и приложением
static QueueHandle_t message_outgoing, message_sent; // Вложение для сети и отметка сервера
static QueueHandle_t message_receipt, message_delivered; // ID для сверки и отметка доставки
static QueueHandle_t message_history_jobs, message_history_results; // Курсор и страница истории
typedef struct {
    MessageArchiveCursor_t before; // Курсор запрошенной страницы
    uint32_t serial; // Поколение запроса от графической задачи
} MessageHistoryRequest_t;
static atomic_uint message_history_serial; // Последний поставленный запрос истории
static AudioMessageHistory_t *message_history_cache; // Страница в PSRAM, доступна аудиозадаче
static QueueHandle_t message_delete_jobs, message_delete_results; // Подтвержденное удаление и итог
static atomic_bool message_outgoing_requested; // Сетевой владелец готов принять одну запись
static atomic_bool message_receipt_requested; // Сетевой владелец готов сверить доставку
static bool message_outgoing_empty; // Подтверждённое отсутствие записи для отправки
enum { MESSAGE_RECEIPT_CACHE = 8 };
static struct {
    uint64_t after; // Последняя проверенная позиция исходящих
    char ids[MESSAGE_RECEIPT_CACHE][MESSAGE_ID_BYTES]; // ID ожидаемых квитанций в порядке отправки
    unsigned count; // Число найденных ID
    unsigned next; // Индекс следующего ID в полном снимке
    bool complete; // Прочитан весь диапазон и все ID помещаются в снимок
    bool overflow; // Для текущего диапазона требуются обходы с курсором
} receipt_cache;
static uint64_t message_sequence; // Последняя опубликованная позиция очереди
static uint64_t message_notice_sequence; // Первая запись текущего сеанса, 0 до появления
static int64_t message_scan_at; // Следующий опрос карты, мкс
static void *speech_reply_buffer; // Буфер HTTPS WAV, который читает текущий поток
static SpeechGatewayPcm_t *speech_reply_pcm; // Право чтения кольца HTTPS PCM
static uint32_t speech_reply_request, speech_reply_draining; // Текущий ответ и его последний блок в DMA
static SpeechGatewayReply_t music_action_reply; // Подтверждение фоновой команды без смены источника музыки
static uint32_t music_reply_draining; // Номер последнего блока фонового подтверждения в DMA
static MusicSource_t music; // Источник текущего потока плеера
static MusicPause_t paused_music;
static RadioPlayback_t station; // Единственное сетевое воспроизведение, включая паузу
static uint32_t position, total, memory_length;
static unsigned replay_peak;
static uint32_t record_overruns;
#ifdef PETBOX_AUDIO_DIAG
static unsigned file_read_us, file_write_us;
static unsigned reply_underrun_blocks, reply_pause_blocks; // Пустые блоки сети и проверки перебивания по 10 мс
static unsigned action_trace_sequence; // Номер принятого блока во время диагностики готового клипа
static unsigned music_reply_frames; // Число отсчётов фонового WAV, переданных в I2S
#ifdef PETBOX_SILENT_DIAG
static uint32_t probe_gateway_request; // Номер цифровой проверки пути до готового звука
static uint32_t probe_gateway_serial = UINT32_C(0x70000000); // Номера отдельных цифровых разговоров
static int64_t probe_gateway_idle_at; // Момент завершения обмена без звукового результата, мкс
static unsigned probe_gateway_offset; // Переданные отсчёты цифровой потоковой реплики
#endif
static atomic_uint probe_state;
static ProbeMode_t probe_mode;
static int16_t *probe_raw;
static unsigned probe_seconds;
static ProbeReport_t probe_report;
static ProbeSpeechConfig_t probe_speech_config; // Параметры текущего прогона
static portMUX_TYPE probe_lock = portMUX_INITIALIZER_UNLOCKED;
static unsigned probe_sequence; // Последний серийный номер исходного PCM блока
static unsigned probe_first, probe_blocks; // Первый номер и число записанных блоков прогона
static unsigned probe_wake_next; // Следующий очищенный блок для непрерывного WakeNet
static unsigned probe_drain_blocks; // Блоки штатного тракта после заполнения WAV
static unsigned probe_volume; // Громкость до прогона, проценты
static uint32_t probe_idle_us[2]; // Время задачи IDLE каждого ядра перед прогоном, мкс
static MusicOrigin_t probe_origin; // Источник плеера до прогона
static int64_t probe_start_us; // Начало прогона, мкс
static atomic_bool probe_speech; // Акустическая проба удерживает срабатывания на стенде
static bool probe_reply_playing; // Аудиозадача выводит стендовый ответ
static unsigned probe_reply_cut; // Номер блока остановки для записи продолжения реплики
static unsigned probe_reply_check_at; // Блок начала проверочной паузы ответа
static unsigned probe_reply_check_votes; // Блоки внешней речи в проверочной паузе
static unsigned probe_reply_retry_after; // Первый допустимый блок следующей проверки
static unsigned probe_reply_first_clean; // Первый блок очищенной предыстории кандидата
enum {
    PROBE_REPLY_ECHO_TAIL = 4, // Блоки по 10 мс до затихания динамика
    PROBE_REPLY_CONFIRM_BLOCKS = 10, // Предельная длина проверочной паузы, блоки по 10 мс
    PROBE_REPLY_CONFIRM_MEAN = 16, // Нижний порог среднего модуля, PCM16
    PROBE_REPLY_CONFIRM_EDGE = 5, // Нижний порог средней разности, PCM16
    PROBE_REPLY_CONFIRM_VOTES = 3, // Число блоков внешней речи
    PROBE_REPLY_RETRY_BLOCKS = 20, // Минимальная пауза между проверками, блоки по 10 мс
};
enum { PROBE_IDLE, PROBE_PENDING, PROBE_DONE, PROBE_RUNNING };
enum { PROBE_MIC1, PROBE_MIC2, PROBE_REF, PROBE_CLEAN, PROBE_WAKE_PCM, PROBE_REQUEST_PCM, PROBE_FLAGS };
enum { PROBE_CLEAN_VALID = 0x1000, PROBE_REF_VALID = 0x2000, PROBE_WAKE_VALID = 0x4000, PROBE_REQUEST_VALID = 0x8000 };

static void ProbeWakeDetected(void)
{
    unsigned elapsed_ms = (esp_timer_get_time() - probe_start_us) / 1000;
    if (!probe_report.wake++)
        probe_report.wake_ms = elapsed_ms;
    ESP_LOGI("wake", "Probe wake_ms=%u", elapsed_ms);
}

/* В режиме счётчиков буфер хранит только блоки в окне задержки DSP. */
static int16_t *ProbeSpeechBlock(unsigned block)
{
    unsigned slot = probe_speech_config.counts_only ? block % PROBE_RING_BLOCKS : block;
    return probe_raw + slot * BLOCK * PROBE_SPEECH_CHANNELS;
}

/* Аудиозадача и DSP записывают дорожки по номеру исходного 10-мс блока. */
static void ProbeTrack(unsigned sequence, unsigned channel, const int16_t *samples, unsigned flags)
{
    if (!sequence || !atomic_load_explicit(&probe_speech, memory_order_relaxed))
        return;
    portENTER_CRITICAL(&probe_lock);
    unsigned block = sequence - probe_first;
    if (probe_first && block < probe_blocks &&
        (!probe_speech_config.counts_only || probe_blocks - block <= PROBE_RING_BLOCKS)) {
        int16_t *target = ProbeSpeechBlock(block);
        if (samples) {
            for (unsigned index = 0; index < BLOCK; ++index)
                target[index * PROBE_SPEECH_CHANNELS + channel] = samples[index];
        }
        target[PROBE_FLAGS] |= flags;
    }
    portEXIT_CRITICAL(&probe_lock);
}

void AudioProbe_DspBlock(unsigned sequence, const int16_t *clean, unsigned flags)
{
    ProbeTrack(sequence, PROBE_CLEAN, clean, flags | PROBE_CLEAN_VALID);
    AudioProbe_ReplyTraceClean(sequence, clean, flags);
}
#endif
static Sound_t sound;
static PetVoice_t voice;
static PetVoice_t action_voice; // Текущая голосовая реплика о действии
static int64_t action_voice_until; // Крайний срок вывода реплики с запасом на сбои I2S, мкс
enum { ACTION_QUEUE_CLIPS = 32 }; // Клипы составных подтверждений в порядке приёма
static struct {
    AudioActionVoice_t phrase; // Подготовленный звуковой клип
    unsigned previous_volume; // Особая громкость для подтверждения отключения
} action_clips[ACTION_QUEUE_CLIPS]; // Кольцо ожидающих клипов
static unsigned action_previous_volume; // Громкость до выключения звука для текущего клипа
static unsigned action_head, action_count; // Первый ожидающий клип и число клипов
static Request_t music_start; // Команда запуска после последнего блока подтверждения
static bool music_start_pending; // Динамик ещё выводит подтверждение
static bool voice_music_starting; // Голосовой запуск ещё ждёт первого блока музыки
static atomic_int pet_state;
static atomic_int pet_preview_request; // Последний выбранный образец реакции
static Sound_t pending_pet_preview; // Образец, ожидающий затухания прежнего звука
static atomic_bool pet_on_face; // Фоновые реакции звучат только на обычном лице
static atomic_bool startup_active; // Заставка разрешает только явные стартовые реакции
static Sound_t startup_chime; // Текущий явный клип запуска
#ifdef PETBOX_AUDIO_DIAG
static unsigned startup_chime_frames; // Успешно переданные отсчеты клипа, PCM16
static bool music_latency_pcm_logged; // Первый непустой PCM текущей облачной композиции уже отмечен
static bool music_latency_write_logged; // Первый успешный вывод текущей облачной композиции уже отмечен
#endif
static atomic_bool pet_sleeping;
static int observed_pet_state;
static Sound_t pending_held;
static bool pending_wink;
static int64_t pet_allowed_us;
static int16_t mono[BLOCK], input[BLOCK * MIC_FRAME_WORDS];
static int32_t output[BLOCK * 2];
static int64_t quiet_until;
static AcousticState_t acoustics;
static AcousticDirection_t direction;
static AcousticFocus_t focus;
static SoundBearing_t impulse_bearing = BEARING_UNKNOWN; // Первая достоверная сторона фронта хлопка
static ListenBlock_t listen_blocks[PRESS_LOOKAHEAD_BLOCKS]; // Соседние блоки по порядку приема
static unsigned listen_index, listen_count;

/* Нулевое поколение зарезервировано для отсутствующего снимка. */
static void TrackCatalogChanged(void)
{
    if (++track_generation == 0)
        ++track_generation;
}

/* Время поступает с монотонного таймера в микросекундах */
static int64_t Now(void)
{
    return esp_timer_get_time();
}

/* Все клипы одной реплики остаются в порядке приёма команды. */
static bool ActionVoiceBusy(void)
{
    return action_voice.pcm || action_count || music_action_reply.stream || music_reply_draining;
}

static void ClearActionVoice(void)
{
    action_voice = (PetVoice_t){0};
    action_head = action_count = action_previous_volume = 0;
}

static void QueueActionClip(AudioActionVoice_t action, unsigned previous_volume)
{
    unsigned tail = (action_head + action_count) % ACTION_QUEUE_CLIPS; // Следующая свободная позиция
    action_clips[tail].phrase = action;
    action_clips[tail].previous_volume = previous_volume;
    ++action_count;
}

static bool ActionVoiceAllowed(void)
{
    return volume && atomic_load_explicit(&pet_state, memory_order_relaxed) != PET_MUTED;
}

/* Голосовые подсказки соблюдают общую громкость и тихий режим. */
static void SpeakAction(AudioActionVoice_t action)
{
    if (action > ACTION_VOICE_NONE && action < ACTION_VOICE_COUNT && action_count < ACTION_QUEUE_CLIPS &&
        ActionVoiceAllowed())
        QueueActionClip(action, 0);
}

/* Число составляется из заранее подготовленных слов. */
static void QueueActionNumber(unsigned number, bool feminine, unsigned previous_volume)
{
    unsigned remainder = number;
    if (remainder >= 100) {
        AudioActionVoice_t hundreds = remainder >= 300 ? ACTION_VOICE_NUMBER_300 :
            remainder >= 200 ? ACTION_VOICE_NUMBER_200 : ACTION_VOICE_NUMBER_100;
        QueueActionClip(hundreds, previous_volume);
        remainder %= 100;
    }
    if (remainder >= 20) {
        QueueActionClip(ACTION_VOICE_NUMBER_20 + remainder / 10 - 2, previous_volume);
        remainder %= 10;
    }
    if (remainder || !number) {
        AudioActionVoice_t word = ACTION_VOICE_NUMBER_0 + remainder;
        if (feminine && remainder <= 2 && remainder)
            word = remainder == 1 ? ACTION_VOICE_NUMBER_FEM_ONE : ACTION_VOICE_NUMBER_FEM_TWO;
        QueueActionClip(word, previous_volume);
    }
}

/* Параметр подтверждения не требует сетевого синтеза. */
static void SpeakActionValue(AudioActionVoice_t phrase, int number, AudioActionValue_t units, unsigned previous_volume)
{
    if (phrase <= ACTION_VOICE_NONE || phrase >= ACTION_VOICE_COUNT || action_count + 6 > ACTION_QUEUE_CLIPS ||
        (!previous_volume && !ActionVoiceAllowed()))
        return;
    QueueActionClip(phrase, previous_volume);
    if (number < 0)
        return;
    if (units == ACTION_VALUE_CLOCK) {
        unsigned hour = (unsigned)number / 60, minute = (unsigned)number % 60; // Часы и минуты
        QueueActionNumber(hour, false, previous_volume);
        if (minute < 10)
            QueueActionNumber(0, false, previous_volume);
        QueueActionNumber(minute, false, previous_volume);
        return;
    }
    if (number > 300)
        return;
    bool timed = units == ACTION_VALUE_MINUTES || units == ACTION_VALUE_SECONDS;
    QueueActionNumber((unsigned)number, timed, previous_volume);
    if (timed) {
        unsigned last = (unsigned)number % 10, tail = (unsigned)number % 100; // Окончание числительного
        unsigned form = tail >= 11 && tail <= 14 ? 2 : last == 1 ? 0 : last >= 2 && last <= 4 ? 1 : 2;
        AudioActionVoice_t base = units == ACTION_VALUE_MINUTES ? ACTION_VOICE_MINUTE_ONE : ACTION_VOICE_SECOND_ONE;
        QueueActionClip(base + form, previous_volume);
    }
}

/* Аудиозадача забирает следующий клип только после конца предыдущего. */
static void AdvanceActionVoice(void)
{
    if (!ActionVoiceAllowed() && !action_previous_volume)
        action_voice = (PetVoice_t){0};
    if (action_voice.pcm || state.speech_reply || music_action_reply.stream || music_reply_draining)
        return;
    while (action_count) {
        AudioActionVoice_t phrase = action_clips[action_head].phrase;
        action_previous_volume = action_clips[action_head].previous_volume;
        action_head = (action_head + 1) % ACTION_QUEUE_CLIPS;
        --action_count;
        if (!action_previous_volume && !ActionVoiceAllowed())
            continue;
        PetVoice_StartAction(&action_voice, phrase);
        action_voice_until = Now() + action_voice.frames * INT64_C(1000000) / RATE + 500000;
        return;
    }
    ClearActionVoice();
}

/* Штатные файлы воспроизводятся по тому же имени, что использует запись */
static void RecordingPath(char path[48], unsigned number)
{
    snprintf(path, 48, "/sd/PB%05u.WAV", number);
}

static unsigned RecordingDuration(unsigned number)
{
    if (!number)
        return 0;
    char path[48];
    RecordingPath(path, number);
    FILE *file = fopen(path, "rb");
    uint32_t samples = 0;
    bool valid = Wav_Open(file, &samples);
    if (file)
        fclose(file);
    return valid ? samples / (RATE / 1000) : 0;
}

/* После запуска и новой записи список открывается на самой свежей позиции */
static void ArchiveNewest(void)
{
    state.archive_count = recordings ? recordings->count : (!state.card && state.saved ? 1u : 0u);
    state.archive_number = recordings ? last_number : 0;
    state.archive_ms = state.archive_count ? last_recorded_ms : 0;
}

static bool AudioIdle(void)
{
    return state.mode == AUDIO_QUIET && !speech_reply_draining &&
        !atomic_load_explicit(&ring_volume, memory_order_relaxed);
}

typedef struct {
    const uint8_t *data; // Сжатый диапазон встроенного MP3
    size_t size; // Полный размер диапазона, байты
    size_t offset; // Следующий байт декодеру
} WelcomeVoiceInput_t;

/* Декодер читает короткий клип из диапазона общего MP3 без копии с Flash. */
static size_t ReadWelcomeVoice(void *context, uint8_t *destination, size_t capacity, bool *ended, bool *error)
{
    WelcomeVoiceInput_t *input = context;
    size_t remaining = input->size - input->offset;
    size_t count = remaining < capacity ? remaining : capacity;
    memcpy(destination, input->data + input->offset, count);
    input->offset += count;
    *ended = input->offset == input->size;
    *error = false;
    return count;
}

/* Встроенные реплики используют тот же PCM-вес, что и серверные WAV. */
static uint32_t WelcomeVoiceWeight(const int16_t *pcm, unsigned count)
{
    if (!count)
        return 0;
    uint32_t sum = 0; // Сумма модулей PCM одной порции
    for (unsigned index = 0; index < count; ++index)
        sum += pcm[index] < 0 ? -(int32_t)pcm[index] : pcm[index];
    unsigned level = sum / count / 120;
    return count * (1 + (level > 12 ? 12 : level));
}

/* Подготовка полностью декодирует одну фразу до начала вывода в I2S. */
static int16_t *DecodeWelcomeVoice(WelcomeVoice_t line, bool male, unsigned *samples)
{
    const uint8_t *data;
    size_t bytes;
    if (!WelcomeVoice_Clip(line, male, &data, &bytes) ||
        bytes > (SIZE_MAX / sizeof(int16_t) - RATE) * 3 / 16)
        return NULL;
    WelcomeVoiceInput_t input = {.data = data, .size = bytes};
    Mp3Source_t *decoder = Mp3Source_OpenInput(ReadWelcomeVoice, &input);
    if (!decoder)
        return NULL;
    size_t capacity = bytes * 16 / 3 + RATE;
    int16_t *pcm = heap_caps_malloc(capacity * sizeof(*pcm), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!pcm) {
        Mp3Source_Close(decoder);
        return NULL;
    }
    size_t used = 0;
    bool ended = false, failed = false;
    while (!ended && !failed && !atomic_load_explicit(&welcome_voice_cancel, memory_order_acquire)) {
        if (used == capacity) {
            if (capacity > SIZE_MAX / 2 / sizeof(*pcm)) {
                failed = true;
                break;
            }
            size_t next = capacity * 2;
            int16_t *grown = heap_caps_realloc(pcm, next * sizeof(*pcm), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
            if (!grown) {
                failed = true;
                break;
            }
            pcm = grown;
            capacity = next;
        }
        unsigned available = capacity - used < BLOCK ? (unsigned)(capacity - used) : BLOCK;
        unsigned count = Mp3Source_Read(decoder, pcm + used, available, &ended, &failed);
        used += count;
    }
    Mp3Source_Close(decoder);
    if (failed || atomic_load_explicit(&welcome_voice_cancel, memory_order_acquire) || !ended || !used) {
        heap_caps_free(pcm);
        return NULL;
    }
    *samples = (unsigned)used;
    return pcm;
}

/* UTF-8 длина нужна для привязки раскрытия мордочки к выведенному голосу. */
static unsigned WelcomeVoiceSymbols(const char *text)
{
    unsigned symbols = 0;
    for (const unsigned char *ch = (const unsigned char *)text; *ch; ++ch)
        if ((*ch & 0xC0) != 0x80)
            ++symbols;
    return symbols;
}

/* Печать сохраняет тот же порядок экранной части и продолжения реплики. */
static unsigned WelcomeVoiceLineSymbols(WelcomeVoice_t line)
{
    const char *text = WelcomeVoice_Text(line);
    const char *addition = WelcomeVoice_Addition(line);
    unsigned symbols = WelcomeVoiceSymbols(text);
    if (*addition) {
        size_t length = strlen(text);
        bool punctuation = length && strchr(".!?", text[length - 1]);
        symbols += (punctuation ? 1 : 2) + WelcomeVoiceSymbols(addition);
    }
    return symbols;
}

/* Локальный MP3 становится штатным PCM-ответом только после полной подготовки. */
static bool StartWelcomeVoice(WelcomeVoiceJob_t job)
{
    if (!volume)
        return false;
    unsigned samples = 0;
    int16_t *pcm = DecodeWelcomeVoice(job.line, job.male, &samples);
    if (!pcm)
        return false;
    if (atomic_load_explicit(&welcome_voice_cancel, memory_order_acquire) || !AudioIdle() ||
        state.speech_status != SPEECH_STATUS_IDLE || state.speech_reply) {
        heap_caps_free(pcm);
        return false;
    }
    welcome_voice_discard = false;
    welcome_voice_active = true;
    state.welcome_voice_ok = false;
    state.welcome_voice_frames = samples;
    state.welcome_voice_played = state.welcome_voice_symbols = 0;
    welcome_weight_total = 0;
    welcome_weight_written = welcome_frames_written = 0;
    welcome_blocks = 0;
    welcome_symbol_total = WelcomeVoiceLineSymbols(job.line);
    for (unsigned offset = 0; offset < samples;) {
        unsigned count = samples - offset < BLOCK ? samples - offset : BLOCK;
        welcome_weight_total += WelcomeVoiceWeight(pcm + offset, count);
        offset += count;
    }
    welcome_weight_history[0] = 0;
    heap_caps_free(speech_reply_buffer);
    speech_reply_buffer = pcm;
    stream = NULL;
    SpeechGateway_ClosePcm(speech_reply_pcm);
    speech_reply_pcm = NULL;
    speech_reply_request = WELCOME_VOICE_REQUEST;
    total = samples;
    position = 0;
    sound = SOUND_NONE;
    cue_left = 0;
    state.error = false;
    state.speech_reply = true;
    state.mode = AUDIO_EFFECT;
    ESP_LOGI("welcome", "local voice playback start samples=%u", (unsigned)samples);
    return true;
}

static void ArchiveMove(bool newer)
{
    if (!recordings || !state.archive_count || !AudioIdle())
        return;
    state.archive_number = newer ? RecordingIndex_Next(recordings, state.archive_number) :
        RecordingIndex_Previous(recordings, state.archive_number);
    state.archive_ms = state.archive_number == last_number ? last_recorded_ms : RecordingDuration(state.archive_number);
    state.error = false;
}

/* Плеер распознает расширение независимо от регистра букв. */
static bool HasSuffix(const char *name, const char *extension)
{
    const char *suffix = strrchr(name, '.');
    return suffix && !strcasecmp(suffix, extension);
}

/* Обновляет список композиций и находит последнюю запись прошлых сеансов */
static void ScanCard(void)
{
    DIR *dir = opendir("/sd");
    if (!dir)
        return;

    struct dirent *entry;
    while ((entry = readdir(dir))) {
        const char *suffix = strrchr(entry->d_name, '.');
        bool listed = HasSuffix(entry->d_name, ".mp3") || HasSuffix(entry->d_name, ".m3u");
        if (!listed && (!suffix || strcasecmp(suffix, ".wav")))
            continue;

        char path[PATH_BYTES];
        if (snprintf(path, sizeof(path), "/sd/%s", entry->d_name) >= sizeof(path))
            continue;
        if (listed) {
            struct stat info;
            if (tracks && track_count < MAX_TRACKS && stat(path, &info) == 0 &&
                S_ISREG(info.st_mode) && info.st_size > 0)
                strlcpy(tracks[track_count++], path, PATH_BYTES);
            continue;
        }
        FILE *file = fopen(path, "rb");
        WavPcmInfo_t info;
        bool valid = Wav_OpenMusic(file, &info);
        if (file)
            fclose(file);
        if (!valid)
            continue;

        unsigned number = info.rate == RATE && info.channels == 1 ? RecordingNumber(entry->d_name) : 0;
        if (recordings && number)
            RecordingIndex_Mark(recordings, number);
        if (number > last_number) {
            last_number = number;
            state.saved = true;
            last_recorded_ms = state.recorded_ms = info.frames / (RATE / 1000);
        }
        if (tracks && track_count < MAX_TRACKS)
            strlcpy(tracks[track_count++], path, PATH_BYTES);
    }
    closedir(dir);
    record_number = last_number;
    ArchiveNewest();
}

/* Буферы композиции освобождаются перед закрытием файла. */
static void ReleaseMusicSource(MusicSource_t *source)
{
    if (source->radio)
        RadioPlayback_Stop(&station);
    Mp3Source_Close(source->mp3);
    WavSource_Close(source->wav);
    *source = (MusicSource_t){0};
}

/* Закрывает поток и публикует только целый файл с верным заголовком */
/* Фоновая реплика не владеет музыкальным декодером. */
static void ReleaseMusicReply(bool complete)
{
    uint32_t request = music_action_reply.request;
#ifdef PETBOX_AUDIO_DIAG
    if (request)
        ESP_LOGI("voice_output", "Music reply frames=%u complete=%u", music_reply_frames, (unsigned)complete);
    music_reply_frames = 0;
#endif
    if (music_action_reply.stream)
        fclose(music_action_reply.stream);
    heap_caps_free(music_action_reply.allocation);
    SpeechGateway_ClosePcm(music_action_reply.pcm);
    music_action_reply = (SpeechGatewayReply_t){0};
    if (request) {
        if (complete)
            music_reply_draining = request;
        else
            state.music_reply_failed = request;
    }
}

static void CancelMusicReply(void)
{
    if (music_action_reply.request)
        ReleaseMusicReply(false);
    if (music_reply_draining) {
        state.music_reply_failed = music_reply_draining;
        music_reply_draining = 0;
    }
}

static void StopOutput(bool keep_dialogue)
{
    CancelMusicReply();
    if (speech_reply_request) {
        state.speech_reply_failed = speech_reply_request;
        speech_reply_request = 0;
    }
#ifdef PETBOX_AUDIO_DIAG
    probe_reply_playing = false;
    probe_reply_check_at = 0;
    if (speech_reply_pcm)
        ESP_LOGI("voice_output", "Reply PCM frames=%u underrun=%u barge_pause=%u",
            (unsigned)position, reply_underrun_blocks, reply_pause_blocks);
    reply_underrun_blocks = reply_pause_blocks = 0;
#endif
    reply_barge_check_at = reply_barge_retry_at = reply_barge_weak_retry_at = 0;
    reply_barge_near = 0;
    // Один блок ещё может находиться в очереди вывода.
    if (speech_reply_pcm && !state.error && (total ? position < total : !SpeechGateway_PcmEnded(speech_reply_pcm)))
        SpeechGateway_ReplyInterrupted(position > BLOCK ? position - BLOCK : 0);
    music_beat = (MusicBeat_t){0};
#ifdef MUSIC_VOICE_ENABLED
    memset(&music_gain, 0, sizeof(music_gain));
#endif
    music_signal_ms = 0;
    state.music_beat_ms = 0;
    state.music_period_ms = 0;
    if (!keep_dialogue && streaming_speech) {
        SpeechGateway_Cancel(streaming_speech);
        streaming_speech = 0;
    }
    if (state.message_status == AUDIO_MESSAGE_PLAYING) {
        state.message_status = AUDIO_MESSAGE_INTERRUPTED;
        state.message_error_reason = AUDIO_MESSAGE_ERROR_NONE;
    }
    ReleaseMusicSource(&music);
    if (!keep_dialogue && (state.mode == AUDIO_SPEECH || music_speech_until) &&
        state.speech_status != SPEECH_STATUS_READY) {
        heap_caps_free(speech_pcm);
        speech_pcm = NULL;
        if (state.speech_status == SPEECH_STATUS_ACTIVE || state.speech_status == SPEECH_STATUS_WAITING)
            state.speech_status = SPEECH_STATUS_INTERRUPTED;
        state.speech_ms = 0;
    }
    if (!keep_dialogue) {
        music_speech_until = 0;
        music_speech_captured = false;
        wake_cue_left = 0;
    }
    if (state.mode == AUDIO_RECORD && stream) {
        bool ok = !state.error && position && Wav_Header(stream, position);
        if (fclose(stream))
            ok = false;
        stream = NULL;
        char final_path[48];
        RecordingPath(final_path, record_number);
        if (ok && rename(record_path, final_path) == 0) {
            last_number = record_number;
            last_recorded_ms = state.recorded_ms;
            last_in_ram = false;
            state.saved = true;
            if (recordings)
                RecordingIndex_Mark(recordings, record_number);
            ArchiveNewest();
            if (tracks && track_count < MAX_TRACKS) {
                strlcpy(tracks[track_count++], final_path, PATH_BYTES);
                TrackCatalogChanged();
            }
            shuffled_tracks = 0;
        }
        else {
            unlink(record_path);
            state.error = true;
        }
    }
    else if (state.mode == AUDIO_RECORD && position) {
        memory_length = position;
        last_in_ram = true;
        state.saved = true;
        last_recorded_ms = state.recorded_ms;
        ArchiveNewest();
    }
    if (stream) {
        fclose(stream);
        stream = NULL;
    }
    heap_caps_free(speech_reply_buffer);
    speech_reply_buffer = NULL;
    SpeechGateway_ClosePcm(speech_reply_pcm);
    speech_reply_pcm = NULL;

    /* Ошибка карты или пустая попытка оставляет длительность предыдущей записи */
    if (state.mode == AUDIO_RECORD)
        state.recorded_ms = last_recorded_ms;

    /* Шлейф собственного звука не вызывает повторную реакцию */
    if (state.mode != AUDIO_QUIET && state.mode != AUDIO_RECORD && state.mode != AUDIO_SPEECH)
        quiet_until = Now() + 350000;
    alarm_left = 0;
    dialogue_purr_requested = false;
    dialogue_purr = (PetVoice_t){0};
    voice = (PetVoice_t){0};
    startup_chime = SOUND_NONE;
    pending_wink = false;
    replay_peak = 0;
    state.mode = AUDIO_QUIET;
    state.voice_level = 0;
    state.music_buffering = false;
    state.archive_playing = false;
    state.personal_playing = false;
    state.speech_playing = false;
    state.speech_reply = false;
    state.speech_output_level = 0;
    replay_samples = NULL;
    position = 0;
}

static void Stop(void)
{
    if (speech_reply_draining) {
        state.speech_reply_failed = speech_reply_draining;
        speech_reply_draining = 0;
    }
    StopOutput(false);
}

/* Резервирует уникальное имя, сохраняет предыдущие записи и чужие файлы */
static bool StartRecord(void)
{
    if (state.card) {
        while (record_number < RECORDING_MAX) {
            ++record_number;
            char final_path[48];
            struct stat info;
            RecordingPath(final_path, record_number);
            if (!stat(final_path, &info))
                continue;
            snprintf(record_path, sizeof(record_path), "/sd/PB%05u.TMP", record_number);
            int fd = open(record_path, O_WRONLY | O_CREAT | O_EXCL, 0666);
            if (fd < 0 && errno == EEXIST)
                continue;
            if (fd < 0)
                return false;
            stream = fdopen(fd, "wb");
            if (!stream) {
                close(fd);
                unlink(record_path);
                return false;
            }
            if (!Wav_Header(stream, 0)) {
                fclose(stream);
                stream = NULL;
                unlink(record_path);
                return false;
            }
            break;
        }
        if (!stream)
            return false;
    }
    else if (!memory)
        return false;

    state.mode = AUDIO_RECORD;
    record_overruns = codec.rx_overruns;
    state.recorded_ms = 0;
    return true;
}

/* Открывает моно PCM16 и проверяет ограничение длительности, если оно задано. */
static FILE *OpenWavReplay(const char *path, uint32_t limit, uint32_t *frames)
{
    FILE *file = fopen(path, "rb");
    if (!file)
        return NULL;
    if (!Wav_Open(file, frames) || (limit && *frames > limit)) {
        fclose(file);
        return NULL;
    }
    return file;
}

/* Проверяет формат до начала выдачи в динамик. */
static bool StartWavReplay(const char *path, uint32_t limit)
{
    stream = OpenWavReplay(path, limit, &total);
    if (!stream)
        return false;
    state.mode = AUDIO_REPLAY;
    return true;
}

/* Метка прослушивания меняется в той же задаче, что и страница истории. */
static void UpdateCachedMessageHeard(const char *id)
{
    if (!message_history_cache || !message_history_cache->ready)
        return;
    for (size_t index = 0; index < message_history_cache->count; ++index) {
        Message_t *message = &message_history_cache->entries[index].message;
        if (!strcmp(message->id, id)) {
            message->heard = true;
            return;
        }
    }
}

/* Вложение открывает только владелец microSD, после команды интерфейса. */
static void StartMessage(const Request_t *request)
{
    if (state.message_status == AUDIO_MESSAGE_PLAYING)
        return;
    state.message_attempt = request->message_attempt;
    state.message_status = AUDIO_MESSAGE_ERROR;
    state.message_error_reason = AUDIO_MESSAGE_ERROR_NONE;
    if (!request->message_audio[0]) {
        MessageArchiveResult_t result = MessageArchive_MarkHeard(message_directory, request->message_id);
        if (result == MESSAGE_ARCHIVE_OK)
            UpdateCachedMessageHeard(request->message_id);
        if (result == MESSAGE_ARCHIVE_OK || result == MESSAGE_ARCHIVE_NOT_FOUND)
            state.message_status = AUDIO_MESSAGE_FINISHED;
        else
            state.message_error_reason = state.card ? AUDIO_MESSAGE_ERROR_READ : AUDIO_MESSAGE_ERROR_CARD;
        return;
    }
    if (!state.ready)
        state.message_error_reason = AUDIO_MESSAGE_ERROR_UNAVAILABLE;
    else if (!state.card)
        state.message_error_reason = AUDIO_MESSAGE_ERROR_CARD;
    else if (!volume)
        state.message_error_reason = AUDIO_MESSAGE_ERROR_VOLUME;
    else if (alarm_left || atomic_load_explicit(&ring_volume, memory_order_relaxed) ||
            (state.mode == AUDIO_EFFECT && sound == SOUND_TIMER))
        state.message_error_reason = AUDIO_MESSAGE_ERROR_SIGNAL;
    if (state.message_error_reason != AUDIO_MESSAGE_ERROR_NONE)
        return;
    if (voice.pcm)
        Stop();
    if (!AudioIdle()) {
        state.message_error_reason = AUDIO_MESSAGE_ERROR_BUSY;
        return;
    }
    char path[sizeof("/sd/PETBOX/MESSAGES/a-.WAV") + 2 * (MESSAGE_ID_BYTES - 1)];
    bool opened = Messages_AudioPath(path, sizeof(path), message_directory, request->message_audio) &&
        StartWavReplay(path, PERSONAL_AUDIO_FRAMES);
    if (!opened && MessageArchive_LegacyAudioPath(path, sizeof(path), message_directory, request->message_audio))
        opened = StartWavReplay(path, PERSONAL_AUDIO_FRAMES);
    if (opened) {
        memcpy(playing_message_id, request->message_id, sizeof(playing_message_id));
        state.message_status = AUDIO_MESSAGE_PLAYING;
        state.error = false;
        cue_left = 0;
    } else
        state.message_error_reason = AUDIO_MESSAGE_ERROR_FILE;
}

/* Проверяет границы кодовых точек и управляющие символы записки. */
static bool PersonalNoteValid(const uint8_t *text, size_t length)
{
    for (size_t index = 0; index < length;) {
        uint8_t first = text[index++];
        if (first < 0x80) {
            if ((first < 0x20 && first != '\n' && first != '\r' && first != '\t') || first == 0x7f)
                return false;
            continue;
        }
        if (first < 0xc2 || first > 0xf4)
            return false;
        unsigned tail = first < 0xe0 ? 1 : first < 0xf0 ? 2 : 3;
        if (length - index < tail)
            return false;
        uint8_t next = text[index];
        if ((first == 0xe0 && next < 0xa0) || (first == 0xed && next >= 0xa0) ||
            (first == 0xf0 && next < 0x90) || (first == 0xf4 && next >= 0x90))
            return false;
        for (unsigned byte = 0; byte < tail; ++byte) {
            if ((text[index++] & 0xc0) != 0x80)
                return false;
        }
    }
    return true;
}

/* Читает ограниченный текст и приводит переносы Windows к одному символу. */
static bool ReadPersonalNote(FILE *file)
{
    size_t length = fread(personal_note, 1, sizeof(personal_note), file);
    if (ferror(file) || !length || length > PERSONAL_NOTE_BYTES ||
        !PersonalNoteValid((const uint8_t *)personal_note, length))
        return false;
    size_t first = length >= 3 && !memcmp(personal_note, "\xef\xbb\xbf", 3) ? 3 : 0;
    size_t used = 0;
    for (size_t index = first; index < length; ++index) {
        char ch = personal_note[index];
        if (ch == '\r' && index + 1 < length && personal_note[index + 1] == '\n')
            ++index;
        personal_note[used++] = ch == '\r' ? '\n' : ch;
    }
    personal_note[used] = '\0';
    return used != 0;
}

/* Кодирует проверенную календарную дату для сравнения без учета времени суток. */
static uint32_t PersonalDay(int year, int month, int day)
{
    if (year < 1 || year > 9999 || day < 1 || day > Board_MonthDays(year, month))
        return 0;
    return (uint32_t)(year * 10000 + month * 100 + day);
}

static uint32_t PersonalClockDay(const struct tm *date)
{
    if (!date || date->tm_year < -1899 || date->tm_year > 8099 || date->tm_mon < 0 || date->tm_mon > 11)
        return 0;
    return PersonalDay(date->tm_year + 1900, date->tm_mon + 1, date->tm_mday);
}

/* Считывает фиксированное поле десятичных цифр. */
static int PersonalDateField(const char *text, size_t count)
{
    int number = 0;
    for (size_t index = 0; index < count; ++index) {
        if (text[index] < '0' || text[index] > '9')
            return -1;
        number = number * 10 + text[index] - '0';
    }
    return number;
}

/* Отсутствие файла снимает ограничение, ошибка сохраняет материалы закрытыми. */
static uint32_t LoadPersonalDate(void)
{
    const char *path = "/sd/PETBOX/NOTE.DATE";
    struct stat status;
    if (stat(path, &status))
        return errno == ENOENT ? 0 : UINT32_MAX;
    if (!S_ISREG(status.st_mode))
        return UINT32_MAX;
    FILE *file = fopen(path, "rb");
    if (!file)
        return UINT32_MAX;

    char text[13]; // Байты даты, CRLF и один контрольный байт после допустимого конца
    size_t size = fread(text, 1, sizeof(text), file);
    bool ok = !ferror(file);
    if (fclose(file))
        ok = false;
    if (!ok || size < 10 || size > 12 || text[4] != '-' || text[7] != '-' ||
        (size == 11 && text[10] != '\n') || (size == 12 && (text[10] != '\r' || text[11] != '\n')))
        return UINT32_MAX;

    uint32_t day = PersonalDay(PersonalDateField(text, 4), PersonalDateField(text + 5, 2),
        PersonalDateField(text + 8, 2));
    return day ? day : UINT32_MAX;
}

static bool PersonalAvailableOn(uint32_t day)
{
    uint32_t opening = atomic_load_explicit(&personal_open_day, memory_order_acquire);
    return opening != UINT32_MAX && day >= opening;
}

static bool PersonalAvailableNow(void)
{
    return PersonalAvailableOn(atomic_load_explicit(&personal_clock_day, memory_order_acquire));
}

/* Единственный владелец карты проверяет дату, записку и фрагмент при монтировании. */
static void LoadPersonalMedia(void)
{
    atomic_store_explicit(&personal_open_day, LoadPersonalDate(), memory_order_release);
    FILE *file = fopen("/sd/PETBOX/NOTE.TXT", "rb");
    if (file) {
        bool ready = ReadPersonalNote(file);
        fclose(file);
        atomic_store_explicit(&personal_note_ready, ready, memory_order_release);
    }
    uint32_t frames;
    file = OpenWavReplay(personal_audio_path, PERSONAL_AUDIO_FRAMES, &frames);
    state.personal_audio = file != NULL;
    if (file)
        fclose(file);
}

/* Запускает фрагмент только на свободном тракте или останавливает его. */
static void TogglePersonalAudio(void)
{
    if (state.personal_playing) {
        Stop();
        return;
    }
    if (!state.personal_audio || !PersonalAvailableNow() || !AudioIdle() || cue_left || alarm_left)
        return;
    state.personal_playing = StartWavReplay(personal_audio_path, PERSONAL_AUDIO_FRAMES);
    state.error = !state.personal_playing;
    if (!state.personal_playing)
        state.personal_audio = false;
}

/* Читает первый действительный адрес из ограниченного начала файла. */
static bool ReadMediaUrl(FILE *file, char *url, size_t capacity)
{
    char line[RADIO_URL_BYTES + 4];
    unsigned length = 0;
    for (unsigned scanned = 0; scanned < PLAYLIST_SCAN_BYTES; ++scanned) {
        int next = fgetc(file);
        if (next != '\n' && next != EOF) {
            if (length < sizeof(line))
                line[length++] = (char)next;
            continue;
        }
        if (length < sizeof(line) && !memchr(line, '\0', length)) {
            unsigned start = 0;
            if (length >= 3 && !memcmp(line, "\xef\xbb\xbf", 3))
                start = 3;
            while (start < length && (line[start] == ' ' || line[start] == '\t'))
                ++start;
            while (length > start && (line[length - 1] == ' ' ||
                line[length - 1] == '\t' || line[length - 1] == '\r'))
                --length;
            line[length] = 0;
            if (!ferror(file) && length - start < capacity && RadioStream_ValidUrl(line + start)) {
                memcpy(url, line + start, length - start + 1);
                return true;
            }
        }
        if (next == EOF)
            break;
        length = 0;
    }
    return false;
}

static void StartStation(FILE *playlist)
{
    char url[RADIO_URL_BYTES];
    bool valid = ReadMediaUrl(playlist, url, sizeof(url));
    fclose(playlist);
    stream = NULL;
    music.radio = valid && RadioPlayback_Start(&station, url, NULL, true, RADIO_SETUP_TIMEOUT_MS);
}

/* Название сохраняет целую строку UTF-8 по границе буфера. */
static void CopyTitle(char title[AUDIO_TRACK_TITLE_BYTES], const char *text, size_t length)
{
    if (length >= AUDIO_TRACK_TITLE_BYTES)
        length = AUDIO_TRACK_TITLE_BYTES - 1;
    while (length && ((unsigned char)text[length] & 0xc0) == 0x80)
        --length;
    memcpy(title, text, length);
    title[length] = 0;
}

/* Необязательные теги читаются до передачи файла декодеру. */
static void StartMp3Track(void)
{
    Id3Info_t info;
    bool tagged = Id3_Read(stream, &info);
    if (fseek(stream, 0, SEEK_SET) != 0)
        return;
    music.mp3 = Mp3Source_Open(stream);
    if (!music.mp3 || !tagged)
        return;
    const char *name = info.title[0] ? info.title : state.title;
    if (info.artist[0]) {
        char caption[sizeof(info.artist) + AUDIO_TRACK_TITLE_BYTES + 2];
        snprintf(caption, sizeof(caption), "%s - %s", info.artist, name);
        CopyTitle(state.title, caption, strlen(caption));
    } else {
        CopyTitle(state.title, name, strlen(name));
    }
}

/* Локальные композиции и сетевая станция поступают в общий PCM-тракт. */
static bool StartTrack(const char *path)
{
    stream = fopen(path, "rb");
    if (!stream)
        return false;
    if (HasSuffix(path, ".m3u")) {
        StartStation(stream);
    } else if (HasSuffix(path, ".mp3")) {
        StartMp3Track();
    } else {
        music.wav = WavSource_Open(stream);
    }
    if (!music.radio && !music.mp3 && !music.wav) {
        Stop();
        return false;
    }
    state.mode = AUDIO_MUSIC;
    return true;
}

static bool StartReplay(unsigned number)
{
    if (number) {
        char path[48];
        RecordingPath(path, number);
        return StartWavReplay(path, 0);
    }
    if (!last_in_ram || !memory_length)
        return false;
    total = memory_length;
    replay_samples = memory;
    state.mode = AUDIO_REPLAY;
    return true;
}

/* Музыка и таймер сохраняют свои синтезируемые сигналы */
static void StartTone(Sound_t effect)
{
    sound = effect;
    total = effect == SOUND_MELODY ? RATE * 8 : RATE * 2;
    state.mode = effect == SOUND_MELODY ? AUDIO_MUSIC : AUDIO_EFFECT;
}

/* Реакция занимает динамик только при свободном тракте */
static void StartPet(Sound_t effect, bool held)
{
    if (!atomic_load(&welcome_voice_busy) && PetVoice_Start(&voice, effect, held, 94 + esp_random() % 7)) {
        sound = effect;
        state.mode = AUDIO_EFFECT;
        pet_allowed_us = Now() + PET_GAP_US;
#ifdef PETBOX_AUDIO_DIAG
        ESP_LOGI("petvoice", "effect=%u held=%u", (unsigned)effect, (unsigned)held);
#endif
    }
}

/* Между блоками действует только последнее состояние жеста */
static void ApplyPetState(void)
{
    bool on_face = atomic_load_explicit(&pet_on_face, memory_order_relaxed);
    int configured = atomic_load_explicit(&pet_state, memory_order_relaxed);
    /* Во время стартового клипа выключение звуков действует между блоками независимо от страницы. */
    if (startup_chime) {
        if (!volume || atomic_load_explicit(&ring_volume, memory_order_relaxed) ||
            !atomic_load_explicit(&startup_active, memory_order_relaxed))
            Stop();
        else if (configured == PET_MUTED)
            PetVoice_End(&voice, true);
    }
    int desired = on_face ? configured : PET_MUTED;
    if (desired != observed_pet_state) {
        observed_pet_state = desired;
        pending_held = SOUND_NONE;
        if (voice.pcm) {
            /* Смех быстро сменяет ранние реакции лица и мурлыканье */
            bool laugh_priority = desired == SOUND_GIGGLE &&
                (sound == SOUND_CURIOSITY || sound == SOUND_SURPRISE || sound == SOUND_WINK || sound == SOUND_PURR);
            if (voice.loop || desired == PET_MUTED || laugh_priority)
                PetVoice_End(&voice, !on_face || laugh_priority || (sound == SOUND_GIGGLE && desired != SOUND_NONE));
        }
        if (desired > SOUND_NONE && (state.mode == AUDIO_QUIET || voice.pcm || atomic_load(&welcome_voice_busy)))
            pending_held = desired;
    }
    /* Сохраняется текущая реакция пальца, пока звучит реплика знакомства. */
    if (pending_held != SOUND_NONE && atomic_load(&welcome_voice_busy))
        return;
    if (pending_held != SOUND_NONE && state.mode == AUDIO_QUIET) {
        StartPet(pending_held, true);
        pending_held = SOUND_NONE;
    }
    else if (pending_held != SOUND_NONE && !voice.pcm)
        pending_held = SOUND_NONE;
}

/* Активное оповещение, запись и прослушка имеют приоритет */
static bool PlaybackBlocked(void)
{
    return state.mode == AUDIO_RECORD || state.mode == AUDIO_REPLAY || state.mode == AUDIO_SPEECH ||
        (state.mode == AUDIO_EFFECT && sound == SOUND_TIMER) ||
        atomic_load_explicit(&ring_volume, memory_order_relaxed);
}

/* Быстрые переключения оставляют только последний образец после короткого затухания. */
static void ApplyPetPreview(void)
{
    Sound_t requested = atomic_exchange(&pet_preview_request, SOUND_NONE);
    if (requested != SOUND_NONE)
        pending_pet_preview = requested;
    if (pending_pet_preview == SOUND_NONE)
        return;
    if (!atomic_load(&pet_on_face) || atomic_load(&pet_state) == PET_MUTED || !volume ||
        PlaybackBlocked() || atomic_load(&welcome_voice_busy) || ActionVoiceBusy() ||
        music_start_pending || (state.mode != AUDIO_QUIET && !voice.pcm)) {
        pending_pet_preview = SOUND_NONE;
        return;
    }
    pending_wink = false;
    if (voice.pcm) {
        PetVoice_End(&voice, true);
        return;
    }
    StartPet(pending_pet_preview, false);
    pending_pet_preview = SOUND_NONE;
}

/* После тихого захвата динамик остаётся свободным для ответа. */
static bool WaitingQuietReply(void)
{
    return state.speech_status == SPEECH_STATUS_SENDING && !music_speech_captured &&
        atomic_load_explicit(&speech_resolved, memory_order_acquire) != state.speech_request;
}

static void RequestPet(Sound_t effect, int64_t queued_us)
{
    int64_t now = Now();
    if (!atomic_load_explicit(&pet_on_face, memory_order_relaxed) ||
        atomic_load_explicit(&pet_state, memory_order_relaxed) == PET_MUTED ||
        now - queued_us > PET_EVENT_MAX_US)
        return;

    if (effect == SOUND_WINK) {
        if (PlaybackBlocked())
            return;

        /* Тычок в глаз получает следующий блок после короткого затухания. */
        if (voice.pcm && sound != SOUND_WINK) {
            PetVoice_End(&voice, true);
            pending_wink = true;
            return;
        }
    }
    else if (now < pet_allowed_us)
        return;

    if (state.mode == AUDIO_QUIET) {
        state.error = false;
        StartPet(effect, false);
    }
}

/* Касание открывает одну ограниченную сессию в тихом тракте. */
static void StartSpeech(bool wake, bool announce, bool personal, bool duck_music)
{
    if (state.speech_playing || state.speech_reply)
        Stop();
    if (state.mode == AUDIO_SPEECH || music_speech_until)
        return;
    state.speech_ms = 0;
    if (!AudioIdle() && !duck_music) {
        state.speech_status = SPEECH_STATUS_BUSY;
        return;
    }
    if (!speech_pcm)
        speech_pcm = heap_caps_malloc(SPEECH_SESSION_BLOCKS * BLOCK * sizeof(*speech_pcm), MALLOC_CAP_SPIRAM);
    if (!speech_pcm) {
        state.speech_status = SPEECH_STATUS_ERROR;
        return;
    }
    SpeechSegment_Reset(&speech, wake);
    wake_stream_candidate = 0;
    state.speech_stream_request = 0;
    speech_from_wake = wake;
    speech_personal = personal;
    music_speech_captured = false;
    speech_background = acoustics.background;
    speech_after_us = Now() + (wake ? 0 : 120000);
    if (speech_after_us < quiet_until)
        speech_after_us = quiet_until;
    speech_overruns = codec.rx_overruns;
    cue_left = 0;
    wake_cue_left = announce ? WAKE_CUE_FRAMES : 0;
    state.error = false;
    state.speech_status = SPEECH_STATUS_WAITING;
    if (duck_music) {
        int64_t after = Now() + WAKE_CUE_TAIL_US;
        if (speech_after_us < after)
            speech_after_us = after;
        state.music_command_request = 0;
        speech.active_limit = RATE * 6 / BLOCK;
        music_speech_until = Now() + MUSIC_DIALOGUE_WAIT_US + WAKE_CUE_TAIL_US +
            (announce ? WAKE_CUE_FRAMES * INT64_C(1000000) / RATE : 0);
    } else
        state.mode = AUDIO_SPEECH;
}

/* Выход со страницы освобождает временную фразу. */
static void CancelSpeech(void)
{
    if (state.mode == AUDIO_SPEECH || streaming_speech || state.speech_sent)
        ESP_LOGI("dialogue", "Capture cancel request=%lu status=%u ms=%u stream=%lu",
            (unsigned long)state.speech_request, (unsigned)state.speech_status, state.speech_ms, (unsigned long)streaming_speech);
    atomic_store_explicit(&reply_barged, false, memory_order_release);
    if (state.speech_sent && !state.speech_reply)
        SpeechGateway_Cancel(state.speech_request);
    if (state.mode == AUDIO_SPEECH || state.speech_playing || state.speech_reply || speech_reply_draining)
        Stop();
    if (music_speech_until) {
        music_speech_until = 0;
        wake_cue_left = 0;
        streaming_speech = 0;
    }
    music_speech_captured = false;
    heap_caps_free(speech_pcm);
    speech_pcm = NULL;
    state.speech_status = SPEECH_STATUS_IDLE;
    state.speech_ms = 0;
}

static void DialogueEndCue(void)
{
    if (!volume || state.mode == AUDIO_RECORD || state.mode == AUDIO_SPEECH)
        return;
    cue_sound = SOUND_DIALOGUE_END;
    cue_volume = volume;
    cue_left = END_CUE_FRAMES;
}

/* Ручная отправка передает буфер работнику только после приема его запроса. */
static void SendSpeech(uint32_t request, SpeechMessageKind_t kind)
{
    state.speech_request = request;
    state.speech_sent = false;
    if (!state.speech_gateway || state.speech_status != SPEECH_STATUS_READY ||
        state.speech_playing || !speech_pcm)
        return;
    state.speech_sent = SpeechGateway_Start(speech_url, speech_ca, speech_key, request, speech_pcm,
        speech.begin * BLOCK, (speech.end - speech.begin) * BLOCK, kind, speech_entry_reason);
    if (state.speech_sent) {
        speech_pcm = NULL;
        state.speech_status = SPEECH_STATUS_SENDING;
    }
}

/* Идентификатор создается при явной постановке сообщения в исходящие. */
static bool PrepareMessage(MessageWireEnvelope_t *draft)
{
    if (!state.card || !MessageService_CopyPair(draft->message.sender_id, draft->recipient_id))
        return false;
    uint8_t random[16]; // Случайные байты идентификатора по позиции
    static const char hex[] = "0123456789abcdef";
    esp_fill_random(random, sizeof(random));
    for (unsigned index = 0; index < sizeof(random); ++index) {
        draft->message.id[index * 2] = hex[random[index] >> 4];
        draft->message.id[index * 2 + 1] = hex[random[index] & 15];
    }
    time_t utc;
    uint32_t serial;
    if (NetworkClock_Now(&utc, &serial))
        draft->message.created_at = utc;
    return true;
}

static void SaveMessageEvent(const Request_t *request)
{
    MessageWireEnvelope_t entry = { .message.type = SPEECH_MESSAGE_WISH };
    const char *text = Messages_EventText(request->value);
    state.message_event_serial = request->message_attempt;
    state.message_event_saved = false;
    if (!text || !PrepareMessage(&entry))
        return;
    strlcpy(entry.message.text, text, sizeof(entry.message.text));
    MessageArchiveResult_t result = MessageOutbox_SaveText(message_outbox_directory, &entry);
    state.message_event_saved = result == MESSAGE_ARCHIVE_OK || result == MESSAGE_ARCHIVE_DUPLICATE;
    if (state.message_event_saved)
        message_outgoing_empty = false;
}

static void SaveMessageDraft(const Request_t *request)
{
    MessageWireEnvelope_t draft = { .message.type = request->speech_kind };
    if (!speech_pcm || state.speech_status != SPEECH_STATUS_READY || !AudioIdle() || !PrepareMessage(&draft))
        return;
    memcpy(draft.reply_to, request->message_id, sizeof(draft.reply_to));
    unsigned samples = (speech.end - speech.begin) * BLOCK;
    size_t bytes = WAV_HEADER_BYTES + (size_t)samples * sizeof(*speech_pcm);
    uint8_t *wav = heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!wav) {
        state.error = true;
        return;
    }
    MessageArchiveResult_t result = MessageOutbox_Save(message_outbox_directory, &draft,
        speech_pcm + speech.begin * BLOCK, samples, wav, bytes);
    heap_caps_free(wav);
    state.error = result != MESSAGE_ARCHIVE_OK && result != MESSAGE_ARCHIVE_DUPLICATE;
    if (!state.error) {
        message_outgoing_empty = false;
        memcpy(last_draft_id, draft.message.id, sizeof(last_draft_id));
        heap_caps_free(speech_pcm);
        speech_pcm = NULL;
        state.speech_status = SPEECH_STATUS_DRAFT_SAVED;
    }
}

/* Ошибка возвращает фразу той же сессии, отмененная фраза освобождается. */
static void ReturnSpeech(void)
{
    SpeechGatewayClip_t clip;
    if (!SpeechGateway_TakeClip(&clip))
        return;
    if (!speech_pcm && state.speech_status == SPEECH_STATUS_SENDING &&
        state.speech_sent && state.speech_request == clip.request) {
        speech_pcm = clip.allocation;
        state.speech_status = SPEECH_STATUS_READY;
    }
    else
        heap_caps_free(clip.allocation);
}

static void ToggleMusic(void);
static void StopMusic(void);
static void PublishAudio(void);
static void NavigateMusic(bool previous);

/* После ответа и ручного выхода сохраняется позиция временно остановленного трека. */
static void ResumeDialogueMusic(void)
{
    if (!dialogue_paused_music || OtaUpdate_Busy() || state.mode != AUDIO_QUIET || speech_reply_draining ||
        atomic_load_explicit(&ring_volume, memory_order_relaxed) || alarm_left)
        return;
    dialogue_paused_music = false;
    if (state.music_paused)
        ToggleMusic();
}

/* Отправленная команда сохраняет приоритет перед восстановлением прерванного потока. */
static bool HostedRecoveryVoicePending(void)
{
    return hosted_recovery.pending && state.music_command_request && Now() < hosted_recovery.voice_until;
}

/* Аудиозадача забирает поток WAV только для текущей отправленной фразы. */
static void PlayGatewayReply(void)
{
    SpeechGatewayReply_t reply;
    if (!SpeechGateway_TakeReply(&reply))
        return;
    if (reply.music_only) {
        // Пока принятая фраза звучит, музыкальный источник сохраняет позицию и режим.
        if (reply.request == state.music_command_request && (state.mode == AUDIO_MUSIC || HostedRecoveryVoicePending()) &&
            !ActionVoiceBusy() && !music_speech_until && reply.stream && reply.samples) {
            if (!volume || atomic_load_explicit(&pet_state, memory_order_relaxed) == PET_MUTED)
                state.music_reply_completed = reply.request;
            else if (!alarm_left && !atomic_load_explicit(&ring_volume, memory_order_relaxed)) {
                music_action_reply = reply;
                return;
            } else
                state.music_reply_failed = reply.request;
        } else
            state.music_reply_failed = reply.request;
    } else if (state.speech_status == SPEECH_STATUS_SENDING && state.speech_sent &&
        state.speech_request == reply.request) {
        state.speech_status = SPEECH_STATUS_ANSWER;
        bool audible = volume && !alarm_left && !atomic_load_explicit(&ring_volume, memory_order_relaxed) &&
            atomic_load_explicit(&pet_state, memory_order_relaxed) != PET_MUTED &&
            !atomic_load_explicit(&speech_cancel, memory_order_relaxed);
        // Молчаливая команда плеера сохраняет воспроизведение. Только голосовой ответ занимает динамик.
        if (audible && state.mode == AUDIO_MUSIC) {
            ToggleMusic();
            dialogue_paused_music = state.music_paused;
        }
        if (audible && AudioIdle()) {
            stream = reply.stream;
            speech_reply_buffer = reply.allocation;
            speech_reply_pcm = reply.pcm;
            speech_reply_request = reply.request;
            total = reply.samples;
            sound = SOUND_NONE;
            cue_left = 0;
            state.error = false;
            state.speech_reply = true;
            state.mode = AUDIO_EFFECT;
            return;
        }
        if ((!volume || atomic_load_explicit(&pet_state, memory_order_relaxed) == PET_MUTED) &&
            !atomic_load_explicit(&speech_cancel, memory_order_relaxed))
            state.speech_reply_completed = reply.request;
        else
            state.speech_reply_failed = reply.request;
    }
    if (reply.stream)
        fclose(reply.stream);
    heap_caps_free(reply.allocation);
    SpeechGateway_ClosePcm(reply.pcm);
}

/* Прослушивание ограничено границами выделенной фразы. */
static void ReplaySpeech(void)
{
    if (state.speech_playing) {
        Stop();
        return;
    }
    if (!AudioIdle() || !speech_pcm || state.speech_status != SPEECH_STATUS_READY)
        return;
    replay_samples = speech_pcm + speech.begin * BLOCK;
    total = (speech.end - speech.begin) * BLOCK;
    state.error = false;
    state.speech_playing = true;
    state.mode = AUDIO_REPLAY;
}

/* Короткие ответы владельца используют свободный тракт диктофона. */
static void StartSpeechReply(SpeechStatus_t status)
{
    const char *path;
    switch (status) {
    case SPEECH_STATUS_APPLIED: path = "/sd/VOICE/OK.WAV"; break;
    case SPEECH_STATUS_UNKNOWN: path = "/sd/VOICE/REPEAT.WAV"; break;
    case SPEECH_STATUS_GATEWAY_ERROR: path = "/sd/VOICE/OFFLINE.WAV"; break;
    default: return;
    }
    if (!state.card || !volume || !AudioIdle() ||
        atomic_load_explicit(&pet_state, memory_order_relaxed) == PET_MUTED)
        return;
    FILE *reply = fopen(path, "rb");
    uint32_t samples;
    if (!reply)
        return;
    if (!Wav_Open(reply, &samples) || samples > RATE * 3u) {
        fclose(reply);
        return;
    }
    stream = reply;
    total = samples;
    sound = SOUND_NONE;
    cue_left = 0;
    state.error = false;
    state.speech_reply = true;
    state.mode = AUDIO_EFFECT;
}

static void CopyTrackTitle(unsigned index, char title[AUDIO_TRACK_TITLE_BYTES]);

/* Короткоживущий сетевой адрес повторно открывается только в пределах срока выбора. */
static bool HostedSelectionFresh(void)
{
    int64_t limit = HOSTED_SELECTION_MAX_US;
    if (hosted_selection.prepared)
        limit = (int64_t)hosted_selection.prepared_ttl_s * 1000000 - 2000000;
    return hosted_selection.url[0] && Now() - hosted_selection.received_us <= limit;
}

/* Название Яндекса остается доступным после истечения адреса потока. */
static bool HostedSelectionKnown(void)
{
    return hosted_selection.origin == state.music_origin &&
        hosted_selection.revision;
}

/* Смена сервиса сохраняет метаданные без старого адреса воспроизведения. */
static void RememberHostedTrack(const HostedMusicSelection_t *command)
{
    MusicOrigin_t origin = command->origin; // Сервис принятого выбора
    if (command->revision < last_track[origin].revision)
        return;
    strlcpy(last_track[origin].title, command->title, sizeof(last_track[origin].title));
    last_track[origin].revision = command->revision;
    last_track[origin].cover_revision = command->cover_revision;
    last_track[origin].duration_s = command->duration_s;
    last_track[origin].playlist = command->playlist;
}

/* Кнопка пуска получает новый адрес по сохранённому выбору сервиса. */
static void RestoreHostedTrack(MusicOrigin_t origin)
{
    if (!last_track[origin].revision)
        return;
    hosted_selection = (HostedMusicSelection_t){ .origin = origin,
        .revision = last_track[origin].revision, .cover_revision = last_track[origin].cover_revision,
        .duration_s = last_track[origin].duration_s, .playlist = last_track[origin].playlist, .remembered = true };
    strlcpy(hosted_selection.title, last_track[origin].title, sizeof(hosted_selection.title));
}

/* Новая явная команда или штатный конец начинают новый проход списка. */
static void SetMusicDirection(int direction)
{
    music_direction = direction;
    failed_music_tracks = 0;
    music_error_until = 0;
    state.music_track_error = false;
}

/* Отказ до первого блока музыки завершает голосовой запрос с ответом. */
static void VoiceMusicFailed(void)
{
    if (voice_music_starting) {
        voice_music_starting = false;
        SpeakAction(ACTION_VOICE_MUSIC_FAILED);
    }
}

/* Снимок сохраняет название проблемного трека до следующего перехода. */
static void MusicTrackFailed(void)
{
    ++failed_music_tracks;
    music_error_until = Now() + MUSIC_ERROR_US;
    state.music_track_error = true;
    VoiceMusicFailed();
}

/* Сетевой поток восстанавливается по позиции декодера, а не по старому адресу CDN. */
static uint32_t HostedCursor(uint32_t frames)
{
    uint64_t cursor = hosted_selection.position_s + (uint64_t)frames / RATE;
    if (hosted_selection.duration_s && cursor >= hosted_selection.duration_s)
        cursor = hosted_selection.duration_s - 1;
    return cursor > UINT32_MAX ? UINT32_MAX : (uint32_t)cursor;
}

static void HostedRecoveryFailed(void)
{
    hosted_recovery.pending = false;
    hosted_recovery.inflight = false;
    hosted_recovery.held = true;
    hosted_resume_pending = false;
    state.music_buffering = false;
    state.error = true;
    state.music_track_error = true;
    music_error_until = Now() + MUSIC_ERROR_US;
    VoiceMusicFailed();
    ESP_LOGW("music", "Recovery stopped: position=%u attempts=%u", hosted_recovery.cursor, hosted_recovery.attempts);
}

/* Сетевой запрос не занимает декодер и ожидает восстановления Wi-Fi в ограниченном окне. */
static void ScheduleHostedRecovery(int64_t delay)
{
    if (hosted_recovery.attempts >= HOSTED_RECOVERY_MAX_ATTEMPTS || !hosted_selection.seekable || Now() >= hosted_recovery.deadline) {
        HostedRecoveryFailed();
        return;
    }
    // После общего сетевого обрыва повторные обращения получают возрастающую паузу.
    int64_t backoff = hosted_recovery.attempts * INT64_C(1500000);
    if (backoff > delay)
        delay = backoff;
    hosted_recovery.retry_at = Now() + delay;
    hosted_recovery.inflight = false;
    hosted_recovery.pending = hosted_resume_pending = true;
    hosted_recovery.held = true;
    state.music_buffering = true;
    state.error = state.music_track_error = false;
    music_error_until = 0;
}

/* Ограниченное восстановление между устойчивыми отрезками звука сохраняет текущий трек. */
static void BeginHostedRecovery(uint32_t cursor, bool manual_refresh)
{
    hosted_recovery.cursor = cursor;
    if (manual_refresh) {
        hosted_recovery.attempts = 0;
        hosted_recovery.manual_refresh = true;
    }
    if (!hosted_recovery.attempts)
        hosted_recovery.deadline = Now() + HOSTED_RECOVERY_WINDOW_US;
    ScheduleHostedRecovery(500000);
}

/* Команда отправляется только после освобождения старого декодера и появления сети. */
static void PollHostedRecovery(void)
{
    if (!hosted_recovery.pending)
        return;
    if (Now() >= hosted_recovery.deadline) {
        HostedRecoveryFailed();
        return;
    }
    if (hosted_recovery.inflight || Now() < hosted_recovery.retry_at || HostedMusic_Status() == HOSTED_MUSIC_PENDING)
        return;
    NetworkStatus_t network;
    Network_Status(&network);
    if (network.phase != NETWORK_ONLINE)
        return;
    if (hosted_recovery.navigation) {
        NavigateMusic(hosted_recovery.navigation < 0);
        if (hosted_recovery.inflight || !hosted_recovery.pending)
            return;
    }
    ++hosted_recovery.attempts;
    hosted_recovery.inflight = HostedMusic_Seek(hosted_recovery.cursor);
    if (!hosted_recovery.inflight) {
        ScheduleHostedRecovery(1000000);
        return;
    }
    ESP_LOGI("music", "Recovery requested: source=%u position=%u attempt=%u",
        state.music_origin, hosted_recovery.cursor, hosted_recovery.attempts);
}

/* Выбранный сервис использует тот же декодер потока, что и интернет-радио. */
static void StartHostedSelection(void)
{
    if (!HostedSelectionFresh()) {
        hosted_resume_pending = hosted_selection.url[0] || HostedSelectionKnown() ?
            HostedMusic_Step(0) : HostedMusic_PlayIndex(1, 0);
        return;
    }
#ifdef PETBOX_AUDIO_DIAG
    music_latency_pcm_logged = false;
    music_latency_write_logged = false;
    const char *provider = state.music_origin == MUSIC_ORIGIN_VK ? "vk" : "yandex";
    ESP_LOGI("music_latency", "t_us=%lld event=audio_track_start provider=%s", (long long)Now(), provider);
#endif
    state.error = !RadioPlayback_Start(&station, hosted_selection.url, hosted_selection.ca_pem, false, HOSTED_AUDIO_SETUP_TIMEOUT_MS);
    if (state.error) {
        if (hosted_recovery.attempts)
            ScheduleHostedRecovery(1000000);
        else
            MusicTrackFailed();
        return;
    }
    music.radio = true;
    state.mode = AUDIO_MUSIC;
}

/* Начало выбранной композиции используется для команды и автоматического перехода. */
static void StartSelectedMusic(void)
{
    CopyTrackTitle(selected, state.title);
    state.error = false;
    if (selected)
        state.error = !StartTrack(tracks[selected - 1]);
    else
        StartTone(SOUND_MELODY);
    if (state.error)
        MusicTrackFailed();
    else if (!music.radio && state.music_shuffle)
        shuffled_tracks |= UINT64_C(1) << selected;
}

#ifdef MUSIC_VOICE_ENABLED
/* Остановка захвата освобождает очищенную фразу и опору эхоподавления. */
static void ResetMusicListener(void)
{
    memset(&music_gain, 0, sizeof(music_gain));
    heap_caps_free(music_phrase);
    music_phrase = NULL;
    if (music_listener) {
        Codec_EchoEnable(&codec, false);
        SpeechInterrupt_Reset();
        WakeWord_Reset();
        music_listener = music_aligned = false;
        music_wake_listening = false;
    }
}

/* Ручная смена состояния делает результат предыдущей реплики неактуальным. */
static void CancelMusicVoice(void)
{
    CancelMusicReply();
    if (state.music_command_request)
        SpeechGateway_Cancel(state.music_command_request);
    state.music_command_request = 0;
    ResetMusicListener();
}
#endif

/* Пауза освобождает аудиотракт, файл и позиция остаются у аудиозадачи */
static void ToggleMusic(void)
{
    dialogue_paused_music = false;
#ifdef MUSIC_VOICE_ENABLED
    CancelMusicVoice();
#endif
    if (hosted_recovery.pending) {
        // Пауза отменяет автоматический пуск, курсор сохраняется для следующего возобновления.
        hosted_recovery.pending = hosted_recovery.inflight = false;
        hosted_recovery.navigation = 0;
        hosted_recovery.voice_until = 0;
        hosted_resume_pending = false;
        state.music_buffering = false;
        state.music_paused = true;
        return;
    }
    if (state.mode == AUDIO_MUSIC) {
        if (music.radio)
            RadioPlayback_Pause(&station, Now());
        paused_music = (MusicPause_t){ .stream = stream, .source = music, .position = position, .total = total,
            .active = true };
        stream = NULL;
        music = (MusicSource_t){0};
        Stop();
        state.music_paused = true;
        return;
    }

    if (state.personal_playing && !atomic_load_explicit(&ring_volume, memory_order_relaxed))
        Stop();
    if (PlaybackBlocked() || hosted_resume_pending)
        return;

    bool was_paused = state.music_paused;
    Stop();
    pending_held = SOUND_NONE;
    state.error = false;
    state.music_paused = false;
    if (hosted_recovery.held && state.music_origin != MUSIC_ORIGIN_LOCAL) {
        if (!hosted_selection.seekable) {
            StopMusic();
            hosted_resume_pending = HostedMusic_Step(0);
            return;
        }
        BeginHostedRecovery(hosted_recovery.cursor, true);
        return;
    }
    if (paused_music.active) {
        if (paused_music.source.radio && state.music_origin != MUSIC_ORIGIN_LOCAL && hosted_selection.seekable &&
            (!HostedSelectionFresh() || Now() - station.paused_at_us >= 15000000)) {
            uint32_t cursor = HostedCursor(paused_music.position);
            StopMusic();
            BeginHostedRecovery(cursor, true);
            return;
        }
        stream = paused_music.stream;
        music = paused_music.source;
        if (music.radio)
            RadioPlayback_Resume(&station, Now());
        position = paused_music.position;
        total = paused_music.total;
        sound = SOUND_MELODY;
        state.mode = AUDIO_MUSIC;
        paused_music = (MusicPause_t){0};
    }
    else if (state.music_origin != MUSIC_ORIGIN_LOCAL) {
        if (was_paused && hosted_selection.seekable && !HostedSelectionFresh())
            BeginHostedRecovery(hosted_selection.position_s, true);
        else
            StartHostedSelection();
    }
    else
        StartSelectedMusic();
}

/* Стоп и смена композиции сбрасывают только источник музыки */
static void StopMusic(void)
{
    dialogue_paused_music = false;
#ifdef MUSIC_VOICE_ENABLED
    CancelMusicVoice();
#endif
    if (state.mode == AUDIO_MUSIC)
        Stop();
    ReleaseMusicSource(&paused_music.source);
    if (paused_music.stream)
        fclose(paused_music.stream);
    paused_music = (MusicPause_t){0};
    hosted_resume_pending = false;
    if (hosted_recovery.held)
        state.music_buffering = false;
    memset(&hosted_recovery, 0, sizeof(hosted_recovery));
    state.music_paused = false;
    if (state.mode == AUDIO_QUIET)
        state.error = false;
}

/* Выбор источника сбрасывает позицию прежнего трека и оставляет новое воспроизведение на усмотрение владельца. */
static void SelectMusicOrigin(MusicOrigin_t origin)
{
    if ((unsigned)origin >= MUSIC_ORIGIN_COUNT || state.music_origin == origin)
        return;
    StopMusic();
    SetMusicDirection(1);
    state.music_origin = origin;
    HostedMusic_SetOrigin(origin);
    if (origin != hosted_selection.origin) {
        hosted_selection = (HostedMusicSelection_t){0};
        if (origin != MUSIC_ORIGIN_LOCAL)
            RestoreHostedTrack(origin);
    }
    if (origin == MUSIC_ORIGIN_LOCAL)
        CopyTrackTitle(selected, state.title);
    else
        strlcpy(state.title, hosted_selection.title, sizeof(state.title));
}

/* Сетевой выбор ждёт освобождения тракта и открывает выбранный веб-плеером трек. */
static void PollHostedMusic(void)
{
    HostedMusicStatus_t status = HostedMusic_Status();
    if (hosted_resume_pending && (status == HOSTED_MUSIC_FAILED || status == HOSTED_MUSIC_TRACK_UNAVAILABLE ||
        status == HOSTED_MUSIC_QUEUE_END)) {
        if (hosted_recovery.pending) {
            if (status != HOSTED_MUSIC_FAILED)
                HostedRecoveryFailed();
            else if (hosted_recovery.inflight)
                ScheduleHostedRecovery(1000000);
        }
        else {
            hosted_resume_pending = false;
            VoiceMusicFailed();
        }
    }
    // Подтверждённое отключение очищает выбор соответствующего сервиса.
    for (MusicOrigin_t origin = MUSIC_ORIGIN_YANDEX; origin < MUSIC_ORIGIN_COUNT; ++origin) {
        bool connected;
        if (last_track[origin].revision && HostedMusic_Account(origin, &connected) && !connected) {
            memset(&last_track[origin], 0, sizeof(last_track[origin]));
            if (state.music_origin == origin && state.mode != AUDIO_MUSIC && !state.music_paused) {
                hosted_selection = (HostedMusicSelection_t){0};
                memset(&hosted_recovery, 0, sizeof(hosted_recovery));
                hosted_resume_pending = false;
            }
        }
    }
    HostedMusicSelection_t command;
    if ((!AudioIdle() && state.mode != AUDIO_MUSIC) || !HostedMusic_Take(&command) ||
        (!command.remembered && Now() - command.received_us > HOSTED_SELECTION_MAX_US))
        return;
    if (command.failed) {
        if (state.music_origin == command.origin) {
            if (hosted_recovery.held) {
                if (hosted_recovery.inflight)
                    ScheduleHostedRecovery(1000000);
                return;
            }
            StopMusic();
            hosted_selection = command;
            strlcpy(state.title, command.title, sizeof(state.title));
            MusicTrackFailed();
        }
        return;
    }
    RememberHostedTrack(&command);
    if (command.prepared) {
        // Новый адрес прежней композиции доступен кнопке пуска, но не занимает звуковой тракт.
        if (state.music_origin == command.origin && state.mode == AUDIO_QUIET && !state.music_paused &&
            !hosted_resume_pending && !hosted_recovery.held && !ActionVoiceBusy() &&
            command.revision >= hosted_selection.revision) {
            hosted_selection = command;
            strlcpy(state.title, command.title, sizeof(state.title));
            ESP_LOGI("music", "Startup selection ready: revision=%llu", (unsigned long long)command.revision);
        }
        return;
    }
    if (command.remembered) {
        if (command.queue_reset && state.music_origin == command.origin) {
            hosted_resume_pending = false;
            if (hosted_recovery.held)
                state.music_buffering = false;
            memset(&hosted_recovery, 0, sizeof(hosted_recovery));
        }
        if (state.music_origin == command.origin && state.mode != AUDIO_MUSIC && !hosted_resume_pending &&
            !hosted_recovery.held) {
            hosted_selection = command;
            strlcpy(state.title, command.title, sizeof(state.title));
        }
        return;
    }
    music_error_until = 0;
    state.music_track_error = false;
    bool keep_idle = command.preserve_state && state.mode != AUDIO_MUSIC && !hosted_resume_pending;
    bool paused = state.music_origin == command.origin && state.music_paused;
    bool recovery_selection = hosted_recovery.held && command.preserve_state && command.origin == state.music_origin &&
        command.position_s == hosted_recovery.cursor && !strcmp(command.title, hosted_selection.title);
    unsigned attempts = recovery_selection ? hosted_recovery.attempts : 0;
    uint32_t recovered_cursor = hosted_recovery.cursor;
    int64_t recovery_deadline = hosted_recovery.deadline;
    bool manual_refresh = hosted_recovery.manual_refresh;
    int navigation = recovery_selection ? hosted_recovery.navigation : 0;
    StopMusic();
    if (recovery_selection) {
        hosted_recovery.attempts = attempts;
        hosted_recovery.cursor = recovered_cursor;
        hosted_recovery.deadline = recovery_deadline;
        hosted_recovery.manual_refresh = manual_refresh;
        hosted_recovery.held = keep_idle;
        ESP_LOGI("music", "Recovery selected: position=%u attempt=%u", recovered_cursor, attempts);
    }
    pending_held = SOUND_NONE;
    hosted_selection = command;
    state.music_origin = command.origin;
    HostedMusic_SetOrigin(command.origin);
    strlcpy(state.title, hosted_selection.title, sizeof(state.title));
    if (keep_idle)
        state.music_paused = paused;
    else {
        StartHostedSelection();
        if (navigation)
            NavigateMusic(navigation < 0);
    }
}

/* Курсор на паузе меняется без возобновления звука. */
static void SeekMusic(int seconds)
{
    bool paused = state.music_paused;
    if (state.music_origin != MUSIC_ORIGIN_LOCAL) {
        if (seconds && hosted_selection.seekable && (paused || state.mode == AUDIO_MUSIC)) {
            int64_t seek = (int64_t)state.music_elapsed_s + seconds; // Позиция с учетом сетевого смещения, секунды
            uint32_t limit = hosted_selection.duration_s ? hosted_selection.duration_s - 1 : UINT32_MAX;
            HostedMusic_Seek(seek < 0 ? 0 : seek > limit ? limit : (uint32_t)seek);
        }
        return;
    }
    if ((paused ? !paused_music.active : state.mode != AUDIO_MUSIC) || !seconds)
        return;
    MusicSource_t *source = paused ? &paused_music.source : &music;
    if (source->radio)
        return;
    if (source->wav) {
        if (!WavSource_Seek(source->wav, seconds)) {
            StopMusic();
            state.error = true;
        }
    } else if (source->mp3) {
        if (Mp3Source_CanSeek(source->mp3))
            state.error = !Mp3Source_Seek(source->mp3, seconds);
    } else {
        uint32_t *frame = paused ? &paused_music.position : &position;
        uint32_t end = paused ? paused_music.total : total;
        int64_t next = (int64_t)*frame + (int64_t)seconds * RATE;
        *frame = next < 0 ? 0 : next > end ? end : (uint32_t)next;
    }
}

/* Название файла используется в списке и при отсутствии тегов. */
static void CopyTrackTitle(unsigned index, char title[AUDIO_TRACK_TITLE_BYTES])
{
    const char *name = index ? tracks[index - 1] + 4 : "Утренний мотив";
    size_t length = strlen(name);
    if (length > 4 && !strcasecmp(name + length - 4, ".m3u"))
        length -= 4;
    CopyTitle(title, name, length);
}

/* Смена трека сбрасывает позицию. Повторный выбор сохраняет текущее воспроизведение. */
static void SelectMusic(unsigned index)
{
    if (index > track_count)
        return;
    SelectMusicOrigin(MUSIC_ORIGIN_LOCAL);
    if (index == selected)
        return;
    StopMusic();
    selected = index;
    CopyTrackTitle(selected, state.title);
}

static unsigned ShuffleMusic(void);

/* Принятое переключение освобождает звук, следующий трек запускается после получения потока. */
static void WaitForHostedTrack(void)
{
    // При сбое новой команды прежняя позиция ещё пригодна для восстановления.
    if (hosted_recovery.pending) {
        hosted_recovery.inflight = true;
        hosted_recovery.navigation = 0;
        PublishAudio();
        return;
    }
    if (state.mode != AUDIO_MUSIC && !hosted_resume_pending) {
        memset(&hosted_recovery, 0, sizeof(hosted_recovery));
        return;
    }
    StopMusic();
    hosted_resume_pending = true;
    PublishAudio();
}

/* Переключение сохраняет режим плеера и сбрасывает позицию выбранного трека. */
static void NavigateMusic(bool previous)
{
    if (state.music_origin != MUSIC_ORIGIN_LOCAL) {
        uint64_t frames = hosted_recovery.held ? (uint64_t)hosted_recovery.cursor * RATE :
            state.music_paused ? paused_music.position : state.mode == AUDIO_MUSIC ? position : 0;
        if (!hosted_recovery.held && (state.music_paused || state.mode == AUDIO_MUSIC))
            frames += (uint64_t)hosted_selection.position_s * RATE;
        bool restart = previous && frames > 5 * RATE;
        bool queued = !previous && state.music_shuffle ? HostedMusic_Shuffle() :
            HostedMusic_Step(restart ? 0 : previous ? -1 : 1);
        if (queued)
            WaitForHostedTrack();
        // Запрос восстановления уже выполняется; последнее переключение ждёт его результата.
        else if (hosted_recovery.pending)
            hosted_recovery.navigation = previous ? -1 : 1;
        return;
    }

    bool playing = state.mode == AUDIO_MUSIC;
    bool paused = state.music_paused;
    const MusicSource_t *source = paused ? &paused_music.source : &music;
    uint64_t frames = 0;
    if (playing || paused) {
        if (source->mp3)
            frames = Mp3Source_Position(source->mp3);
        else if (source->wav)
            frames = WavSource_Position(source->wav);
        else
            frames = paused ? paused_music.position : position;
    }
    bool restart = previous && frames > 5 * RATE;
    unsigned next = previous ? (selected ? selected - 1 : track_count) :
        (selected + 1) % (track_count + 1);
    if (!previous && state.music_shuffle)
        next = ShuffleMusic();
    if (!restart && next == selected)
        return;

    StopMusic();
    if (!restart)
        selected = next;
    CopyTrackTitle(selected, state.title);
    if (playing)
        ToggleMusic();
    else
        state.music_paused = paused;
}

/* Запуск действует только пока индекс относится к тому же локальному списку. */
static void PlayLocalTrack(uint32_t generation, unsigned index)
{
    if (state.music_origin != MUSIC_ORIGIN_LOCAL || generation != track_generation ||
        index > track_count || PlaybackBlocked())
        return;
    SetMusicDirection(1);
    SelectMusic(index);
    if (state.mode != AUDIO_MUSIC)
        ToggleMusic();
}

/* Один проход очереди ограничивает повтор при нескольких неисправных треках. */
static void PollMusicError(void)
{
    if (!music_error_until || Now() < music_error_until || !AudioIdle())
        return;
    music_error_until = 0;
    state.music_track_error = false;
    if (hosted_recovery.held)
        return;
    if (state.music_origin != MUSIC_ORIGIN_LOCAL) {
        unsigned limit = hosted_selection.queue_total ? hosted_selection.queue_total : HOSTED_MUSIC_TRACK_LIMIT;
        if (failed_music_tracks < limit)
            hosted_resume_pending = HostedMusic_Step(music_direction);
        return;
    }
    if (failed_music_tracks >= track_count + 1)
        return;
    selected = music_direction < 0 ? (selected ? selected - 1 : track_count) :
        (selected + 1) % (track_count + 1);
    StartSelectedMusic();
}

/* Повтор списка перебирает локальные источники в порядке плеера. */
static unsigned NextLocalTrack(void)
{
    for (unsigned index = selected + 1; index <= track_count; ++index)
        if (!HasSuffix(tracks[index - 1], ".m3u"))
            return index;
    return 0;
}

/* Случайный цикл охватывает локальные треки и пропускает сейчас звучавший. */
static unsigned ShuffleMusic(void)
{
    uint64_t local = 1; // Встроенная мелодия имеет индекс 0
    for (unsigned index = 0; index < track_count; ++index)
        if (!HasSuffix(tracks[index], ".m3u"))
            local |= UINT64_C(1) << (index + 1);
    uint64_t current = UINT64_C(1) << selected;
    uint64_t available = local & ~shuffled_tracks & ~current;
    if (!available) {
        shuffled_tracks = current;
        available = local & ~current;
    }
    if (!available)
        return selected;
    unsigned skip = esp_random() % (unsigned)__builtin_popcountll(available);
    for (unsigned index = 0; index < skip; ++index)
        available &= available - 1;
    return (unsigned)__builtin_ctzll(available);
}

/* Штатный конец композиции применяет выбранный порядок воспроизведения. */
static void FinishPlayback(bool error)
{
    if (!error && speech_reply_request) {
        speech_reply_draining = speech_reply_request;
        speech_reply_request = 0;
    }
    if (state.message_status == AUDIO_MESSAGE_PLAYING) {
        if (!error) {
            MessageArchiveResult_t result = MessageArchive_MarkHeard(message_directory, playing_message_id);
            if (result == MESSAGE_ARCHIVE_OK)
                UpdateCachedMessageHeard(playing_message_id);
            error = result != MESSAGE_ARCHIVE_OK && result != MESSAGE_ARCHIVE_NOT_FOUND;
        }
        state.message_status = error ? AUDIO_MESSAGE_ERROR : AUDIO_MESSAGE_FINISHED;
        if (error && state.message_error_reason == AUDIO_MESSAGE_ERROR_NONE)
            state.message_error_reason = state.card ? AUDIO_MESSAGE_ERROR_READ : AUDIO_MESSAGE_ERROR_CARD;
        else if (!error)
            state.message_error_reason = AUDIO_MESSAGE_ERROR_NONE;
    }
    bool hosted = music.radio && state.music_origin != MUSIC_ORIGIN_LOCAL;
    bool advance = !error && state.mode == AUDIO_MUSIC && (!music.radio || hosted);
    bool repeat_track = state.play_order == PLAY_ORDER_REPEAT;
    bool repeat_queue = state.play_order == PLAY_ORDER_REPEAT_ALL;
    unsigned next = 0;
    if (advance && !hosted && !repeat_track) {
        next = repeat_queue && state.music_shuffle ? ShuffleMusic() : NextLocalTrack();
        advance = repeat_queue || next != 0;
    }
    bool wink = !advance && pending_wink && !error && !PlaybackBlocked() &&
        atomic_load_explicit(&pet_on_face, memory_order_relaxed) &&
        atomic_load_explicit(&pet_state, memory_order_relaxed) != PET_MUTED;
    bool failed_track = error && state.mode == AUDIO_MUSIC;
    bool reset_local = !error && !advance && state.mode == AUDIO_MUSIC && !music.radio;
    uint32_t recovery_cursor = hosted ? HostedCursor(position) : 0;
    bool recover = failed_track && hosted &&
        (station.transport_failed || (position && hosted_selection.duration_s &&
            (uint64_t)recovery_cursor + MUSIC_END_TOLERANCE_S < hosted_selection.duration_s));
    // Успешная ручная загрузка адреса не расходует попытки следующего обрыва.
    if (hosted && (position >= 15 * RATE || (hosted_recovery.manual_refresh && position >= 2 * RATE))) {
        hosted_recovery.attempts = 0;
        hosted_recovery.manual_refresh = false;
    }
    if (failed_track && hosted)
        ESP_LOGW("music", "Track stopped: source=%u position=%u/%u s transport_failed=%u",
            (unsigned)state.music_origin, position / RATE + hosted_selection.position_s,
            hosted_selection.duration_s, station.transport_failed);
    state.error = error;
    // Конец трека освобождает источник. Окно команды продолжает идти между композициями.
    StopOutput(state.mode == AUDIO_MUSIC && music_speech_until);
    if (failed_track) {
        if (recover) {
            BeginHostedRecovery(recovery_cursor, false);
            if (hosted_recovery.pending && state.music_command_request && SpeechGateway_Busy())
                hosted_recovery.voice_until = Now() + HOSTED_RECOVERY_VOICE_WAIT_US;
        }
        else if (hosted && hosted_recovery.attempts) {
            hosted_recovery.cursor = recovery_cursor;
            HostedRecoveryFailed();
        }
        else
            MusicTrackFailed();
        return;
    }
    if (wink) {
        StartPet(SOUND_WINK, false);
        return;
    }
    if (!advance) {
        if (reset_local)
            SelectMusic(0);
        return;
    }
    SetMusicDirection(1);
    if (hosted) {
        if (repeat_track)
            hosted_resume_pending = HostedMusic_Step(0);
        else if (repeat_queue)
            hosted_resume_pending = state.music_shuffle ? HostedMusic_Shuffle() : HostedMusic_Step(1);
        else
            hosted_resume_pending = HostedMusic_Advance(&hosted_selection);
        return;
    }
    if (!repeat_track)
        SelectMusic(next);
    StartSelectedMusic();
}

/* UI получает только запрошенную страницу. Пути остаются у аудиозадачи. */
static void PublishTrackPage(unsigned first)
{
    unsigned total_tracks = track_count + 1;
    if (!first || first > total_tracks)
        return;
    AudioTrackPage_t page = { .first = first, .total = total_tracks };
    for (unsigned row = 0; row < AUDIO_TRACK_PAGE_SIZE && first + row <= total_tracks; ++row)
        CopyTrackTitle(first + row - 1, page.titles[row]);
    xQueueOverwrite(track_pages, &page);
}

static void ArchivePlay(void)
{
    if (!state.archive_count || !AudioIdle())
        return;
    pending_held = SOUND_NONE;
    state.archive_playing = StartReplay(state.archive_number);
    state.error = !state.archive_playing;
}

/* Удаление подтвержденного номера не затрагивает другой выбранный файл */
static void ArchiveDelete(unsigned number)
{
    if (!AudioIdle() || !state.archive_count || number != state.archive_number)
        return;
    if (!state.card) {
        memory_length = 0;
        last_in_ram = false;
        state.saved = false;
        state.recorded_ms = last_recorded_ms = 0;
        state.error = false;
        ArchiveNewest();
        return;
    }

    char path[48];
    RecordingPath(path, number);
    unsigned track = 0;
    for (unsigned index = 0; index < track_count; ++index)
        if (!strcasecmp(path, tracks[index])) {
            track = index + 1;
            break;
        }
    if (track && track == selected && state.music_paused)
        StopMusic();
    if (unlink(path) != 0) {
        state.error = true;
        return;
    }

    RecordingIndex_Remove(recordings, number);
    if (number == last_number) {
        last_number = RecordingIndex_Previous(recordings, 0);
        state.saved = last_number != 0;
        state.recorded_ms = last_recorded_ms = RecordingDuration(last_number);
    }
    state.archive_count = recordings->count;
    state.archive_number = RecordingIndex_Previous(recordings, number);
    state.archive_ms = state.archive_number == last_number ? last_recorded_ms : RecordingDuration(state.archive_number);
    state.error = false;
    if (track) {
        if (track < track_count)
            memmove(tracks + track - 1, tracks + track, (track_count - track) * sizeof(*tracks));
        --track_count;
        TrackCatalogChanged();
        if (selected == track)
            selected = 0;
        else if (selected > track)
            --selected;
        shuffled_tracks = 0;
        if (state.music_origin == MUSIC_ORIGIN_LOCAL)
            CopyTrackTitle(selected, state.title);
    }
}

/* Выбирает источник и допускает прерывание пользователем */
static bool DialoguePurrAllowed(void)
{
    return state.mode == AUDIO_SPEECH && state.speech_status == SPEECH_STATUS_WAITING &&
        speech_from_wake && !speech.wake_window && !state.speech_reply && !state.speech_playing &&
        volume && !wake_cue_left && !cue_left && !alarm_left && !dialogue_purr_output &&
        !atomic_load_explicit(&ring_volume, memory_order_relaxed) &&
        atomic_load_explicit(&pet_state, memory_order_relaxed) != PET_MUTED &&
        Now() >= speech_after_us;
}

/* Графика и голос используют один порядок и один цикл случайного выбора. */
static void SetMusicOrder(PlayOrder_t order)
{
    if ((unsigned)order >= PLAY_ORDER_COUNT)
        return;
    state.music_shuffle = order == PLAY_ORDER_SHUFFLE;
    state.play_order = state.music_shuffle ? PLAY_ORDER_REPEAT_ALL : order;
    shuffled_tracks = state.music_shuffle && state.mode == AUDIO_MUSIC && !music.radio ?
        UINT64_C(1) << selected : 0;
}

static void Command(Request_t request)
{
    switch (request.command) {
    case AUDIO_MESSAGE_PLAY:
        StartMessage(&request);
        return;
    case AUDIO_MESSAGE_STOP:
        if (state.message_status == AUDIO_MESSAGE_PLAYING && state.message_attempt == request.message_attempt)
            Stop();
        return;
    case AUDIO_MESSAGE_DRAFT:
        SaveMessageDraft(&request);
        return;
    case AUDIO_MESSAGE_EVENT:
        SaveMessageEvent(&request);
        return;
    case AUDIO_PERSONAL_TOGGLE:
        TogglePersonalAudio();
        return;
    case AUDIO_ARCHIVE_PREVIOUS:
    case AUDIO_ARCHIVE_NEXT:
        ArchiveMove(request.command == AUDIO_ARCHIVE_NEXT);
        return;
    case AUDIO_ARCHIVE_PLAY:
        ArchivePlay();
        return;
    case AUDIO_ARCHIVE_DELETE:
        ArchiveDelete(request.value);
        return;
    case AUDIO_TRACK_PAGE:
        PublishTrackPage(request.value);
        return;
    case AUDIO_TRACK_SELECT:
        if (request.value > 0)
            PlayLocalTrack(track_generation, (unsigned)request.value - 1);
        return;
    case AUDIO_MUSIC_ORDER_NEXT:
        SetMusicOrder(((state.music_shuffle ? PLAY_ORDER_SHUFFLE : state.play_order) + 1) % PLAY_ORDER_COUNT);
        return;
    case AUDIO_MUSIC_SHUFFLE_TOGGLE:
        state.music_shuffle = !state.music_shuffle;
        shuffled_tracks = state.music_shuffle && state.mode == AUDIO_MUSIC && !music.radio ?
            UINT64_C(1) << selected : 0;
        return;
    case AUDIO_MUSIC_REPEAT_NEXT:
        if (state.play_order == PLAY_ORDER_SINGLE)
            state.play_order = PLAY_ORDER_REPEAT_ALL;
        else if (state.play_order == PLAY_ORDER_REPEAT_ALL)
            state.play_order = PLAY_ORDER_REPEAT;
        else
            state.play_order = PLAY_ORDER_SINGLE;
        return;
    case AUDIO_MUSIC_ORDER_SET:
        SetMusicOrder(request.value);
        return;
    case AUDIO_TRACK_PLAY:
        PlayLocalTrack(request.track_generation, request.value);
        return;
    case AUDIO_HOSTED_TRACK_PLAY:
        if (state.music_origin == request.hosted_track.origin && !PlaybackBlocked() &&
            HostedMusic_PlayIndex(request.value, request.hosted_track.playlist)) {
            SetMusicDirection(1);
            WaitForHostedTrack();
        }
        return;
    case AUDIO_MUSIC_SEEK:
        SeekMusic(request.value);
        return;
    case AUDIO_MUSIC_SOURCE:
        SelectMusicOrigin(request.value);
        return;
    case AUDIO_MUSIC_START_SOURCE:
        if ((unsigned)request.value < MUSIC_ORIGIN_COUNT && !PlaybackBlocked()) {
            SetMusicDirection(1);
            SelectMusicOrigin(request.value);
            if (state.mode != AUDIO_MUSIC)
                ToggleMusic();
        }
        return;
    case AUDIO_MUSIC_FIND:
        if (!PlaybackBlocked()) {
            SetMusicDirection(1);
            SelectMusicOrigin(request.value);
            if (HostedMusic_PlayFound(request.value, request.music_ticket)) {
                WaitForHostedTrack();
                hosted_resume_pending = true;
            }
        }
        return;
    case AUDIO_SPEECH_START:
    case AUDIO_SPEECH_WAKE:
    case AUDIO_MESSAGE_RECORD:
        speech_entry_reason = request.wake_reason ? request.wake_reason : "manual";
        StartSpeech(request.command == AUDIO_SPEECH_WAKE, request.command == AUDIO_SPEECH_WAKE && request.value,
            request.command == AUDIO_MESSAGE_RECORD, state.mode == AUDIO_MUSIC && request.wake_music == AUDIO_WAKE_DUCK_MUSIC);
        if (request.command == AUDIO_SPEECH_WAKE && (state.mode == AUDIO_SPEECH || music_speech_until)) {
            // Короткое имя отправляется отдельным WAV без контекста разговора.
            if (!strcmp(speech_entry_reason, "name_input"))
                speech.active_limit = 400; // Имя занимает до четырёх секунд речи, блоки по 10 мс
            else
                wake_stream_candidate = request.wake_request;
            ESP_LOGI("dialogue", "Capture reason=%s request=%lu", speech_entry_reason,
                (unsigned long)wake_stream_candidate);
        }
        return;
    case AUDIO_DIALOGUE_PURR:
        if (Now() - request.queued_us <= PET_EVENT_MAX_US && DialoguePurrAllowed())
            dialogue_purr_requested = true;
        return;
    case AUDIO_SPEECH_FINISH:
        // Ручная остановка личного сообщения сохраняет подтвержденную фразу.
        if (state.mode != AUDIO_SPEECH || speech_from_wake)
            return;
        if (state.speech_status == SPEECH_STATUS_ACTIVE && speech_pcm && speech.blocks > speech.begin) {
            speech.end = speech.blocks;
            speech.state = SPEECH_READY;
            state.speech_status = SPEECH_STATUS_READY;
            Stop();
            state.speech_ms = (speech.end - speech.begin) * BLOCK / (RATE / 1000);
        } else if (state.speech_status == SPEECH_STATUS_WAITING) {
            state.speech_status = SPEECH_STATUS_EMPTY;
            Stop();
        }
        return;
    case AUDIO_SPEECH_REPLAY:
        ReplaySpeech();
        return;
    case AUDIO_SPEECH_SEND:
        if (request.value > 0)
            SendSpeech((uint32_t)request.value, request.speech_kind);
        return;
    case AUDIO_SPEECH_REPLY:
        StartSpeechReply(request.value);
        return;
    default:
        break;
    }
    if (request.command == AUDIO_MUSIC_TOGGLE || request.command == AUDIO_MUSIC_PLAY ||
        request.command == AUDIO_MUSIC_PAUSE) {
        dialogue_paused_music = false;
        bool playing = state.mode == AUDIO_MUSIC || hosted_recovery.pending;
        SetMusicDirection(1);
        if (request.command == AUDIO_MUSIC_TOGGLE ||
            (request.command == AUDIO_MUSIC_PLAY) != playing)
            ToggleMusic();
        // Состояние кнопки меняется до возможной записи архива на карту.
        if (playing != (state.mode == AUDIO_MUSIC))
            PublishAudio();
        return;
    }
    if (request.command == AUDIO_MUSIC_STOP) {
        SetMusicDirection(1);
        StopMusic();
        return;
    }
    if (request.command == AUDIO_NEXT || request.command == AUDIO_PREVIOUS) {
        SetMusicDirection(request.command == AUDIO_PREVIOUS ? -1 : 1);
        NavigateMusic(request.command == AUDIO_PREVIOUS);
        return;
    }
    if (request.command == AUDIO_VOLUME || request.command == AUDIO_NOTICE) {
        if (request.command == AUDIO_VOLUME) {
            volume = request.value;
            if (!atomic_load_explicit(&pet_on_face, memory_order_relaxed))
                return;
        }
        cue_volume = request.value;
        cue_sound = SOUND_TIMER;
        cue_left = cue_volume && state.mode != AUDIO_RECORD && state.mode != AUDIO_SPEECH ? CUE_FRAMES : 0;
        return;
    }
    if (request.command == AUDIO_SENSITIVITY) {
        sensitivity = request.value;
        return;
    }
    if (request.command == AUDIO_STARTUP_CHIME) {
        /* Явный клип запуска разрешен независимо от обычного лица. */
        if (atomic_load_explicit(&startup_active, memory_order_relaxed) &&
            (request.value == SOUND_CURIOSITY || request.value == SOUND_JOY) &&
            atomic_load_explicit(&pet_state, memory_order_relaxed) != PET_MUTED && volume &&
            AudioIdle() && !ActionVoiceBusy() && !WaitingQuietReply() && !music_start_pending &&
            !music_speech_until && !cue_left && !alarm_left && !wake_cue_left &&
            !atomic_load_explicit(&alarm_preview_volume, memory_order_relaxed) &&
            Now() - request.queued_us <= PET_EVENT_MAX_US) {
            StartPet(request.value, false);
            if (voice.pcm) {
                startup_chime = request.value;
#ifdef PETBOX_AUDIO_DIAG
                startup_chime_frames = 0;
#endif
            }
        }
        return;
    }
    if (request.command == AUDIO_CHIME) {
        if (request.value == SOUND_WHEEL_TICK) {
            if (volume && state.mode != AUDIO_RECORD && state.mode != AUDIO_SPEECH && wheel_ticks < 8)
                ++wheel_ticks;
            return;
        }
        if (request.value != SOUND_TIMER) {
            RequestPet(request.value, request.queued_us);
            return;
        }
        if (state.mode == AUDIO_RECORD) {
            alarm_left = RATE * 2;
            return;
        }
    }
    bool finish_record = request.command == AUDIO_STOP && state.mode == AUDIO_RECORD;
    Stop();
    pending_held = SOUND_NONE;
    if (finish_record)
        return;
    state.error = false;
    switch (request.command) {
    case AUDIO_CAPTURE:
        state.error = !StartRecord();
        break;
    case AUDIO_LAST:
        if (state.saved)
            state.error = !StartReplay(last_in_ram ? 0 : last_number);
        break;
    case AUDIO_CHIME:
        StartTone(request.value);
        break;
    default:
        break;
    }
}

/* Голосовой запуск ждёт завершения короткого подтверждения. */
static void Dispatch(Request_t request)
{
#ifdef MUSIC_VOICE_ENABLED
    if (state.music_command_request) {
        // Новое управление плеером или вход в разговор отменяют ожидание фоновой команды.
        switch (request.command) {
        case AUDIO_MUSIC_TOGGLE: case AUDIO_MUSIC_STOP: case AUDIO_MUSIC_PLAY: case AUDIO_MUSIC_PAUSE:
        case AUDIO_VOICE_MUSIC_PLAY: case AUDIO_NEXT: case AUDIO_PREVIOUS: case AUDIO_MUSIC_SEEK:
        case AUDIO_MUSIC_SOURCE: case AUDIO_MUSIC_START_SOURCE: case AUDIO_MUSIC_FIND:
        case AUDIO_MUSIC_ORDER_NEXT: case AUDIO_MUSIC_ORDER_SET: case AUDIO_MUSIC_SHUFFLE_TOGGLE:
        case AUDIO_MUSIC_REPEAT_NEXT: case AUDIO_TRACK_PLAY: case AUDIO_TRACK_SELECT: case AUDIO_HOSTED_TRACK_PLAY:
        case AUDIO_VOLUME: case AUDIO_STOP: case AUDIO_SPEECH_START: case AUDIO_SPEECH_WAKE:
            CancelMusicVoice();
            break;
        default:
            break;
        }
    }
#endif
    if (request.command == AUDIO_ACTION_VOICE) {
        SpeakActionValue(request.value, request.action_number, request.action_units, request.action_volume);
        return;
    }
    bool start = request.command == AUDIO_VOICE_MUSIC_PLAY || request.command == AUDIO_MUSIC_START_SOURCE ||
        request.command == AUDIO_MUSIC_FIND || request.command == AUDIO_TRACK_PLAY;
    if (request.command == AUDIO_VOICE_MUSIC_PLAY) {
        if (state.mode == AUDIO_MUSIC) {
            if (!request.action_confirmed)
                SpeakAction(ACTION_VOICE_DONE);
            return;
        }
        request.command = AUDIO_MUSIC_PLAY;
    }
    if (start && PlaybackBlocked()) {
        SpeakAction(ACTION_VOICE_UNAVAILABLE);
        return;
    }
    if (start && hosted_resume_pending) {
        SpeakAction(ACTION_VOICE_UNAVAILABLE);
        return;
    }
    if (start) {
        if (music_start_pending) {
            SpeakAction(ACTION_VOICE_UNAVAILABLE);
            return;
        }
        music_start = request;
        MusicOrigin_t origin = request.command == AUDIO_MUSIC_START_SOURCE || request.command == AUDIO_MUSIC_FIND ?
            (MusicOrigin_t)request.value : state.music_origin;
        if (!request.action_confirmed)
            SpeakAction(origin == MUSIC_ORIGIN_YANDEX ? ACTION_VOICE_MUSIC_YANDEX :
                origin == MUSIC_ORIGIN_VK ? ACTION_VOICE_MUSIC_VK : ACTION_VOICE_MUSIC_GENERIC);
        music_start_pending = true;
        return;
    }
    if (request.command == AUDIO_STOP || request.command == AUDIO_MUSIC_STOP || request.command == AUDIO_MUSIC_PAUSE ||
        request.command == AUDIO_MUSIC_TOGGLE || request.command == AUDIO_MUSIC_PLAY ||
        request.command == AUDIO_MUSIC_SOURCE || request.command == AUDIO_HOSTED_TRACK_PLAY) {
        music_start_pending = false;
        voice_music_starting = false;
    }
    Command(request);
}

/* Синусоидальный голос с короткой атакой плавно затихает на границе каждой ноты */
static int16_t Tone(Sound_t voice, uint32_t frame, unsigned frames)
{
    static const unsigned melody[] = { 330,392,494,440,392,330,294,392,330,392,523,494,440,330,294,262 };
    static const unsigned alarm[] = {523,659,784};
    static const unsigned enter[] = {659,880}; // Частоты ступеней входа, Гц
    static const unsigned leave[] = {740,494}; // Частоты ступеней выхода, Гц
    bool dialogue = voice == SOUND_DIALOGUE_START || voice == SOUND_DIALOGUE_END;
    unsigned length = voice == SOUND_MELODY ? RATE / 2 : frames / (dialogue ? 2 : 3);
    unsigned note = frame / length;
    unsigned hz = voice == SOUND_MELODY ? melody[note % 16] : alarm[note % 3];
    if (dialogue)
        hz = voice == SOUND_DIALOGUE_START ? enter[note % 2] : leave[note % 2];
    /* Фазовый аккумулятор повторно использует таблицу синуса */
    static int16_t sine[256];
    static bool initialized;
    if (!initialized) {
        for (unsigned index = 0; index < 256; ++index)
            sine[index] = (int16_t)(sinf(index * 0.024543693f) * 14500);
        initialized = true;
    }
    unsigned offset = frame % length;
    unsigned phase = (offset * hz * 256ULL / RATE) & 255;
    unsigned attack = offset < 100 ? offset : 100;
    return (int32_t)sine[phase] * (int32_t)attack / 100 * (int32_t)(length - offset) / (int32_t)length;
}

/* В паузе будильника следующий полный дескриптор содержит тишину */
static bool WriteSignal(unsigned frame, unsigned level)
{
    for (unsigned index = 0; index < BLOCK; ++index) {
        int32_t sample = frame < RING_SIGNAL_FRAMES ? Tone(SOUND_TIMER, frame + index, RING_SIGNAL_FRAMES) : 0;
        sample = sample * (int32_t)level / 100 * 65536;
        output[index * 2] = sample;
        output[index * 2 + 1] = sample;
    }
    return Codec_Write(&codec, output);
}

/* Короткий сигнал подмешивается в текущий вывод и не меняет позицию источника */
static bool WritePlayback(const int16_t *samples, bool track_output)
{
    bool duck = state.mode == AUDIO_MUSIC && cue_left && cue_sound == SOUND_DIALOGUE_END;
    int playback_volume = duck ? volume * MUSIC_DIALOGUE_GAIN_PERCENT / 100 : volume;
    for (unsigned index = 0; index < BLOCK; ++index) {
        int32_t sample = samples ? (int32_t)samples[index] * playback_volume / 100 : 0;
        if (cue_left) {
            if (cue_sound == SOUND_WHEEL_TICK) {
                unsigned envelope = index < 6 ? index * 10 : index < 66 ? 66 - index : 0;
                int phase = index % 10;
                int wave = phase < 5 ? phase * 2 - 4 : 14 - phase * 2;
                sample += wave * (int)envelope * (int)cue_volume / 8;
            } else if (cue_sound == SOUND_DIALOGUE_END)
                sample += (int32_t)Tone(cue_sound, END_CUE_FRAMES - cue_left + index, END_CUE_FRAMES) * cue_volume / 100;
            else
                sample += (int32_t)Tone(cue_sound, CUE_FRAMES - cue_left + index, CUE_FRAMES * 3) * cue_volume / 100;
        }
        if (wake_cue_left)
            sample += (int32_t)Tone(SOUND_DIALOGUE_START, WAKE_CUE_FRAMES - wake_cue_left + index, WAKE_CUE_FRAMES) *
                volume / 100;
        if (sample > INT16_MAX)
            sample = INT16_MAX;
        if (sample < INT16_MIN)
            sample = INT16_MIN;
        output[2 * index] = sample * 65536;
        output[2 * index + 1] = output[2 * index];
    }
    if (cue_left)
        cue_left -= BLOCK;
    if (wake_cue_left)
        wake_cue_left -= BLOCK;
    return track_output ? Codec_WriteMarked(&codec, output) : Codec_Write(&codec, output);
}

/* Вывод реплики не наследует приглушение музыки и сохраняет блок при сбое I2S. */
static void WriteActionVoice(void)
{
    PetVoice_t next = action_voice;
    unsigned frames = PetVoice_Read(&next, mono, BLOCK);
    int level = action_previous_volume ? (int)action_previous_volume : volume; // Громкость подтверждения, %
    // Встроенные клипы громче сетевой речи; запас 8 дБ снижает риск насыщения на максимуме.
    level = level * 40 / 100;
    for (unsigned index = 0; index < BLOCK; ++index) {
        int32_t sample = index < frames ? (int32_t)mono[index] * level / 100 : 0;
        output[2 * index] = sample * 65536;
        output[2 * index + 1] = output[2 * index];
#ifdef PETBOX_AUDIO_DIAG
        if (action_trace_sequence)
            mono[index] = (int16_t)(output[2 * index] / 65536);
#endif
    }
#ifdef PETBOX_AUDIO_DIAG
    if (action_trace_sequence)
        AudioProbe_ReplyTraceClean(action_trace_sequence, mono, 0);
#endif
    state.error = !Codec_WriteMarked(&codec, output);
#ifdef PETBOX_AUDIO_DIAG
    if (!state.error && !action_voice.position && frames)
        ESP_LOGI("voice_latency", "action_i2s_ms=%u", (unsigned)(Now() / 1000));
#endif
    if (!state.error)
        action_voice = next;
    quiet_until = Now() + 350000;
}

/* Сетевой клип воспроизводится поверх паузы декодирования, сохраняя позицию трека. */
static void WriteMusicReply(void)
{
    unsigned count = music_action_reply.samples < BLOCK ? music_action_reply.samples : BLOCK;
    if (fread(mono, sizeof(*mono), count, music_action_reply.stream) != count) {
        ReleaseMusicReply(false);
        return;
    }
    music_action_reply.samples -= count;
    memset(mono + count, 0, (BLOCK - count) * sizeof(*mono));
    bool ok = WritePlayback(mono, true);
#ifdef PETBOX_AUDIO_DIAG
    if (ok) {
        if (!music_reply_frames)
            ESP_LOGI("voice_latency", "music_action_i2s_ms=%u", (unsigned)(Now() / 1000));
        music_reply_frames += count;
    }
    if (action_trace_sequence) {
        for (unsigned index = 0; index < BLOCK; ++index)
            mono[index] = (int16_t)(output[2 * index] / 65536);
        AudioProbe_ReplyTraceClean(action_trace_sequence, mono, 0);
    }
#endif
    if (!ok || !music_action_reply.samples)
        ReleaseMusicReply(ok);
    quiet_until = Now() + 350000;
}

static void PlayDialoguePurr(void)
{
    if (!volume || atomic_load_explicit(&pet_state, memory_order_relaxed) == PET_MUTED) {
        dialogue_purr = (PetVoice_t){0};
        return;
    }
    if (dialogue_purr.position >= DIALOGUE_PURR_OFFSET + DIALOGUE_PURR_FRAMES)
        PetVoice_End(&dialogue_purr, true);
    unsigned count = PetVoice_Read(&dialogue_purr, mono, BLOCK);
    memset(mono + count, 0, (BLOCK - count) * sizeof(*mono));
    dialogue_purr_output = true;
    state.error = !WritePlayback(mono, true);
    if (state.error)
        dialogue_purr = (PetVoice_t){0};
}

/* Шкала амплитуды PCM16. */
static unsigned LevelTenths(float amplitude)
{
    float level = amplitude * (1000.0f / 32768);
    return level >= 1000 ? 1000 : (unsigned)(level + 0.5f);
}

/* Уровень и пересечения нуля различают импульс и продолжительную активность */
/* Метка сглаживает мелкие отклонения на той же стороне, резкий испуг остается быстрым. */
static SoundBearing_t FollowBearing(SoundBearing_t bearing, int64_t now_ms)
{
    if (bearing >= 97 || bearing <= -97)
        bearing = bearing > 0 ? BEARING_SECOND : BEARING_FIRST;
    if (!state.bearing_ms || now_ms - state.bearing_ms > ACOUSTIC_MARK_MS ||
        !Acoustics_SameBearing(bearing, state.bearing))
        return bearing;

    int step = bearing - state.bearing;
    if (abs(step) <= 5)
        return state.bearing;
    return state.bearing + step / 3;
}

static void Analyze(AcousticBlock_t block, bool listen)
{
    state.level = block.peak * 100 / 32768;
    state.voice_level = listen ? LevelTenths(block.mean) : 0;
    int64_t now_us = Now();
    int64_t now_ms = now_us / 1000;
    if (!listen || !sensitivity || now_us < quiet_until) {
        if (listen_count)
            Acoustics_DirectionReset(&direction);
        listen_count = 0;
        listen_index = 0;
        Acoustics_Update(&acoustics, block, sensitivity, false, false, now_ms);
        state.locating = false;
        focus = (AcousticFocus_t){0};
        impulse_bearing = BEARING_UNKNOWN;
        /* Собственный отклик не стирает отметку вызвавшего его хлопка */
        if (!sensitivity || (state.mode != AUDIO_QUIET && state.mode != AUDIO_EFFECT)) {
            state.signal_ms = 0;
            state.bearing_ms = 0;
        }
        return;
    }

    /* Наличие сигнала не зависит от того, удалось ли определить сторону. */
    float gate = acoustics.background * 1.65f + 150 + (100 - sensitivity) * 4;
    bool strong = block.mean > gate, stereo_signal;
    SoundBearing_t onset;
    SoundBearing_t candidate = Acoustics_Locate(&direction, input, BLOCK, sensitivity, strong, &stereo_signal, &onset);
    ListenBlock_t next = { block, candidate, onset, strong || stereo_signal, now_ms };
    /* Оценка ждет опроса касания, сырой PCM и звуковой вывод не задерживаются. */
    ListenBlock_t ready = listen_blocks[listen_index];
    listen_blocks[listen_index] = next;
    listen_index = (listen_index + 1) % PRESS_LOOKAHEAD_BLOCKS;
    if (listen_count < PRESS_LOOKAHEAD_BLOCKS) {
        ++listen_count;
        return;
    }

    Acoustics_Sleep(&acoustics, atomic_load_explicit(&pet_sleeping, memory_order_relaxed));
    bool was_impulse = acoustics.impulse_blocks != 0;
    Noise_t event = Acoustics_Update(&acoustics, ready.block, sensitivity, true,
        Services_PressNear((uint32_t)ready.time_ms), ready.time_ms);
    if (!was_impulse)
        impulse_bearing = BEARING_UNKNOWN;
    if (acoustics.impulse_blocks && impulse_bearing == BEARING_UNKNOWN)
        impulse_bearing = ready.onset;
    state.locating = acoustics.warmup >= 25;
    SoundBearing_t bearing = BEARING_UNKNOWN;
    if (state.locating) {
        bearing = Acoustics_Focus(&focus, ready.bearing, event, ready.time_ms);
        if (event == NOISE_CLAP && impulse_bearing != BEARING_UNKNOWN)
            bearing = impulse_bearing;
        else if (event == NOISE_LOUD && bearing == BEARING_UNKNOWN)
            bearing = ready.onset;
        if (ready.signal || bearing != BEARING_UNKNOWN)
            state.signal_ms = ready.time_ms;
        if (bearing != BEARING_UNKNOWN) {
            if (event == NO_NOISE)
                bearing = FollowBearing(bearing, ready.time_ms);
            state.bearing = bearing;
            state.bearing_ms = ready.time_ms;
            ++state.look_serial;
        }
        /* Свежая согласованная оценка удерживает отметку без нового перевода взгляда. */
        else if (state.bearing_ms && ready.time_ms - state.bearing_ms <= ACOUSTIC_MARK_MS &&
            Acoustics_SameBearing(ready.bearing, state.bearing))
            state.bearing_ms = ready.time_ms;
    }
    if (event != NO_NOISE) {
        state.noise = event;
        state.noise_bearing = bearing;
        state.noise_ms = ready.time_ms;
        ++state.noise_serial;
    }
}
/* Поднимает тихую запись при прослушивании, сохраняя громкие блоки */
static void LevelReplay(unsigned count)
{
    unsigned peak = 0;
    for (unsigned index = 0; index < count; ++index) {
        unsigned value = abs((int)mono[index]);
        if (value > peak)
            peak = value;
    }

    /* Пик падает медленно в паузах и сразу учитывает новый громкий отсчет */
    if (replay_peak)
        replay_peak -= replay_peak / 64 + 1;
    if (peak > replay_peak)
        replay_peak = peak;
    if (replay_peak >= REPLAY_TARGET)
        return;
    unsigned reference = replay_peak > REPLAY_TARGET / REPLAY_LIMIT ? replay_peak : REPLAY_TARGET / REPLAY_LIMIT;
    int32_t gain = REPLAY_TARGET * REPLAY_UNITY / reference;
    for (unsigned index = 0; index < count; ++index)
        mono[index] = (int32_t)mono[index] * gain / REPLAY_UNITY;
}

/* Принятая команда освобождает тракт для обычного голосового ответа. */
static void FinishSpeechCapture(bool captured)
{
    if (!music_speech_until) {
        Stop();
        return;
    }
    music_speech_until = 0;
    music_speech_captured = captured;
#ifdef MUSIC_VOICE_ENABLED
    SpeechInterrupt_Rearm();
#endif
    if (!captured) {
        if (streaming_speech)
            SpeechGateway_Cancel(streaming_speech);
        streaming_speech = 0;
        heap_caps_free(speech_pcm);
        speech_pcm = NULL;
        DialogueEndCue();
    }
}

/* Усиление согласных применяется после записи и не влияет на подтверждение перебивания. */
static void RestoreBargeConsonants(int16_t *samples, unsigned count)
{
    int previous = 0;
    for (unsigned index = 0; index < count; ++index) {
        int sample = samples[index];
        int corrected = sample + (sample - previous) / 2;
        samples[index] = corrected > INT16_MAX ? INT16_MAX :
            corrected < INT16_MIN ? INT16_MIN : (int16_t)corrected;
        previous = sample;
    }
}

/* Кадры фразы остаются в RAM только до выхода со страницы или новой сессии. */
static void CaptureSpeech(AcousticBlock_t block, bool voice)
{
    bool gap = codec.rx_overruns != speech_overruns;
    if ((gap && !speech_from_wake) || (!streaming_speech && speech.blocks >= SPEECH_SESSION_BLOCKS)) {
        ESP_LOGW("dialogue", "Capture failed gap=%u blocks=%u", (unsigned)gap, speech.blocks);
        state.speech_status = SPEECH_STATUS_ERROR;
        FinishSpeechCapture(false);
        return;
    }
    if (Now() < speech_after_us)
        return;
    state.voice_level = gap ? 0 : LevelTenths(block.mean);
    // Минутное ожидание сохраняет только предысторию речи, память остаётся ограниченной.
    if (speech.state == SPEECH_WAIT && speech.blocks == SPEECH_WAIT_BLOCKS) {
        memmove(speech_pcm, speech_pcm + (speech.blocks - SPEECH_PREROLL_BLOCKS) * BLOCK,
            SPEECH_PREROLL_BLOCKS * sizeof(mono));
        speech.blocks = SPEECH_PREROLL_BLOCKS;
    }
    // Громкое приветствие не удерживает высокий порог после перехода к вопросу.
    bool adaptive_gate = speech_from_wake || speech_personal;
    if (adaptive_gate && speech.state == SPEECH_WAIT && !gap && block.mean < speech_background)
        speech_background += ((float)block.mean - speech_background) * 0.06f;
    float gate = adaptive_gate ? fmaxf(60, speech_background * 1.65f + 25) :
        Acoustics_VoiceGate(acoustics.background, sensitivity);
    // В тихой комнате после подтверждённого обращения сохраняются слабые начала и окончания слов.
    if (adaptive_gate && speech_background < SPEECH_QUIET_BACKGROUND_MAX) {
        if (speech.state == SPEECH_ACTIVE)
            gate = fmaxf(SPEECH_QUIET_CONTINUE_MIN,
                speech_background * (SPEECH_QUIET_CONTINUE_PERCENT / 100.0f) + SPEECH_QUIET_CONTINUE_MARGIN);
        else if (speech_from_wake)
            gate = fmaxf(SPEECH_QUIET_START_MIN,
                speech_background * (SPEECH_QUIET_START_PERCENT / 100.0f) + SPEECH_QUIET_START_MARGIN);
    }
    // Низкочастотный фон после пробуждения не подтверждает начало тихой речи одним средним модулем.
    bool quiet_wake_start = speech_from_wake && !music_speech_until && speech.state == SPEECH_WAIT &&
        speech_background < SPEECH_QUIET_BACKGROUND_MAX;
    bool above = !gap && voice && block.mean > gate && block.crossings && block.crossings < BLOCK / 2 &&
        (!quiet_wake_start || block.edge * SPEECH_QUIET_START_EDGE_RATIO >= block.mean);
    // Продолжение требует нескольких речевых блоков, одиночный удар клавиши не продлевает реплику.
    bool activity = speech_personal ? above : SpeechSegment_Activity(&speech, above);
    int16_t *destination = streaming_speech ? mono : speech_pcm + speech.blocks * BLOCK;
    // После тихого хвоста фон подавляется, а новые интенсивные блоки проходят целиком.
    bool noise_tail = !speech_personal && speech.state == SPEECH_ACTIVE &&
        speech.run >= SPEECH_NOISE_TAIL_BLOCKS && !above;
    if (gap || noise_tail) {
        if (gap)
            speech_overruns = codec.rx_overruns;
        memset(destination, 0, sizeof(mono));
    }
    else if (!streaming_speech)
        memcpy(destination, mono, sizeof(mono));
    if (streaming_speech && !SpeechGateway_FeedStream(streaming_speech, destination, BLOCK)) {
        ESP_LOGW("dialogue", "Stream feed failed request=%lu blocks=%u", (unsigned long)streaming_speech, speech.blocks);
        FinishSpeechCapture(false);
        state.speech_status = SPEECH_STATUS_ERROR;
        return;
    }
    switch (SpeechSegment_Push(&speech, activity)) {
    case SPEECH_WAIT:
        break;
    case SPEECH_ACTIVE:
        state.speech_status = SPEECH_STATUS_ACTIVE;
        state.speech_ms = (speech.blocks - speech.speech_begin) * BLOCK / (RATE / 1000);
        if (wake_stream_candidate) {
            uint32_t request = wake_stream_candidate;
            wake_stream_candidate = 0;
            if (SpeechGateway_BeginStream(speech_url, speech_ca, speech_key, request, speech_entry_reason)) {
                ESP_LOGI("dialogue", "Stream begin request=%lu preroll_blocks=%u", (unsigned long)request,
                    speech.blocks - speech.begin);
                streaming_speech = request;
                state.speech_request = state.speech_stream_request = request;
                state.speech_sent = true;
                if (!SpeechGateway_FeedStream(request, speech_pcm + speech.begin * BLOCK,
                        (speech.blocks - speech.begin) * BLOCK)) {
                    FinishSpeechCapture(false);
                    state.speech_status = SPEECH_STATUS_ERROR;
                    return;
                }
                if (!music_speech_until)
                    speech.active_limit = 17500; // 175 секунд полезной речи с запасом до лимита транспорта
                heap_caps_free(speech_pcm);
                speech_pcm = NULL;
            }
        }
        break;
    case SPEECH_READY:
        ESP_LOGI("dialogue", "Capture ready request=%lu stream=%lu audio_ms=%u", (unsigned long)state.speech_request,
            (unsigned long)streaming_speech, (unsigned)((speech.end - speech.begin) * BLOCK / (RATE / 1000)));
#ifdef PETBOX_AUDIO_DIAG
        ESP_LOGI("voice_latency", "capture_ready_ms=%u audio_ms=%u", (unsigned)(Now() / 1000),
            (unsigned)((speech.end - speech.begin) * 10));
#endif
        if (streaming_speech) {
            uint32_t request = streaming_speech;
            streaming_speech = 0;
            FinishSpeechCapture(true);
            state.speech_status = SPEECH_STATUS_SENDING;
            SpeechGateway_EndStream(request);
        } else {
            if (speech_entry_reason && !strcmp(speech_entry_reason, "barge"))
                RestoreBargeConsonants(speech_pcm + speech.begin * BLOCK, (speech.end - speech.begin) * BLOCK);
            state.speech_status = SPEECH_STATUS_READY;
            FinishSpeechCapture(true);
        }
        state.speech_ms = (speech.end - speech.begin) * BLOCK / (RATE / 1000);
        break;
    case SPEECH_NO_SPEECH:
        ESP_LOGI("dialogue", "Capture empty request=%lu", (unsigned long)state.speech_request);
        state.speech_status = SPEECH_STATUS_EMPTY;
        FinishSpeechCapture(false);
        break;
    }
}


#ifdef MUSIC_VOICE_ENABLED
#ifdef PETBOX_AUDIO_DIAG
/* У выравнивания AEC и направленной проверки одна задержка микрофонов. */
static unsigned ProbeMicDelay(void)
{
    if (probe_speech_config.dsp == SPEECH_INTERRUPT_DIAG_PRODUCT_WAKE)
        return MUSIC_VOICE_MIC_DELAY;
    if (probe_speech_config.mic_delay >= 0)
        return (unsigned)probe_speech_config.mic_delay;
    // Аналоговый отвод оцифрован вместе с микрофонами и приходит раньше акустического эха.
    return probe_speech_config.analog_reference ? 0 : MUSIC_VOICE_MIC_DELAY;
}

/* Таймаут или разрыв опоры возвращает вывод с прежней позиции. */
static void ProbeResumeReply(unsigned sequence)
{
    ESP_LOGI("interrupt", "Probe resume_ms=%u", (unsigned)((Now() - probe_start_us) / 1000));
    probe_reply_check_at = 0;
    probe_reply_first_clean = 0;
    probe_reply_retry_after = sequence + PROBE_REPLY_RETRY_BLOCKS;
}

/* Во время паузы тишина отделяет внешний голос от остатка собственного ответа. */
static bool ProbeConfirmReply(unsigned sequence, bool candidate, const int16_t *reference)
{
    if (probe_reply_check_at) {
        unsigned age = sequence - probe_reply_check_at;
        if (age >= PROBE_REPLY_ECHO_TAIL && Acoustics_Measure(reference, BLOCK).peak == 0) {
            for (unsigned index = 0; index < BLOCK; ++index)
                mono[index] = ((int)input[index * MIC_FRAME_WORDS + MIC_FIRST_SLOT] +
                    input[index * MIC_FRAME_WORDS + MIC_SECOND_SLOT]) / 2;
            AcousticBlock_t block = Acoustics_Measure(mono, BLOCK);
            if (block.mean >= PROBE_REPLY_CONFIRM_MEAN && block.edge >= PROBE_REPLY_CONFIRM_EDGE)
                ++probe_reply_check_votes;
            if (probe_reply_check_votes >= PROBE_REPLY_CONFIRM_VOTES)
                return true;
        }
        if (age >= PROBE_REPLY_CONFIRM_BLOCKS) {
            ProbeResumeReply(sequence);
            SpeechInterrupt_Rearm();
        }
    } else if (candidate) {
        if (sequence >= probe_reply_retry_after) {
            probe_reply_check_at = sequence;
            probe_reply_check_votes = 0;
            probe_reply_first_clean = 0;
            ESP_LOGI("interrupt", "Probe verify_ms=%u", (unsigned)((Now() - probe_start_us) / 1000));
        } else {
            SpeechInterrupt_Rearm();
        }
    }
    return false;
}

/* Предыстория берётся из очищенной дорожки, пока очередь DSP свободно продвигается. */
static void ProbeKeepConfirmedReply(unsigned sequence)
{
    unsigned quiet_start = probe_reply_check_at + PROBE_REPLY_ECHO_TAIL;
    unsigned first = probe_reply_first_clean ? probe_reply_first_clean : quiet_start;
    for (unsigned number = first; number <= sequence; ++number) {
        if (number < probe_first)
            continue;
        const int16_t *samples = ProbeSpeechBlock(number - probe_first);
        if (number >= quiet_start) {
            for (unsigned index = 0; index < BLOCK; ++index) {
                const int16_t *frame = samples + index * PROBE_SPEECH_CHANNELS;
                mono[index] = ((int)frame[PROBE_MIC1] + frame[PROBE_MIC2]) / 2;
            }
        } else {
            portENTER_CRITICAL(&probe_lock);
            bool clean = samples[PROBE_FLAGS] & PROBE_CLEAN_VALID;
            if (clean) {
                for (unsigned index = 0; index < BLOCK; ++index)
                    mono[index] = samples[index * PROBE_SPEECH_CHANNELS + PROBE_CLEAN];
            }
            portEXIT_CRITICAL(&probe_lock);
            if (!clean)
                continue;
        }
        ProbeTrack(number, PROBE_REQUEST_PCM, mono, PROBE_REQUEST_VALID);
    }
}
#endif

/* Запас по задержке удерживает опорный сигнал перед эхом микрофона. */
static void DelayMusicMicrophone(int16_t *microphone, int16_t *history, unsigned delay, unsigned slot)
{
    for (unsigned index = 0; index < delay; ++index)
        microphone[index] = music_aligned ? history[index] : 0;
    for (unsigned index = delay; index < BLOCK; ++index)
        microphone[index] = input[(index - delay) * MIC_FRAME_WORDS + slot];
    for (unsigned index = 0; index < delay; ++index)
        history[index] = input[(BLOCK - delay + index) * MIC_FRAME_WORDS + slot];
}

/* Настройка микрофонов зависит от громкости собственного динамика. */
static SpeechInterruptProfile_t MusicSpeechProfile(bool reply)
{
    if ((state.mode != AUDIO_MUSIC && !reply) || (!volume && !music_speech_until))
        return SPEECH_INTERRUPT_PROFILE_SINGLE;
#ifdef PETBOX_AUDIO_DIAG
    if (atomic_load_explicit(&probe_speech, memory_order_relaxed) &&
        (probe_mode != PROBE_MUSIC || probe_speech_config.dsp != SPEECH_INTERRUPT_DIAG_PRODUCT_WAKE))
        return SPEECH_INTERRUPT_PROFILE_SINGLE;
#endif
    if (reply)
        return SPEECH_INTERRUPT_PROFILE_REPLY;
    // На тихой музыке аналоговый отвод отделяет речь от фактического сигнала динамика.
    bool quiet_music = volume >= MUSIC_ANALOG_QUIET_MIN && volume <= MUSIC_ANALOG_QUIET_MAX;
    // Аналоговая опора продолжает измерять динамик после приглушения.
    if (quiet_music || volume >= MUSIC_ANALOG_VOLUME_MIN || music_speech_until)
        return SPEECH_INTERRUPT_PROFILE_ANALOG;
    if (volume <= MUSIC_WAKE_VOLUME_MAX)
        return SPEECH_INTERRUPT_PROFILE_WAKE;
    return SPEECH_INTERRUPT_PROFILE_WAKE_12;
}

/* Необработанный пропуск сбрасывает накопленный вход модели. */
static bool MusicWakeClean(bool listen, bool analog_reference)
{
    if (music_wake_listening && !listen)
        WakeWord_Reset();
    music_wake_listening = listen;
    bool wake = listen && WakeWord_Feed(NULL, 0);
    for (unsigned count = 0; !wake && count < 4; ++count) {
        bool gap, name_voice;
        unsigned sequence;
        if (!SpeechInterrupt_ReadClean(mono, &gap, &sequence, NULL, &name_voice))
            break;
        // Озвучка интерфейса не оставляет отложенных блоков для следующего окна модели.
        if (!listen)
            continue;
        if (gap)
            WakeWord_Reset();
        if (analog_reference && name_voice)
            music_gain.near_at = Now();
        bool retry_candidate = volume >= MUSIC_ANALOG_VOLUME_MIN && music.radio &&
            (state.music_origin == MUSIC_ORIGIN_YANDEX || state.music_origin == MUSIC_ORIGIN_VK);
        wake = analog_reference ? WakeWord_FeedAnalog(mono, BLOCK, name_voice, retry_candidate) :
            WakeWord_Feed(mono, BLOCK);
#ifdef PETBOX_AUDIO_DIAG
        if (!wake)
            ProbeTrack(sequence, PROBE_WAKE_PCM, mono, PROBE_WAKE_VALID);
#endif
    }
    return wake;
}

static void RetryReplyBarge(int64_t now)
{
    reply_barge_check_at = 0;
    // У устойчивого внешнего сигнала повторная пауза успевает к началу следующих слогов.
    reply_barge_retry_at = now + (__builtin_popcount(reply_barge_near) >= REPLY_BARGE_RETRY_NEAR_VOTES ?
        REPLY_BARGE_NEAR_RETRY_US : REPLY_BARGE_RETRY_US);
    if (__builtin_popcount(reply_barge_near) < REPLY_BARGE_RETRY_NEAR_VOTES)
        reply_barge_weak_retry_at = now + REPLY_BARGE_WEAK_RETRY_US;
    reply_barge_near = 0;
    SpeechInterrupt_Rearm();
}

/* Пауза динамика подтверждает внешний голос до остановки потока ответа. */
static void PollReplyBarge(bool speaker_quiet, unsigned sequence)
{
    static int16_t (*history)[BLOCK]; // Очищенные блоки перед началом проверочной паузы
    static unsigned used, votes, silence; // Заполненные блоки, подтверждения речи и блоки тишины
    static unsigned last_clean; // Номер последнего блока AEC перед переходом на сырой вход
    static bool speaker_muted; // Опора уже показала тишину после затухания ответа
    static unsigned bridge_sequences[REPLY_BARGE_BRIDGE_BLOCKS]; // Номер блока по позиции в кольце сырого входа
    unsigned pulled = 0;
    unsigned cleaned;
    bool near_end;
    while (pulled < 4 && SpeechInterrupt_ReadClean(mono, NULL, NULL, &near_end, NULL)) {
        if (!reply_barge_check_at)
            reply_barge_near = (uint16_t)((reply_barge_near << 1) |
                (near_end && Acoustics_Measure(mono, BLOCK).mean >=
                    (volume >= REPLY_CLIP_VOLUME_MIN ? REPLY_BARGE_NEAR_PCM * 3 / 5 : REPLY_BARGE_NEAR_PCM)));
        ++pulled;
    }
    int64_t now = Now();
    if (!reply_barge_check_at) {
        if (!SpeechInterrupt_Triggered())
            return;
        if (now < reply_barge_retry_at || (now < reply_barge_weak_retry_at &&
            __builtin_popcount(reply_barge_near) < REPLY_BARGE_RETRY_NEAR_VOTES)) {
            reply_barge_near = 0;
            SpeechInterrupt_Rearm();
            return;
        }
        if (!history)
            history = heap_caps_malloc((REPLY_BARGE_BLOCKS + REPLY_BARGE_BRIDGE_BLOCKS) * sizeof(*history),
                MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!history) {
            reply_barge_near = 0;
            SpeechInterrupt_Rearm();
            return;
        }
        used = votes = silence = last_clean = 0;
        speaker_muted = false;
        memset(bridge_sequences, 0, sizeof(bridge_sequences));
        while (used < SPEECH_INTERRUPT_REPLY_HISTORY && SpeechInterrupt_Read(history[used], NULL, &last_clean))
            ++used;
        reply_barge_check_at = now;
#ifdef PETBOX_AUDIO_DIAG
        ESP_LOGI("interrupt", "Reply candidate: history=%u near=%u", used, (unsigned)__builtin_popcount(reply_barge_near));
#endif
        return;
    }
    int64_t elapsed = now - reply_barge_check_at;
    // После подтверждения паузы динамик остаётся выключенным до решения по кандидату.
    if (elapsed >= REPLY_BARGE_TAIL_US && speaker_quiet)
        speaker_muted = true;
    pulled = 0;
    while (pulled < 4 && SpeechInterrupt_Read(mono, NULL, &cleaned)) {
        // Пока динамик затихает, продолжение реплики сохраняется после эхоподавления.
        if (!speaker_muted && used < REPLY_BARGE_BLOCKS) {
            memcpy(history[used++], mono, sizeof(mono));
            last_clean = cleaned;
        }
        ++pulled;
    }

    for (unsigned index = 0; index < BLOCK; ++index)
        mono[index] = ((int)input[index * MIC_FRAME_WORDS + MIC_FIRST_SLOT] +
            input[index * MIC_FRAME_WORDS + MIC_SECOND_SLOT]) / 2;
    if (sequence) {
        unsigned slot = sequence % REPLY_BARGE_BRIDGE_BLOCKS;
        memcpy(history[REPLY_BARGE_BLOCKS + slot], mono, sizeof(mono));
        bridge_sequences[slot] = sequence;
    }
    if (!speaker_muted)
        return;
    AcousticBlock_t block = Acoustics_Measure(mono, BLOCK);
    // При громком ответе предусилитель снижен на 6 дБ, пауза различает более тихую речь.
    bool near_voice = volume >= REPLY_CLIP_VOLUME_MIN ? block.mean >= 10 && block.edge >= 3 :
        block.mean >= 16 && block.edge >= 5;
    if (near_voice)
        ++votes;
    silence = near_voice ? 0 : silence + 1;
    if (used < REPLY_BARGE_BLOCKS) {
        // Пока AEC догоняет текущий вход, сырое кольцо сохраняет промежуточные слоги.
        unsigned distance = sequence - last_clean;
        unsigned bridged = 0;
        if (sequence && last_clean && distance > 1 && distance <= REPLY_BARGE_BRIDGE_BLOCKS) {
            for (unsigned age = distance - 1; age && used + 1 < REPLY_BARGE_BLOCKS; --age) {
                unsigned stamp = sequence - age;
                unsigned slot = stamp % REPLY_BARGE_BRIDGE_BLOCKS;
                if (bridge_sequences[slot] == stamp) {
                    memcpy(history[used++], history[REPLY_BARGE_BLOCKS + slot], sizeof(mono));
                    ++bridged;
                }
            }
        }
#ifdef PETBOX_AUDIO_DIAG
        if (last_clean && sequence)
            ESP_LOGI("interrupt", "Reply splice: clean=%u raw=%u bridged=%u", last_clean, sequence, bridged);
#else
        (void)bridged;
#endif
        last_clean = 0;
        memcpy(history[used++], mono, sizeof(mono));
    }

    // Предыстория ускоряет подтверждение, когда в паузе микрофоны ещё слышат речь.
    bool fast = votes >= REPLY_BARGE_FAST_VOTES && near_voice &&
        (block.mean >= REPLY_BARGE_STRONG_PCM || __builtin_popcount(reply_barge_near) >= REPLY_BARGE_NEAR_VOTES);
    unsigned silence_limit = reply_barge_near ? REPLY_BARGE_LOW_VOTE_SILENCE : REPLY_BARGE_WEAK_SILENCE;
    bool weak_silent = !votes && silence >= silence_limit &&
        __builtin_popcount(reply_barge_near) < REPLY_BARGE_RETRY_NEAR_VOTES;
    if (fast || votes >= REPLY_BARGE_VOTES) {
#ifdef PETBOX_AUDIO_DIAG
        ESP_LOGI("interrupt", "Reply confirmed: quiet=%u near=%u mean=%.1f", votes,
            (unsigned)__builtin_popcount(reply_barge_near), (double)block.mean);
#endif
        Stop();
        StartSpeech(true, false, false, false);
        speech_entry_reason = "barge";
        if (state.mode != AUDIO_SPEECH)
            return;
        // Детектор уже подтвердил начало фразы. Захват продолжает её с готовой предысторией.
        memcpy(speech_pcm, history, used * sizeof(*history));
        SpeechSegment_StartBuffered(&speech, used);
        state.speech_status = SPEECH_STATUS_ACTIVE;
        state.speech_ms = used * BLOCK / (RATE / 1000);
        speech_after_us = Now();
        atomic_store_explicit(&reply_barged, true, memory_order_release);
    } else if (elapsed >= REPLY_BARGE_CHECK_US || weak_silent) {
#ifdef PETBOX_AUDIO_DIAG
        ESP_LOGI("interrupt", "Reply rejected: quiet=%u near=%u mean=%.1f", votes,
            (unsigned)__builtin_popcount(reply_barge_near), (double)block.mean);
#endif
        RetryReplyBarge(now);
    }
}

/* Серия насыщенных блоков обоих микрофонов снижает усиление один раз на композицию. */
static void ObserveMusicGain(void)
{
    unsigned clips = 0;
    for (unsigned index = 0; index < BLOCK; ++index) {
        int first = input[index * MIC_FRAME_WORDS + MIC_FIRST_SLOT];
        int second = input[index * MIC_FRAME_WORDS + MIC_SECOND_SLOT];
        if (abs(first) >= MUSIC_GAIN_CLIP_LEVEL || abs(second) >= MUSIC_GAIN_CLIP_LEVEL)
            ++clips;
    }
    music_gain.clips = ((music_gain.clips << 1) | (clips >= MUSIC_GAIN_CLIP_SAMPLES)) &
        ((UINT32_C(1) << MUSIC_GAIN_CLIP_BLOCKS) - 1);
    if (__builtin_popcount(music_gain.clips) >= MUSIC_GAIN_CLIP_VOTES)
        music_gain.pending = true;
}

/* Только сегмент голоса с очищенного входа попадает в командный запрос. */
static void CaptureMusicVoice(CodecRxStamp_t stamp, bool enabled, bool wake_ready,
    bool reply, SpeechInterruptProfile_t profile, unsigned sequence)
{
    if (!enabled) {
#ifdef PETBOX_AUDIO_DIAG
        if (probe_reply_check_at)
            ProbeResumeReply(sequence);
#endif
        if (music_listener) {
            if (music_action_reply.request || music_reply_draining || HostedRecoveryVoicePending())
                ResetMusicListener();
            else
                CancelMusicVoice();
        }
        return;
    }
    bool continuous_wake = SpeechInterrupt_ContinuousWake(profile);
    bool analog_reference = profile == SPEECH_INTERRUPT_PROFILE_ANALOG || profile == SPEECH_INTERRUPT_PROFILE_REPLY;
    unsigned gain = profile == SPEECH_INTERRUPT_PROFILE_WAKE ? MUSIC_WAKE_GAIN_DB :
        analog_reference ? MUSIC_ANALOG_GAIN_DB : MIC_GAIN_MUSIC_DB;
    // На максимуме аналоговый тракт оставляет запас перед насыщением микрофонов.
    if (analog_reference && volume >= REPLY_CLIP_VOLUME_MIN)
        gain = MIC_GAIN_MUSIC_DB;
    bool gain_adaptive = profile == SPEECH_INTERRUPT_PROFILE_ANALOG && volume >= MUSIC_ANALOG_VOLUME_MIN &&
        state.mode == AUDIO_MUSIC && music.radio &&
        (state.music_origin == MUSIC_ORIGIN_YANDEX || state.music_origin == MUSIC_ORIGIN_VK);
#ifdef PETBOX_AUDIO_DIAG
    if (sequence && probe_speech_config.dsp != SPEECH_INTERRUPT_DIAG_PRODUCT_WAKE) {
        gain = probe_speech_config.gain;
        gain_adaptive = false;
    }
#endif
    bool gain_control = gain_adaptive || music_gain.base != 0;
    bool pending_trigger = false;
    if (!gain_adaptive || !music_listener || music_profile != profile || music_gain.base != gain) {
        music_gain.base = gain_adaptive ? gain : 0;
        music_gain.clips = 0;
        music_gain.near_at = 0;
        music_gain.pending = music_gain.reduced = false;
    } else if (!music_gain.reduced && stamp.valid && !state.music_buffering) {
        ObserveMusicGain();
        // Активная реплика и готовый сигнал DSP имеют приоритет перед сменой усиления.
        if (music_gain.pending && !music_phrase && Now() - music_gain.near_at >= MUSIC_GAIN_NEAR_US) {
            pending_trigger = SpeechInterrupt_Triggered();
            if (!pending_trigger) {
                music_gain.pending = false;
                music_gain.reduced = true;
            }
        }
    }
    if (gain_adaptive && music_gain.reduced)
        gain -= MUSIC_GAIN_STEP_DB;
    if (!music_listener || music_profile != profile || (gain_control && music_gain.applied != gain)) {
        if (music_listener) {
            heap_caps_free(music_phrase);
            music_phrase = NULL;
            music_aligned = false;
            music_wake_listening = false;
            WakeWord_Reset();
        }
        music_listener = SpeechInterrupt_Init() && Codec_EchoEnableMusic(&codec, gain);
        if (!music_listener)
            return;
        SpeechInterrupt_Reset();
        music_profile = profile;
        music_gain.applied = gain;
        if (gain_adaptive)
            ESP_LOGI("interrupt", "Music mic gain=%u base=%u clipped=%u", gain, music_gain.base, music_gain.reduced);
    }

    int16_t microphone[BLOCK], microphone_second[BLOCK], reference[BLOCK];
    const int16_t *second = NULL;
    bool aligned = Codec_EchoReference(&codec, stamp, reference);
    bool speaker_quiet = false;
    if (aligned) {
        if (reply && reply_barge_check_at)
            speaker_quiet = Acoustics_Measure(reference, BLOCK).peak == 0;
        unsigned delay = analog_reference ? 0 : MUSIC_VOICE_MIC_DELAY;
        bool need_second = profile != SPEECH_INTERRUPT_PROFILE_SINGLE;
#ifdef PETBOX_AUDIO_DIAG
        bool probing = atomic_load_explicit(&probe_speech, memory_order_relaxed);
        if (probing) {
            if (probe_speech_config.dsp != SPEECH_INTERRUPT_DIAG_PRODUCT_WAKE) {
                delay = ProbeMicDelay();
                analog_reference = probe_speech_config.analog_reference;
            }
            need_second = true;
        }
#endif
        DelayMusicMicrophone(microphone, music_voice_history, delay, MIC_FIRST_SLOT);
        if (need_second) {
            DelayMusicMicrophone(microphone_second, music_voice_second_history, delay, MIC_SECOND_SLOT);
            second = microphone_second;
        }
        if (analog_reference) {
            for (unsigned index = 0; index < BLOCK; ++index) {
                int32_t sample = MUSIC_ANALOG_REF_GAIN * input[index * MIC_FRAME_WORDS + MUSIC_ANALOG_REF_SLOT];
                reference[index] = sample > INT16_MAX ? INT16_MAX : sample < INT16_MIN ? INT16_MIN : (int16_t)sample;
            }
        }
#ifdef PETBOX_AUDIO_DIAG
        if (probing && sequence) {
            ProbeTrack(sequence, PROBE_REF, reference, PROBE_REF_VALID);
            ++probe_report.aligned;
        }
        bool music_trace = !reply && state.mode == AUDIO_MUSIC && music.radio &&
            state.music_origin != MUSIC_ORIGIN_LOCAL && AudioProbe_MusicTraceActive();
        if ((reply || music_trace) && stamp.valid)
            AudioProbe_ReplyTraceReference(stamp.seq, reference);
#endif
        unsigned dsp_sequence = reply && stamp.valid ? stamp.seq : sequence;
#ifdef PETBOX_AUDIO_DIAG
        if (music_trace && stamp.valid)
            dsp_sequence = stamp.seq;
#endif
        aligned = SpeechInterrupt_Feed(microphone, second, reference, dsp_sequence, profile,
            reply && volume >= REPLY_CLIP_VOLUME_MIN, false, gain_adaptive);
    }
    if (!aligned) {
#ifdef PETBOX_AUDIO_DIAG
        if (probe_reply_check_at)
            ProbeResumeReply(sequence);
#endif
        if (music_aligned) {
            SpeechInterrupt_Reset();
            WakeWord_Reset();
            heap_caps_free(music_phrase);
            music_phrase = NULL;
        }
        music_aligned = false;
        if (reply && reply_barge_check_at)
            PollReplyBarge(speaker_quiet, stamp.valid ? stamp.seq : 0);
        return;
    }
    music_aligned = true;
#ifdef PETBOX_AUDIO_DIAG
    if (atomic_load_explicit(&probe_speech, memory_order_relaxed) && probe_mode == PROBE_REPLY) {
        bool voice = SpeechInterrupt_Triggered();
        bool confirm = probe_speech_config.dsp == SPEECH_INTERRUPT_DIAG_REPLY_CONFIRM;
        if (confirm)
            voice = sequence && ProbeConfirmReply(sequence, voice, reference);
        unsigned accepted_sequence;
        while (SpeechInterrupt_Read(mono, NULL, &accepted_sequence)) {
            if (confirm) {
                if (!probe_reply_first_clean)
                    probe_reply_first_clean = accepted_sequence;
            } else if (voice)
                ProbeTrack(accepted_sequence, PROBE_REQUEST_PCM, mono, PROBE_REQUEST_VALID);
        }
        if (voice) {
            ++probe_report.requests;
            probe_reply_cut = confirm ? probe_reply_check_at : sequence;
            if (confirm)
                ProbeKeepConfirmedReply(sequence);
            ESP_LOGI("interrupt", "Probe stop_ms=%u", (unsigned)((Now() - probe_start_us) / 1000));
            Stop();
            CancelMusicVoice();
        }
        return;
    }
#endif
    if (reply) {
        PollReplyBarge(speaker_quiet, stamp.valid ? stamp.seq : 0);
        return;
    }
    if (!music_phrase && (pending_trigger || SpeechInterrupt_Triggered())) {
        music_phrase = heap_caps_malloc(MUSIC_VOICE_BLOCKS * BLOCK * sizeof(*music_phrase), MALLOC_CAP_SPIRAM);
        music_phrase_blocks = music_phrase_tail = music_wake_blocks = 0;
        bool reset_wake = !continuous_wake;
#ifdef PETBOX_AUDIO_DIAG
        if (atomic_load_explicit(&probe_speech, memory_order_relaxed) && probe_speech_config.continuous &&
            probe_speech_config.dsp != SPEECH_INTERRUPT_DIAG_PRODUCT_WAKE)
            reset_wake = false;
#endif
        if (reset_wake)
            WakeWord_Reset();
        if (!music_phrase)
            SpeechInterrupt_Reset();
    }
    bool has_speech;
    bool complete = false;
    unsigned clean_sequence;
    while (music_phrase && !complete && SpeechInterrupt_Read(mono, &has_speech, &clean_sequence)) {
#ifdef PETBOX_AUDIO_DIAG
        music_phrase_sequence[music_phrase_blocks] = clean_sequence;
#endif
        memcpy(music_phrase + music_phrase_blocks * BLOCK, mono, sizeof(mono));
        ++music_phrase_blocks;
        music_phrase_tail = has_speech ? 0 : music_phrase_tail + 1;
        complete = music_phrase_blocks == MUSIC_VOICE_BLOCKS || music_phrase_tail >= MUSIC_VOICE_TAIL_BLOCKS;
    }

    // В начале AEC отдаёт предысторию одним пакетом. WakeNet догоняет её без перегрузки очереди.
    bool wake = continuous_wake ? MusicWakeClean(wake_ready, analog_reference) : wake_ready && WakeWord_Feed(NULL, 0);
    if (wake_ready && !continuous_wake && music_phrase) {
        unsigned end = music_wake_blocks + 2;
        if (end > music_phrase_blocks)
            end = music_phrase_blocks;
        while (!wake && music_wake_blocks < end) {
            wake = WakeWord_Feed(music_phrase + music_wake_blocks * BLOCK, BLOCK);
#ifdef PETBOX_AUDIO_DIAG
            if (!wake)
                ProbeTrack(music_phrase_sequence[music_wake_blocks], PROBE_WAKE_PCM,
                    music_phrase + music_wake_blocks * BLOCK, PROBE_WAKE_VALID);
#endif
            ++music_wake_blocks;
        }
    }
    if (wake) {
        heap_caps_free(music_phrase);
        music_phrase = NULL;
        if (analog_reference)
            SpeechInterrupt_Rearm();
        else
            SpeechInterrupt_Reset();
#ifdef PETBOX_AUDIO_DIAG
        if (atomic_load_explicit(&probe_speech, memory_order_relaxed)) {
            ProbeWakeDetected();
            return;
        }
#endif
        atomic_store_explicit(&wake_detected, true, memory_order_release);
    } else if (complete) {
        if (++music_voice_serial >= INT32_MAX)
            music_voice_serial = UINT32_C(0x40000000);
        unsigned frames = (music_phrase_blocks - music_phrase_tail / 2) * BLOCK;
#ifdef PETBOX_AUDIO_DIAG
        ESP_LOGI("voice_latency", "music_capture_ready_ms=%u audio_ms=%u", (unsigned)(Now() / 1000),
            (unsigned)(frames * 1000 / RATE));
        if (atomic_load_explicit(&probe_speech, memory_order_relaxed)) {
            ++probe_report.requests;
            for (unsigned index = 0; index < frames / BLOCK; ++index)
                ProbeTrack(music_phrase_sequence[index], PROBE_REQUEST_PCM, music_phrase + index * BLOCK, PROBE_REQUEST_VALID);
            if (probe_speech_config.dsp == SPEECH_INTERRUPT_DIAG_ECHO_EVIDENCE && frames)
                SpeechInterrupt_DiagEchoScore(music_phrase_sequence[0], music_phrase_sequence[frames / BLOCK - 1]);
            heap_caps_free(music_phrase);
        } else
#endif
        if (SpeechGateway_Music(speech_url, speech_ca, speech_key, music_voice_serial, music_phrase, frames))
            state.music_command_request = music_voice_serial;
        else
            heap_caps_free(music_phrase);
        music_phrase = NULL;
        bool rearm = profile != SPEECH_INTERRUPT_PROFILE_SINGLE;
#ifdef PETBOX_AUDIO_DIAG
        if (atomic_load_explicit(&probe_speech, memory_order_relaxed) &&
            probe_speech_config.dsp != SPEECH_INTERRUPT_DIAG_PRODUCT_WAKE &&
            (probe_speech_config.continuous || probe_speech_config.dsp == SPEECH_INTERRUPT_DIAG_REFERENCE_TRACKING ||
                probe_speech_config.dsp == SPEECH_INTERRUPT_DIAG_FITTED_TRACKING ||
                probe_speech_config.dsp == SPEECH_INTERRUPT_DIAG_FITTED_VADNET ||
                probe_speech_config.dsp == SPEECH_INTERRUPT_DIAG_SPECTRUM ||
                probe_speech_config.dsp == SPEECH_INTERRUPT_DIAG_ECHO_EVIDENCE))
            rearm = true;
#endif
        if (rearm)
            SpeechInterrupt_Rearm();
        else
            SpeechInterrupt_Reset();
    }
}
#endif

/* Обслуживает источник блоками по 10 мс */
static void PlayBlock(void)
{
    bool ended = false, failed = false;
    bool track_fade = volume && voice.pcm && voice.loop && voice.ending && sound == SOUND_GIGGLE &&
        voice.release == voice.release_total;
    unsigned count;
#ifdef PETBOX_AUDIO_DIAG
    if (atomic_load_explicit(&probe_speech, memory_order_relaxed) && probe_speech_config.track_pcm &&
        ((probe_mode == PROBE_MUSIC && state.mode == AUDIO_MUSIC) || probe_reply_playing)) {
        count = BLOCK;
        if (probe_mode == PROBE_REPLY && total - position < count)
            count = total - position;
        for (unsigned index = 0; index < count; ++index) {
            if (position >= probe_speech_config.track_frames)
                position = 0;
            mono[index] = probe_speech_config.track_pcm[position++];
        }
        ended = probe_mode == PROBE_REPLY && position >= total;
    } else
#endif
    if (voice.pcm) {
        count = PetVoice_Read(&voice, mono, BLOCK);
        ended = !voice.pcm;
    } else if (speech_reply_pcm) {
        count = SpeechGateway_ReadPcm(speech_reply_pcm, mono, BLOCK, &ended, &failed);
        position += count;
#ifdef PETBOX_AUDIO_DIAG
        if (!count && !ended && !failed)
            ++reply_underrun_blocks;
#endif
    } else if (speech_reply_request == WELCOME_VOICE_REQUEST && speech_reply_buffer) {
        count = total - position;
        if (count > BLOCK)
            count = BLOCK;
        memcpy(mono, (const int16_t *)speech_reply_buffer + position, count * sizeof(*mono));
        position += count;
        ended = position == total;
    } else if (music.radio) {
        count = RadioPlayback_Read(&station, mono, BLOCK, Now(), &ended, &failed);
        position += count;
        // Преждевременный конец конечного сетевого файла отличается от штатного конца.
        if (ended && state.music_origin != MUSIC_ORIGIN_LOCAL && hosted_selection.duration_s &&
            position / RATE + (uint64_t)hosted_selection.position_s + MUSIC_END_TOLERANCE_S < hosted_selection.duration_s) {
            if (!failed)
                ESP_LOGW("music", "Decoded audio ended before track duration");
            failed = true;
        }
    } else if (music.mp3) {
        count = Mp3Source_Read(music.mp3, mono, BLOCK, &ended, &failed);
    } else if (music.wav) {
        count = WavSource_Read(music.wav, mono, BLOCK, &ended, &failed);
    } else {
        count = total - position;
        if (count > BLOCK)
            count = BLOCK;
        if (stream) {
#ifdef PETBOX_AUDIO_DIAG
            int64_t file_at = Now();
#endif
            size_t read = fread(mono, sizeof(*mono), count, stream);
#ifdef PETBOX_AUDIO_DIAG
            unsigned elapsed = Now() - file_at;
            if (elapsed > file_read_us)
                file_read_us = elapsed;
#endif
            if (read != count) {
                FinishPlayback(true);
                return;
            }
        }
        else if (state.mode == AUDIO_REPLAY)
            memcpy(mono, replay_samples + position, count * sizeof(*mono));
        else {
            for (unsigned index = 0; index < count; ++index)
                mono[index] = Tone(sound, position + index, total);
        }
        position += count;
        ended = position == total;
    }
    if (!count && (ended || failed)) {
        FinishPlayback(failed);
        return;
    }
    state.music_buffering = music.radio && !count;
#ifdef PETBOX_AUDIO_DIAG
    if (music.radio && state.mode == AUDIO_MUSIC && count && !music_latency_pcm_logged) {
        music_latency_pcm_logged = true;
        ESP_LOGI("music_latency", "t_us=%lld event=decoded_pcm_first samples=%u",
            (long long)Now(), count);
    }
#endif
    if (state.mode == AUDIO_REPLAY && state.message_status != AUDIO_MESSAGE_PLAYING)
        LevelReplay(count);
    /* Неполный хвост дополняется тишиной перед анализом уровня */
    memset(mono + count, 0, (BLOCK - count) * sizeof(*mono));
    AcousticBlock_t measured = Acoustics_Measure(mono, BLOCK);
    Analyze(measured, false);
    bool output_failed = !WritePlayback(mono, track_fade || (speech_reply_request && count));
    if (speech_reply_request == WELCOME_VOICE_REQUEST && !output_failed) {
        welcome_frames_written += count;
        welcome_weight_written += WelcomeVoiceWeight(mono, count);
        ++welcome_blocks;
        welcome_weight_history[welcome_blocks % WELCOME_WEIGHT_SLOTS] = welcome_weight_written;
        if (welcome_frames_written > CODEC_DMA_WINDOW_FRAMES && welcome_weight_total) {
            state.welcome_voice_played = welcome_frames_written - CODEC_DMA_WINDOW_FRAMES;
            unsigned completed = state.welcome_voice_played / BLOCK;
            uint32_t weight = welcome_weight_history[completed % WELCOME_WEIGHT_SLOTS];
            state.welcome_voice_symbols = weight * welcome_symbol_total / welcome_weight_total;
        }
    }
#ifdef PETBOX_AUDIO_DIAG
    if (music.radio && state.mode == AUDIO_MUSIC && count && !output_failed && !music_latency_write_logged) {
        music_latency_write_logged = true;
        ESP_LOGI("music_latency", "t_us=%lld event=write_playback_first samples=%u",
            (long long)Now(), count);
    }
    if (startup_chime && count && !output_failed) {
        if (!startup_chime_frames)
            ESP_LOGI("startup_audio", "sound=%u first_i2s_ms=%u volume=%u", (unsigned)startup_chime,
                (unsigned)(Now() / 1000), (unsigned)volume);
        startup_chime_frames += count;
        if (ended && !failed)
            ESP_LOGI("startup_audio", "sound=%u last_i2s_ms=%u frames=%u", (unsigned)startup_chime,
                (unsigned)(Now() / 1000), startup_chime_frames);
    }
    if (speech_reply_pcm && count && position == count && !output_failed)
        ESP_LOGI("voice_latency", "first_i2s_ms=%u", (unsigned)(Now() / 1000));
#endif
    if (state.mode == AUDIO_MUSIC && count && !output_failed && !failed)
        voice_music_starting = false;
    if (state.mode == AUDIO_MUSIC && output_failed)
        ESP_LOGW("music", "PCM output failed: tx_errors=%u partial=%u max_wait_us=%u",
            (unsigned)codec.tx_io.errors, (unsigned)codec.tx_io.partial, (unsigned)codec.tx_io.wait_max_us);
    state.error = output_failed || failed;
    if (state.message_status == AUDIO_MESSAGE_PLAYING && output_failed)
        state.message_error_reason = AUDIO_MESSAGE_ERROR_UNAVAILABLE;
    if (state.mode == AUDIO_MUSIC && !state.error) {
        int64_t now_ms = Now() / 1000;
        if (measured.mean >= DANCE_SIGNAL_MIN)
            music_signal_ms = now_ms;
        if (MusicBeat_Update(&music_beat, mono, count, now_ms)) {
            /* Плата выдает начало блока примерно через половину его длительности. */
            const unsigned lead_ms = BLOCK * 1000 / (2 * RATE);
            state.music_beat_ms = music_beat.last_ms + lead_ms;
        }
        /* Прежняя сетка продолжает покачивание во время короткой потери захвата. */
        if (now_ms - music_signal_ms >= DANCE_SILENCE_MS ||
            (!music_beat.period_ms && now_ms - state.music_beat_ms >= DANCE_HOLD_MS)) {
            state.music_beat_ms = 0;
            state.music_period_ms = 0;
        } else if (music_beat.period_ms && state.music_beat_ms) {
            state.music_period_ms = music_beat.period_ms;
        }
    }
    if (state.speech_reply || state.speech_playing || state.message_status == AUDIO_MESSAGE_PLAYING)
        state.speech_output_level = state.error ? 0 : measured.peak * volume / 32768;
    if (ended || state.error)
        FinishPlayback(state.error);
}

#ifdef PETBOX_AUDIO_DIAG
bool Audio_ProbeStart(ProbeMode_t mode, int16_t *raw, unsigned seconds, ProbeSpeechConfig_t config)
{
    if (atomic_load_explicit(&probe_state, memory_order_acquire) != PROBE_IDLE)
        return false;
    probe_mode = mode;
    probe_raw = raw;
    probe_seconds = seconds;
    probe_speech_config = config;
    atomic_store_explicit(&probe_state, PROBE_PENDING, memory_order_release);
    return true;
}

bool Audio_ProbeResult(ProbeReport_t *report)
{
    if (atomic_load_explicit(&probe_state, memory_order_acquire) != PROBE_DONE)
        return false;
    *report = probe_report;
    atomic_store_explicit(&probe_state, PROBE_IDLE, memory_order_release);
    return true;
}

static void StartSpeechProbe(void)
{
    probe_report = (ProbeReport_t){0};
    codec.rx_io = (CodecIo_t){0};
    codec.tx_io = (CodecIo_t){0};
    codec.rx_at_us = codec.tx_at_us = 0;
#ifdef MUSIC_VOICE_ENABLED
    SpeechInterrupt_DiagCounters(&probe_report.dsp_resets, &probe_report.dsp_overflows);
#endif
    WakeWord_DiagCounters(&probe_report.wake_resets, &probe_report.wake_overflows);
    probe_report.rx_overruns = codec.rx_overruns;
    probe_report.rx_lost = codec.rx_lost_frames;
    probe_report.tx_queue = codec.tx_queue_full;
    probe_blocks = 0;
    probe_reply_cut = 0;
    probe_reply_check_at = 0;
    probe_reply_retry_after = 0;
    probe_wake_next = 0;
    probe_drain_blocks = 0;
    probe_volume = volume;
    probe_origin = state.music_origin;
    volume = probe_speech_config.volume;
    probe_start_us = Now();
    for (unsigned core = 0; core < 2; ++core)
        probe_idle_us[core] = ulTaskGetIdleRunTimeCounterForCore(core);
#ifdef PETBOX_SILENT_DIAG
    if (probe_mode == PROBE_GATEWAY_INPUT || probe_mode == PROBE_GATEWAY_STREAM_INPUT ||
        probe_mode == PROBE_MUSIC_COMMAND_INPUT) {
        bool background = probe_mode == PROBE_MUSIC_COMMAND_INPUT;
        bool streaming = probe_mode == PROBE_GATEWAY_STREAM_INPUT;
        unsigned frames = probe_speech_config.track_frames;
        int16_t *pcm = streaming ? NULL : heap_caps_malloc(frames * sizeof(*pcm), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        uint32_t request = background ? ++music_voice_serial : ++probe_gateway_serial;
        bool sent = false;
        if (streaming && AudioIdle()) {
            SpeechGateway_EndConversation();
            sent = SpeechGateway_BeginStream(speech_url, speech_ca, speech_key, request, "followup");
        } else if (pcm) {
            memcpy(pcm, probe_speech_config.track_pcm, frames * sizeof(*pcm));
            if (background && state.mode == AUDIO_MUSIC && !ActionVoiceBusy() &&
                (!probe_speech_config.force_hosted_recovery || (music.radio && state.music_origin != MUSIC_ORIGIN_LOCAL)))
                sent = SpeechGateway_Music(speech_url, speech_ca, speech_key, request, pcm, frames);
            else if (!background && AudioIdle()) {
                SpeechGateway_EndConversation();
                sent = SpeechGateway_Start(speech_url, speech_ca, speech_key, request, pcm, 0, frames,
                    SPEECH_MESSAGE_AUTO, "manual");
            }
        }
        if (!sent) {
            heap_caps_free(pcm);
            volume = probe_volume;
            atomic_store_explicit(&probe_state, PROBE_DONE, memory_order_release);
            ESP_LOGW("voice_probe", "Digital request rejected");
            return;
        }
        if (background)
            state.music_command_request = request;
        else {
            state.speech_request = request;
            state.speech_sent = true;
            state.speech_status = SPEECH_STATUS_SENDING;
        }
        probe_gateway_request = request;
        probe_gateway_offset = 0;
        probe_gateway_idle_at = 0;
        probe_report.requests = 1;
        probe_blocks = frames / BLOCK;
        ESP_LOGI("voice_probe", "Digital request=%u begin_ms=%u background=%u", (unsigned)request,
            (unsigned)(probe_start_us / 1000), (unsigned)background);
        atomic_store_explicit(&probe_state, PROBE_RUNNING, memory_order_release);
        // Диагностический обрыв использует штатный путь восстановления без записи микрофона.
        if (probe_speech_config.force_hosted_recovery) {
            station.transport_failed = true;
            ESP_LOGI("voice_probe", "Digital music transport interruption request=%u", (unsigned)request);
            FinishPlayback(true);
        }
        return;
    }
#endif
    atomic_store_explicit(&probe_speech, true, memory_order_release);
    WakeWord_Reset();
    atomic_store_explicit(&wake_detected, false, memory_order_release);
    if (probe_mode == PROBE_MUSIC || probe_mode == PROBE_REPLY) {
#ifdef MUSIC_VOICE_ENABLED
        bool confirm = probe_speech_config.dsp == SPEECH_INTERRUPT_DIAG_REPLY_CONFIRM;
        SpeechInterruptDiagMode_t mode = probe_speech_config.dsp;
        if (confirm)
            mode = SPEECH_INTERRUPT_DIAG_WIDE_FIR_SENSITIVE;
        else if (mode == SPEECH_INTERRUPT_DIAG_PRODUCT_WAKE)
            mode = SPEECH_INTERRUPT_DIAG_FIRST;
        SpeechInterrupt_SetDiagMode(mode);
        unsigned votes = probe_speech_config.votes;
        SpeechInterrupt_SetDiagDetection(confirm && !votes ? 3 : votes, probe_speech_config.pause_gate,
            probe_mode == PROBE_REPLY, ProbeMicDelay());
#endif
        if (state.mode == AUDIO_QUIET) {
            if (probe_mode == PROBE_MUSIC) {
                SelectMusicOrigin(MUSIC_ORIGIN_LOCAL);
                StopMusic();
            }
            if (probe_speech_config.track_pcm) {
                StartTone(SOUND_MELODY);
                total = probe_speech_config.track_frames;
                if (probe_mode == PROBE_REPLY) {
                    sound = SOUND_NONE;
                    state.mode = AUDIO_EFFECT;
                    state.speech_reply = true;
                    probe_reply_playing = true;
                }
            } else
                StartSelectedMusic();
        }
        probe_report.track = selected;
    }
    atomic_store_explicit(&probe_state, PROBE_RUNNING, memory_order_release);
}

static void FinishSpeechProbe(void)
{
    portENTER_CRITICAL(&probe_lock);
    probe_first = 0;
    portEXIT_CRITICAL(&probe_lock);
    if (probe_mode == PROBE_MUSIC) {
        StopMusic();
        SelectMusicOrigin(probe_origin);
    } else if (probe_reply_playing)
        Stop();
    if (probe_mode == PROBE_MUSIC || probe_mode == PROBE_REPLY) {
#ifdef MUSIC_VOICE_ENABLED
        CancelMusicVoice();
        SpeechInterrupt_SetDiagMode(SPEECH_INTERRUPT_DIAG_FIRST);
        SpeechInterrupt_SetDiagDetection(0, false, false, MUSIC_VOICE_MIC_DELAY);
#endif
    }
    volume = probe_volume;
    WakeWord_Reset();
    quiet_until = Now() + 350000;
    atomic_store_explicit(&probe_speech, false, memory_order_release);
    probe_report.rx = codec.rx_io;
    probe_report.tx = codec.tx_io;
    probe_report.rx_overruns = codec.rx_overruns - probe_report.rx_overruns;
    probe_report.rx_lost = codec.rx_lost_frames - probe_report.rx_lost;
    probe_report.tx_queue = codec.tx_queue_full - probe_report.tx_queue;
    unsigned resets, overflows;
#ifdef MUSIC_VOICE_ENABLED
    SpeechInterrupt_DiagCounters(&resets, &overflows);
    probe_report.dsp_resets = resets - probe_report.dsp_resets;
    probe_report.dsp_overflows = overflows - probe_report.dsp_overflows;
#endif
    WakeWord_DiagCounters(&resets, &overflows);
    probe_report.wake_resets = resets - probe_report.wake_resets;
    probe_report.wake_overflows = overflows - probe_report.wake_overflows;
    probe_report.frames = probe_blocks * BLOCK;
    probe_report.elapsed_us = Now() - probe_start_us;
    for (unsigned core = 0; core < 2 && probe_report.elapsed_us; ++core) {
        uint32_t idle = ulTaskGetIdleRunTimeCounterForCore(core) - probe_idle_us[core];
        if (idle < probe_report.elapsed_us)
            probe_report.cpu_load[core] = 100 - 100 * idle / probe_report.elapsed_us;
    }
    probe_report.ram = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    probe_report.psram = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
    atomic_store_explicit(&probe_state, PROBE_DONE, memory_order_release);
}

#ifdef PETBOX_SILENT_DIAG
/* Сетевой поток и физический I2S остаются штатными, усилитель отключён. */
static void PollGatewayProbe(void)
{
    uint32_t request = probe_gateway_request;
    if (!request)
        return;
    bool background = probe_mode == PROBE_MUSIC_COMMAND_INPUT;
    bool complete = (background ? state.music_reply_completed : state.speech_reply_completed) == request;
    bool failed = (background ? state.music_reply_failed : state.speech_reply_failed) == request;
    if (probe_mode == PROBE_GATEWAY_STREAM_INPUT && probe_gateway_offset < probe_speech_config.track_frames) {
        unsigned remaining = probe_speech_config.track_frames - probe_gateway_offset;
        unsigned count = remaining < BLOCK ? remaining : BLOCK;
        if (SpeechGateway_FeedStream(request, probe_speech_config.track_pcm + probe_gateway_offset, count)) {
            probe_gateway_offset += count;
            if (probe_gateway_offset == probe_speech_config.track_frames) {
                SpeechGateway_EndStream(request);
                ESP_LOGI("voice_probe", "Digital request=%u input_end_ms=%u", (unsigned)request, (unsigned)(Now() / 1000));
            }
        } else
            failed = true;
    }
    // Ответ без аудио завершает сетевой обмен; очередь результата получает время на обработку.
    bool playing = background ? music_action_reply.stream || music_reply_draining :
        state.speech_reply || speech_reply_request || speech_reply_draining;
    if (!SpeechGateway_Busy() && !playing) {
        if (!probe_gateway_idle_at)
            probe_gateway_idle_at = Now();
        else if (Now() - probe_gateway_idle_at >= 200000)
            failed = true;
    } else
        probe_gateway_idle_at = 0;
    if (!complete && !failed && Now() - probe_start_us < 45 * INT64_C(1000000))
        return;
    if (!complete) {
        SpeechGateway_Cancel(request);
        if (background)
            CancelMusicVoice();
        else
            CancelSpeech();
    }
    if (!background) {
        state.speech_status = SPEECH_STATUS_IDLE;
        state.speech_sent = false;
        SpeechGateway_EndConversation();
    }
    ESP_LOGI("voice_probe", "Digital request=%u finished=%u elapsed_ms=%u", (unsigned)request,
        (unsigned)complete, (unsigned)((Now() - probe_start_us) / 1000));
    probe_gateway_request = 0;
    FinishSpeechProbe();
}
#endif

/* AFE формирует более длинный первый кадр и заполняет очередь после запуска. */
static unsigned ProbeDrainLimit(void)
{
    return SpeechInterrupt_DiagUsesAfe(probe_speech_config.dsp) ? 32 : 12;
}

static unsigned ProbeSpeechInput(void)
{
    if (!atomic_load_explicit(&probe_speech, memory_order_relaxed))
        return 0;
    if (Now() - probe_start_us >= (probe_seconds + 2) * INT64_C(1000000)) {
        FinishSpeechProbe();
        return 0;
    }
    if (probe_blocks == probe_seconds * RATE / BLOCK) {
        // Очередь DSP и неполный кадр AEC завершаются на следующих штатных блоках.
        if (probe_mode != PROBE_MUSIC || ++probe_drain_blocks > ProbeDrainLimit())
            FinishSpeechProbe();
        return 0;
    }
    if (!++probe_sequence)
        ++probe_sequence;
    int16_t *target = ProbeSpeechBlock(probe_blocks);
    if (!probe_speech_config.counts_only) {
        for (unsigned index = 0; index < BLOCK; ++index) {
            target[index * PROBE_SPEECH_CHANNELS + PROBE_MIC1] = input[index * MIC_FRAME_WORDS + MIC_FIRST_SLOT];
            target[index * PROBE_SPEECH_CHANNELS + PROBE_MIC2] = input[index * MIC_FRAME_WORDS + MIC_SECOND_SLOT];
        }
    }
    portENTER_CRITICAL(&probe_lock);
    target[PROBE_FLAGS] = 0;
    if (!probe_blocks)
        probe_first = probe_sequence;
    ++probe_blocks;
    portEXIT_CRITICAL(&probe_lock);
    return probe_sequence;
}

/* Непрерывная проба использует те же очищенные блоки, которые пишет DSP. */
static void ProbeWakeContinuous(void)
{
    if (WakeWord_Feed(NULL, 0))
        ProbeWakeDetected();
    for (unsigned count = 0; count < 4 && probe_wake_next < probe_blocks; ++count) {
        int16_t samples[BLOCK];
        unsigned block = probe_wake_next;
        const int16_t *source = ProbeSpeechBlock(block);
        portENTER_CRITICAL(&probe_lock);
        bool clean = (!probe_speech_config.counts_only || probe_blocks - block <= PROBE_RING_BLOCKS) &&
            (source[PROBE_FLAGS] & PROBE_CLEAN_VALID);
        if (clean) {
            for (unsigned index = 0; index < BLOCK; ++index)
                samples[index] = source[index * PROBE_SPEECH_CHANNELS + PROBE_CLEAN];
        }
        portEXIT_CRITICAL(&probe_lock);
        if (!clean && probe_blocks + probe_drain_blocks - block <= ProbeDrainLimit())
            break;
        ++probe_wake_next;
        if (!clean) {
            WakeWord_Reset();
            continue;
        }
        if (WakeWord_Feed(samples, BLOCK))
            ProbeWakeDetected();
        else
            ProbeTrack(probe_first + block, PROBE_WAKE_PCM, samples, PROBE_WAKE_VALID);
    }
}

/* Исходные слоты идут в PSRAM без сведения и записи на SD */
static void RunProbe(void)
{
    unsigned limit = probe_seconds * RATE;
    unsigned received = 0;
    uint32_t overruns = 0, lost = 0, tx_queue = 0, tx_zero = 0;
    int64_t start = Now();
    if (probe_mode != PROBE_STATS && state.mode == AUDIO_QUIET) {
        codec.rx_io = (CodecIo_t){0};
        codec.tx_io = (CodecIo_t){0};
        codec.rx_at_us = codec.tx_at_us = 0;
        overruns = codec.rx_overruns;
        lost = codec.rx_lost_frames;
        tx_queue = codec.tx_queue_full;
        tx_zero = codec.tx_zero_blocks;
        if (probe_mode != PROBE_RAW) {
            /* Половина периода отсчета сохраняет ненулевые контрольные позиции DMA */
            for (unsigned index = 0; index < BLOCK; ++index) {
                int32_t sample = 3500 * sinf((index % 40 + 0.5f) * 0.157079633f);
                output[2 * index] = output[2 * index + 1] = sample * 65536;
            }
        }
        while (received < limit) {
            if (probe_mode != PROBE_TONE &&
                !Codec_Read(&codec, probe_raw + received * MIC_FRAME_WORDS))
                break;
            if (probe_mode != PROBE_RAW) {
                if (received == RATE / 5)
                    codec.tx_probe = true;
                if (!Codec_Write(&codec, output))
                    break;
            }
            received += BLOCK;
        }
        codec.tx_probe = false;
        quiet_until = Now() + 350000;
    }
    probe_report = (ProbeReport_t){ .rx = codec.rx_io, .tx = codec.tx_io,
        .rx_overruns = codec.rx_overruns - overruns, .rx_lost = codec.rx_lost_frames - lost,
        .tx_queue = codec.tx_queue_full - tx_queue, .tx_zero = codec.tx_zero_blocks - tx_zero,
        .file_read_us = file_read_us, .file_write_us = file_write_us, .frames = received,
        .elapsed_us = Now() - start };
    atomic_store_explicit(&probe_state, PROBE_DONE, memory_order_release);
}
#endif

/* Полный список меняется только при добавлении или удалении файла. */
static void PublishMusicCatalog(void)
{
    bool playing = state.mode == AUDIO_MUSIC;
    if (!music_catalog || (music_catalog->generation == track_generation && music_catalog->selected == selected &&
        music_catalog->order == state.play_order && music_catalog->playing == playing &&
        music_catalog->origin == state.music_origin) ||
        xSemaphoreTake(music_catalog_lock, 0) != pdTRUE)
        return;
    if (music_catalog->generation != track_generation) {
        memset(music_catalog->titles, 0, sizeof(music_catalog->titles));
        music_catalog->count = track_count + 1;
        for (unsigned index = 0; index < music_catalog->count; ++index)
            CopyTrackTitle(index, music_catalog->titles[index]);
        music_catalog->generation = track_generation;
    }
    music_catalog->selected = selected;
    music_catalog->order = state.play_order;
    music_catalog->playing = playing;
    music_catalog->origin = state.music_origin;
    xSemaphoreGive(music_catalog_lock);
}

/* Номер композиции публикуется вместе с ее названием и состоянием */
static void PublishAudio(void)
{
    state.welcome_voice_busy = atomic_load(&welcome_voice_busy);
    state.welcome_voice_playing = speech_reply_request == WELCOME_VOICE_REQUEST;
    state.speech_action_pending = ActionVoiceBusy() || music_start_pending || voice_music_starting || speech_reply_draining;
    state.giggle_sustained = volume && ((voice.pcm && voice.loop && !voice.ending && sound == SOUND_GIGGLE) ||
        (!dialogue_purr_output && !speech_reply_request && !speech_reply_draining && Codec_OutputPending(&codec)));
    const MusicSource_t *source = state.music_paused ? &paused_music.source : &music;
    bool service = state.music_origin != MUSIC_ORIGIN_LOCAL;
    state.music_seekable = service ?
        hosted_selection.seekable && (state.music_paused || state.mode == AUDIO_MUSIC) :
        (paused_music.active || state.mode == AUDIO_MUSIC) &&
            !source->radio && (!source->mp3 || Mp3Source_CanSeek(source->mp3));
    state.music_seeking = Mp3Source_Seeking(source->mp3);
    uint64_t elapsed = 0, duration = 0; // Позиция и длина в отсчетах на 16 кГц
    if (paused_music.active || state.mode == AUDIO_MUSIC) {
        if (source->mp3) {
            elapsed = Mp3Source_Position(source->mp3);
            duration = Mp3Source_Duration(source->mp3);
        } else if (source->wav) {
            elapsed = WavSource_Position(source->wav);
            duration = WavSource_Duration(source->wav);
        } else {
            elapsed = state.music_paused ? paused_music.position : position;
            if (!source->radio)
                duration = state.music_paused ? paused_music.total : total;
            else if (state.music_origin != MUSIC_ORIGIN_LOCAL)
                duration = (uint64_t)hosted_selection.duration_s * RATE;
        }
    }
    // Метаданные выбранной композиции сохраняют шкалу до открытия аудиопотока.
    if (service && (HostedSelectionKnown() || state.mode == AUDIO_MUSIC || state.music_paused)) {
        if (state.mode == AUDIO_MUSIC || state.music_paused)
            elapsed += (uint64_t)hosted_selection.position_s * RATE;
        if (!duration)
            duration = (uint64_t)hosted_selection.duration_s * RATE;
    }
    if (service && hosted_recovery.held) {
        elapsed = (uint64_t)hosted_recovery.cursor * RATE;
        duration = (uint64_t)hosted_selection.duration_s * RATE;
    }
    state.music_duration_s = (duration + RATE - 1) / RATE;
    state.music_elapsed_s = elapsed / RATE;
    if (state.music_duration_s && state.music_elapsed_s > state.music_duration_s)
        state.music_elapsed_s = state.music_duration_s;
    state.music_service_selected = HostedSelectionKnown() ||
        (service && (state.mode == AUDIO_MUSIC || state.music_paused));
    state.music_selection_revision = service && state.music_service_selected ? hosted_selection.revision : 0;
    state.music_cover_revision = service && state.music_service_selected ? hosted_selection.cover_revision : 0;
    if (service && !state.music_service_selected)
        state.title[0] = '\0';
    state.track_number = service ? state.music_service_selected : selected + 1;
    state.track_total = service ? state.music_service_selected : track_count + 1;
    state.track_generation = track_generation;
    PublishMusicCatalog();
    xQueueOverwrite(snapshots, &state);
}

/* Обе физические микрофонные дорожки занимают позиции 1 и 3 формата RMNM */
/* Поллинг не читает и не пишет карту во время вывода очередного блока PCM. */
static void PollMessageArchive(void)
{
    AudioMessageDeletion_t deletion = {0};
    if (xQueueReceive(message_delete_jobs, deletion.id, 0) == pdTRUE) {
        MessageArchiveResult_t result = state.card ? MessageStorage_Delete(message_directory, deletion.id) : MESSAGE_ARCHIVE_IO;
        deletion.removed = result == MESSAGE_ARCHIVE_OK || result == MESSAGE_ARCHIVE_DELETED;
        if (message_history_cache)
            message_history_cache->ready = false;
        if (deletion.removed) {
            AudioMessageIncoming_t pending;
            if (xQueuePeek(message_unheard, &pending, 0) == pdTRUE && !strcmp(pending.entry.id, deletion.id))
                xQueueReceive(message_unheard, &pending, 0);
        }
        xQueueOverwrite(message_delete_results, &deletion);
    }
    MessageHistoryRequest_t history;
    if (xQueueReceive(message_history_jobs, &history, 0) == pdTRUE) {
        if (state.card && message_history_cache && message_history_cache->ready &&
                message_history_cache->before.sequence == history.before.sequence &&
                message_history_cache->before.created_at == history.before.created_at) {
            message_history_cache->serial = history.serial;
            xQueueOverwrite(message_history_results, message_history_cache);
#ifdef PETBOX_AUDIO_DIAG
            ESP_LOGI("messages", "History page rows=%u result=0 read_ms=0", (unsigned)message_history_cache->count);
#endif
            return;
        }
#ifdef PETBOX_AUDIO_DIAG
        int64_t started = Now(); // Начало чтения страницы архива, мкс
#endif
        AudioMessageHistory_t *page = message_history_cache;
        page->before = history.before;
        page->serial = history.serial;
        page->ready = false;
        page->has_older = false;
        page->count = 0;
        /* Последняя запись в буфере PSRAM отмечает наличие следующей страницы. */
        size_t capacity = AUDIO_MESSAGE_HISTORY_PAGE + 1;
        MessageArchiveEntry_t *entries = state.card ?
            heap_caps_malloc(capacity * sizeof(*entries), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) : NULL;
        size_t count = 0;
        MessageArchiveResult_t result = entries ?
            MessageArchive_ReadChronological(message_directory, history.before, entries, capacity, &count) :
            MESSAGE_ARCHIVE_IO;
        page->ready = result == MESSAGE_ARCHIVE_OK || result == MESSAGE_ARCHIVE_NOT_FOUND;
        if (page->ready) {
            page->has_older = count > AUDIO_MESSAGE_HISTORY_PAGE;
            page->count = count < AUDIO_MESSAGE_HISTORY_PAGE ? count : AUDIO_MESSAGE_HISTORY_PAGE;
            memcpy(page->entries, entries, page->count * sizeof(*entries));
            for (size_t index = 0; index < page->count; ++index)
                MessageStorage_Waveform(message_directory, &page->entries[index]);
        }
        heap_caps_free(entries);
        xQueueOverwrite(message_history_results, page);
#ifdef PETBOX_AUDIO_DIAG
        ESP_LOGI("messages", "History page rows=%u result=%u read_ms=%u", (unsigned)page->count,
            (unsigned)result, (unsigned)((Now() - started) / 1000));
#endif
    }
    // Приветствие создаётся тем же владельцем архива независимо от сетевых квитанций.
    AudioMessageStore_t job = {0};
    bool remote = uxQueueSpacesAvailable(message_store_results) &&
        xQueueReceive(message_store_jobs, &job, 0) == pdTRUE;
    char welcome_id[MESSAGE_ID_BYTES]; // ID учебного сообщения, собственный слот очереди
    bool local = !remote && xQueueReceive(welcome_message_jobs, welcome_id, 0) == pdTRUE;
    MessageArchiveResult_t store_result = MESSAGE_ARCHIVE_IO;
    if (local) {
        job.entry = (Message_t){ .sender_id = "petbox",
#ifdef PETBOX_FACE_GIFT
            .text = GIFT_GREETING,
#else
            .text = "Привет! Теперь мы друзья! Добро пожаловать в PetBox!",
#endif
            .type = SPEECH_MESSAGE_MESSAGE };
        memcpy(job.entry.id, welcome_id, sizeof(job.entry.id));
        // Возобновление знакомства сохраняет первоначальное время и отметку о прочтении.
        if (state.card) {
            /* Удалённое учебное письмо получает следующий устойчивый ID этого же знакомства. */
            for (unsigned suffix = 0; suffix < 16; ++suffix) {
                if (suffix && snprintf(job.entry.id, sizeof(job.entry.id), "%s-%u", welcome_id, suffix) >= sizeof(job.entry.id)) {
                    store_result = MESSAGE_ARCHIVE_INVALID;
                    break;
                }
                MessageArchiveEntry_t existing;
                store_result = MessageArchive_Get(message_directory, job.entry.id, &existing);
                if (store_result == MESSAGE_ARCHIVE_DELETED)
                    continue;
                if (store_result == MESSAGE_ARCHIVE_OK)
                    store_result = MESSAGE_ARCHIVE_DUPLICATE;
                if (store_result == MESSAGE_ARCHIVE_NOT_FOUND) {
                    time_t utc;
                    uint32_t serial;
                    if (NetworkClock_Now(&utc, &serial))
                        job.entry.created_at = utc;
                }
                break;
            }
        }
    }
    if (remote || local) {
        if (state.card && (remote || store_result == MESSAGE_ARCHIVE_NOT_FOUND))
            store_result = MessageStorage_SaveArchived(message_directory, &job.entry, job.wav, job.wav_size);
        if (store_result == MESSAGE_ARCHIVE_OK && message_history_cache)
            message_history_cache->ready = false;
        bool stored = store_result == MESSAGE_ARCHIVE_OK || store_result == MESSAGE_ARCHIVE_DUPLICATE;
        heap_caps_free(job.wav);
        if (remote)
            xQueueSend(message_store_results, &stored, 0);
        else {
            memcpy(state.welcome_message_request_id, welcome_id, sizeof(state.welcome_message_request_id));
            memcpy(state.welcome_message_id, job.entry.id, sizeof(state.welcome_message_id));
            state.welcome_message_saved = stored;
            ESP_LOGI("welcome", "message id=%s saved=%u result=%u", job.entry.id, (unsigned)stored, (unsigned)store_result);
        }
        if (store_result == MESSAGE_ARCHIVE_OK)
            ++state.message_archive_generation;
        if (store_result == MESSAGE_ARCHIVE_OK && !job.entry.outgoing) {
            message_scan_at = 0;
            MessageArchiveEntry_t archived;
            if (!message_notice_sequence && MessageArchive_Get(message_directory, job.entry.id, &archived) == MESSAGE_ARCHIVE_OK)
                message_notice_sequence = archived.sequence;
        }
    }

    int64_t now = Now();
    if (!state.card || now < message_scan_at || !uxQueueSpacesAvailable(message_unheard))
        return;
    MessageArchiveEntry_t entry;
    size_t count = 0;
    MessageArchiveResult_t result = MessageArchive_ReadUnheardAfter(message_directory, message_sequence, &entry, 1, &count);
    if (result == MESSAGE_ARCHIVE_OK && count) {
        AudioMessageIncoming_t incoming = { .entry = entry.message,
            .notify = message_notice_sequence && entry.sequence >= message_notice_sequence };
        if (xQueueSend(message_unheard, &incoming, 0) == pdTRUE) {
            message_sequence = entry.sequence;
            return;
        }
    }
    // Временная ошибка карты оставляет очередь на повторный опрос.
    message_scan_at = result == MESSAGE_ARCHIVE_OK ? INT64_MAX : now + INT64_C(5000000);
}

/* Сверка с сервером использует готовый снимок, пока состав ожидаемых квитанций не меняется. */
static void QueueMessageReceipt(const char *device, const char *peer)
{
    if (!receipt_cache.complete) {
        MessageOutboxEntry_t pending;
        MessageArchiveResult_t result = MessageOutbox_PeekAwaitingReceipt(message_outbox_directory,
            receipt_cache.after, device, peer, &pending);
        if (result == MESSAGE_ARCHIVE_NOT_FOUND && receipt_cache.overflow) {
            memset(&receipt_cache, 0, sizeof(receipt_cache));
            result = MessageOutbox_PeekAwaitingReceipt(message_outbox_directory, 0, device, peer, &pending);
        }
        if (result == MESSAGE_ARCHIVE_OK) {
            receipt_cache.after = pending.sequence;
            if (receipt_cache.count < MESSAGE_RECEIPT_CACHE) {
                memcpy(receipt_cache.ids[receipt_cache.count], pending.envelope.message.id, MESSAGE_ID_BYTES);
                ++receipt_cache.count;
            } else
                receipt_cache.overflow = true;
            xQueueSend(message_receipt, pending.envelope.message.id, 0);
            return;
        }
        if (result != MESSAGE_ARCHIVE_NOT_FOUND)
            return;
        receipt_cache.complete = true;
    }

    if (receipt_cache.count && xQueueSend(message_receipt, receipt_cache.ids[receipt_cache.next], 0) == pdTRUE)
        receipt_cache.next = (receipt_cache.next + 1) % receipt_cache.count;
}

static void ForgetMessageReceipt(const char *id)
{
    for (unsigned index = 0; index < receipt_cache.count; ++index) {
        if (strcmp(receipt_cache.ids[index], id))
            continue;
        --receipt_cache.count;
        memmove(&receipt_cache.ids[index], &receipt_cache.ids[index + 1],
            (receipt_cache.count - index) * sizeof(receipt_cache.ids[0]));
        if (receipt_cache.next > index)
            --receipt_cache.next;
        if (receipt_cache.next >= receipt_cache.count)
            receipt_cache.next = 0;
        return;
    }
}

static void PollMessageOutbox(void)
{
    static uint64_t outgoing_after; // Последнее негодное вложение в текущем проходе
    char id[MESSAGE_ID_BYTES];
    if (xQueueReceive(message_sent, id, 0) == pdTRUE && state.card) {
        MessageArchiveResult_t result = MessageOutbox_MarkServerSaved(message_outbox_directory, id);
        if (result == MESSAGE_ARCHIVE_OK || result == MESSAGE_ARCHIVE_DUPLICATE) {
            memset(&receipt_cache, 0, sizeof(receipt_cache));
            if (state.speech_status == SPEECH_STATUS_DRAFT_SAVED && !strcmp(id, last_draft_id))
                state.speech_status = SPEECH_STATUS_DRAFT_SENT;
        }
    }
    if (xQueueReceive(message_delivered, id, 0) == pdTRUE && state.card) {
        MessageArchiveResult_t result = MessageOutbox_MarkDeviceSaved(message_outbox_directory, id);
        if (result == MESSAGE_ARCHIVE_OK || result == MESSAGE_ARCHIVE_DUPLICATE) {
            ForgetMessageReceipt(id);
            if (state.speech_status == SPEECH_STATUS_DRAFT_SENT && !strcmp(id, last_draft_id))
                state.speech_status = SPEECH_STATUS_DRAFT_DELIVERED;
        }
    }
    if (!state.card)
        return;
    bool receipt_requested = atomic_exchange(&message_receipt_requested, false) &&
        uxQueueSpacesAvailable(message_receipt);
    bool outgoing_requested = atomic_exchange(&message_outgoing_requested, false) &&
        !message_outgoing_empty && uxQueueSpacesAvailable(message_outgoing);
    char device[MESSAGE_ID_BYTES], peer[MESSAGE_ID_BYTES]; // ID текущей пары с завершающим нулем
    if ((!receipt_requested && !outgoing_requested) || !MessageService_CopyPair(device, peer))
        return;
    if (receipt_requested)
        QueueMessageReceipt(device, peer);
    if (!outgoing_requested)
        return;
    MessageOutboxEntry_t entry;
    MessageArchiveResult_t found = MessageOutbox_Peek(message_outbox_directory, outgoing_after, device, peer, &entry);
    if (found == MESSAGE_ARCHIVE_NOT_FOUND) {
        // После пропуска повреждённого WAV следующий запрос начинает поиск с начала.
        message_outgoing_empty = !outgoing_after;
        outgoing_after = 0;
    }
    if (found != MESSAGE_ARCHIVE_OK)
        return;
    AudioMessageOutgoing_t next = { .envelope = entry.envelope };
    if (!entry.envelope.message.audio_id[0]) {
        xQueueSend(message_outgoing, &next, 0);
        return;
    }
    next.wav = heap_caps_malloc(MESSAGE_STORAGE_MAX_WAV_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!next.wav)
        return;
    MessageArchiveResult_t read = MessageOutbox_ReadWav(message_outbox_directory, entry.envelope.message.id,
        next.wav, MESSAGE_STORAGE_MAX_WAV_BYTES, &next.wav_size);
    /* Следующий запрос обходит негодный WAV, новый проход повторяет попытку. */
    if (read != MESSAGE_ARCHIVE_OK)
        outgoing_after = entry.sequence;
    if (read != MESSAGE_ARCHIVE_OK || xQueueSend(message_outgoing, &next, 0) != pdTRUE)
        heap_caps_free(next.wav);
}

static char *ReadServiceConfig(const char *path, size_t limit)
{
    FILE *file = fopen(path, "rb");
    if (!file)
        return NULL;
    char *text = heap_caps_malloc(limit + 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (text) {
        size_t length = fread(text, 1, limit + 1, file);
        if (!length || length > limit || ferror(file) || memchr(text, 0, length)) {
            heap_caps_free(text);
            text = NULL;
        } else {
            text[length] = 0;
        }
    }
    fclose(file);
    return text;
}

/* Ключ устройства содержит ASCII и допускает завершающий перевод строки. */
static char *ReadServiceKey(const char *path)
{
    char *key = ReadServiceConfig(path, 130);
    if (!key)
        return NULL;
    size_t length = strlen(key);
    while (length && (key[length - 1] == '\r' || key[length - 1] == '\n'))
        key[--length] = 0;
    if (ServiceProfile_KeyValid(key))
        return key;
    heap_caps_free(key);
    return NULL;
}

/* Пара и ее CA остаются на карте и не попадают в общий образ. */
static void LoadMessageConfig(void)
{
    ServiceProfile_t profile;
    if (ServiceProfile_Load(SERVICE_PROFILE_MESSAGES, &profile)) {
        bool archive = state.card && (mkdir("/sd/PETBOX", 0777) == 0 || errno == EEXIST) &&
            (mkdir(message_directory, 0777) == 0 || errno == EEXIST);
        MessageService_Configure(profile.address, profile.ca, archive);
        ServiceProfile_Free(&profile);
        return;
    }
    if (!state.card)
        return;
    char *config = ReadServiceConfig("/sd/PETBOX/MESSAGES/PAIR.JSON", 2048);
    if (!config)
        return;
    char *ca = ReadServiceConfig("/sd/PETBOX/MESSAGES/PAIR.CRT", 8192);
    MessageService_Configure(config, ca, true);
    heap_caps_free(ca);
    heap_caps_free(config);
}

/* Параметры удаленной настройки принадлежат владельцу устройства. */
static void LoadRemoteSettingsConfig(void)
{
    char *config = ReadServiceConfig("/sd/PETBOX/CONTROL.JSON", 2048);
    if (!config)
        return;
    char *ca = ReadServiceConfig("/sd/PETBOX/CONTROL.CRT", 8192);
    RemoteSettings_Configure(config, ca);
    heap_caps_free(ca);
    heap_caps_free(config);
}

/* Адрес, сертификат и ключ голосового шлюза читаются один раз с карты владельца. */
static void LoadSpeechConfig(void)
{
    ServiceProfile_t profile;
    if (ServiceProfile_Load(SERVICE_PROFILE_VOICE, &profile)) {
        strlcpy(speech_url, profile.address, sizeof(speech_url));
        speech_key = profile.key;
        speech_ca = profile.ca;
        profile.key = NULL;
        profile.ca = NULL;
        ServiceProfile_Free(&profile);
        state.speech_gateway = true;
        return;
    }
    FILE *config = fopen("/sd/VOICE.URL", "rb");
    if (!config)
        return;
    bool valid = ReadMediaUrl(config, speech_url, sizeof(speech_url)) && !strncmp(speech_url, "https://", 8);
    fclose(config);
    if (!valid)
        return;
    static const char key_path[] = "/sd/VOICE.KEY"; // Необязательный пароль устройства
    char *key = ReadServiceKey(key_path);
    struct stat status;
    if (!key && (stat(key_path, &status) == 0 || errno != ENOENT))
        return;
    static const char ca_path[] = "/sd/VOICE.CRT"; // Необязательный PEM с корнем локального сервера
    speech_ca = ReadServiceConfig(ca_path, SPEECH_GATEWAY_CA_BYTES);
    state.speech_gateway = speech_ca || (stat(ca_path, &status) != 0 && errno == ENOENT);
    if (state.speech_gateway)
        speech_key = key;
    else
        heap_caps_free(key);
}

/* Одноразово читает адрес и отдельный секрет устройства с карты. */
static void LoadHostedMusicConfig(void)
{
    ServiceProfile_t profile;
    if (ServiceProfile_Load(SERVICE_PROFILE_MUSIC, &profile)) {
        state.music_service_configured = HostedMusic_Start(profile.address, profile.key, profile.ca);
        if (state.music_service_configured)
            profile.ca = NULL;
        ServiceProfile_Free(&profile);
        return;
    }
    FILE *file = fopen("/sd/MUSIC.URL", "rb");
    if (!file)
        return;
    char url[256]; // Адрес управляющего ресурса UTF-8 по позиции байта
    bool valid = ReadMediaUrl(file, url, sizeof(url));
    fclose(file);
    if (!valid)
        return;
    char *key = ReadServiceKey("/sd/MUSIC.KEY");
    if (!key)
        return;
    char *ca = ReadServiceConfig("/sd/MUSIC.CRT", SPEECH_GATEWAY_CA_BYTES);
    state.music_service_configured = HostedMusic_Start(url, key, ca);
    if (!state.music_service_configured)
        heap_caps_free(ca);
    heap_caps_free(key);
}

static void AudioTask(void *context)
{
    enum { WELCOME_PAUSE_US = 1000000 }; // Интервал между репликами знакомства, мкс
    int64_t welcome_ready_us = 0; // Ближайший старт после окончания вывода предыдущей фразы, мкс
    state.card = Board_MountCard();
    /* Полный сброс очищает историю до загрузки архива и индекса записей. */
    if (state.card && Services_HistoryResetPending()) {
        bool messages_cleared = MessageStorage_ClearHistory(message_directory);
        bool recordings_cleared = Recordings_ClearHistory("/sd");
        if (messages_cleared && recordings_cleared) {
            ESP_LOGI("audio", "Local history reset complete");
            Services_FinishHistoryReset();
        } else
            ESP_LOGE("audio", "Local history reset failed: messages=%u recordings=%u",
                (unsigned)messages_cleared, (unsigned)recordings_cleared);
    }
    LoadMessageConfig();
    if (state.card) {
        LoadRemoteSettingsConfig();
        LoadPersonalMedia();
        tracks = heap_caps_calloc(MAX_TRACKS, PATH_BYTES, MALLOC_CAP_SPIRAM);
        recordings = heap_caps_calloc(1, sizeof(*recordings), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        ScanCard();
    }
    else
        memory = heap_caps_malloc(RAM_SECONDS * RATE * sizeof(*memory), MALLOC_CAP_SPIRAM);
    LoadSpeechConfig();
    CopyTrackTitle(0, state.title);
    state.card_checked = true;
    PublishAudio();
    if (!state.ready) {
        EmojiAsset_Init(state.card);
        state.startup_ready = true;
        PublishAudio();
        /* Доступная карта обслуживает копии и при отказе кодека. */
        for (;;) {
            DiagnosticLog_Poll(state.card, !OtaUpdate_Busy());
            if (state.card) {
                BackupIo_Poll(true, true);
                EmojiAsset_Poll(!OtaUpdate_Busy() && !SettingsBrowser_Busy());
            }
            vTaskDelay(pdMS_TO_TICKS(40));
        }
    }
    LoadHostedMusicConfig();

    unsigned ring_frame = 0;
    unsigned preview_frame = 0;
    bool wake_ready = state.speech_gateway && WakeWord_Init(); // Модель нужна только с настроенным шлюзом
    EmojiAsset_Init(state.card);
    state.startup_ready = true;
    PublishAudio();
    ESP_LOGI("audio", "Startup local ready at %u ms, wake=%u", (unsigned)(Now() / 1000), (unsigned)wake_ready);
    bool wake_listening = false; // Предыдущий блок доступен детектору непрерывно
    int64_t voice_probe_after = 0; // Следующая проверка готовности сети, мкс
    for (;;) {
#ifdef PETBOX_AUDIO_DIAG
        if (atomic_load_explicit(&probe_state, memory_order_acquire) == PROBE_PENDING) {
            if (probe_mode == PROBE_MUSIC || probe_mode == PROBE_REPLY ||
                probe_mode == PROBE_WAKE || probe_mode == PROBE_WAKE_PCM_INPUT
#ifdef PETBOX_SILENT_DIAG
                || probe_mode == PROBE_GATEWAY_INPUT || probe_mode == PROBE_GATEWAY_STREAM_INPUT ||
                probe_mode == PROBE_MUSIC_COMMAND_INPUT
#endif
                )
                StartSpeechProbe();
            else
                RunProbe();
        }
#endif
        // Шлейф отсчитывается после выхода блока DMA.
        if (dialogue_purr_output) {
            if (!dialogue_purr.pcm && !Codec_OutputPending(&codec))
                dialogue_purr_output = false;
            int64_t after = Now() + WAKE_CUE_TAIL_US;
            if (speech_after_us < after)
                speech_after_us = after;
            if (quiet_until < after)
                quiet_until = after;
        }
        unsigned level = atomic_exchange(&preview_volume, 0);
        if (level) {
#ifdef MUSIC_VOICE_ENABLED
            if (state.music_command_request && level - 1 != volume)
                CancelMusicVoice();
#endif
            volume = level - 1;
        }
        Request_t request;
        while (xQueueReceive(requests, &request, 0))
            Dispatch(request);
        AdvanceActionVoice();
        if (music_start_pending) {
            MusicOrigin_t origin = music_start.command == AUDIO_MUSIC_START_SOURCE || music_start.command == AUDIO_MUSIC_FIND ?
                (MusicOrigin_t)music_start.value : state.music_origin;
            // Сетевой выбор может начаться после первого блока реплики. Сам трек ждёт её окончания.
            bool preparing = origin != MUSIC_ORIGIN_LOCAL && action_voice.pcm && action_voice.position;
            if (PlaybackBlocked()) {
                music_start_pending = false;
                SpeakAction(ACTION_VOICE_MUSIC_FAILED);
            } else if (preparing || (!ActionVoiceBusy() && !Codec_OutputPending(&codec))) {
                music_start_pending = false;
                voice_music_starting = true;
                Command(music_start);
                if (voice_music_starting && state.mode != AUDIO_MUSIC && !hosted_resume_pending)
                    VoiceMusicFailed();
            }
        }
        // После музыки ближайший запрос владельца получает сохранённый билет первым.
        if (state.mode == AUDIO_MUSIC)
            voice_probe_after = Now() + VOICE_PROBE_MUSIC_GRACE_US;
        if (!OtaUpdate_Busy() && state.speech_gateway && Now() >= voice_probe_after && AudioIdle() && !state.speech_reply &&
            !music_speech_until && !ActionVoiceBusy() && !music_start_pending && !WaitingQuietReply()) {
            voice_probe_after = Now() + 1000000;
            NetworkStatus_t network;
            Network_Status(&network);
            time_t utc;
            uint32_t serial;
            if (network.phase == NETWORK_ONLINE && NetworkClock_Now(&utc, &serial) &&
                SpeechGateway_Probe(speech_url, speech_ca, speech_key))
                voice_probe_after = Now() + 30000000;
        }
        if (!OtaUpdate_Busy() && !ActionVoiceBusy() && !music_start_pending && !music_speech_until && !PlaybackBlocked() &&
            !HostedRecoveryVoicePending() &&
            !WaitingQuietReply()) {
            PollHostedMusic();
            PollHostedRecovery();
            PollMusicError();
        }
        bool stop_personal = atomic_exchange_explicit(&personal_stop, false, memory_order_acquire);
        if (state.personal_playing && (stop_personal || !PersonalAvailableNow()))
            Stop();
        unsigned cancel = atomic_exchange_explicit(&speech_cancel, 0, memory_order_acquire);
        if (cancel) {
            bool music_dialogue = music_speech_until != 0;
            CancelSpeech();
            ResumeDialogueMusic();
            if ((cancel & SPEECH_END_CUE) || music_dialogue)
                DialogueEndCue();
        }
        ReturnSpeech();
        if (speech_reply_draining && !Codec_OutputPending(&codec)) {
            state.speech_reply_completed = speech_reply_draining;
            if (speech_reply_draining == WELCOME_VOICE_REQUEST) {
                state.welcome_voice_played = state.welcome_voice_frames;
                state.welcome_voice_symbols = welcome_symbol_total;
            }
            speech_reply_draining = 0;
            ResumeDialogueMusic();
        }
        if (music_reply_draining && !Codec_OutputPending(&codec)) {
            state.music_reply_completed = music_reply_draining;
            music_reply_draining = 0;
        }
#ifdef MUSIC_VOICE_ENABLED
        if (music_listener && state.mode != AUDIO_MUSIC && !state.speech_reply
#ifdef PETBOX_AUDIO_DIAG
            && !probe_reply_playing
#endif
            ) {
            if (HostedRecoveryVoicePending())
                ResetMusicListener();
            else
                CancelMusicVoice();
        }
#endif
        // Отмена владеет очередью и освобождает текущую локальную реплику.
        if (atomic_exchange(&welcome_voice_cancel, false)) {
            xQueueReset(welcome_voice_jobs);
            if (welcome_voice_active)
                welcome_voice_discard = true;
            if (speech_reply_request == WELCOME_VOICE_REQUEST || speech_reply_draining == WELCOME_VOICE_REQUEST)
                Stop();
            if (!welcome_voice_active) {
                ESP_LOGI("welcome", "voice canceled before playback");
                atomic_store(&welcome_voice_busy, false);
            }
        }
        PlayGatewayReply();
        bool welcome_voice_finished = welcome_voice_active && speech_reply_request != WELCOME_VOICE_REQUEST &&
            speech_reply_draining != WELCOME_VOICE_REQUEST;
        if (welcome_voice_finished) {
            state.welcome_voice_ok = state.speech_reply_completed == WELCOME_VOICE_REQUEST && !welcome_voice_discard;
            if (state.welcome_voice_ok)
                welcome_ready_us = Now() + WELCOME_PAUSE_US;
            ESP_LOGI("welcome", "voice end completed=%u canceled=%u",
                (unsigned)state.welcome_voice_ok, (unsigned)welcome_voice_discard);
            welcome_voice_active = false;
            atomic_store(&welcome_voice_busy, false);
        }
        WelcomeVoiceJob_t welcome_job;
        // Во время паузы очередь сохраняет подсказку, аудиозадача обслуживает остальные команды.
        if (!welcome_voice_active && Now() >= welcome_ready_us && AudioIdle() && !ActionVoiceBusy() &&
            state.speech_status == SPEECH_STATUS_IDLE && !state.speech_reply &&
            xQueueReceive(welcome_voice_jobs, &welcome_job, 0) == pdTRUE) {
            welcome_voice_discard = false;
            state.welcome_voice_ok = false;
            state.welcome_voice_frames = state.welcome_voice_played = state.welcome_voice_symbols = 0;
            welcome_weight_total = welcome_weight_written = welcome_frames_written = 0;
            welcome_blocks = welcome_symbol_total = 0;
            welcome_weight_history[0] = 0;
            if (state.speech_reply_completed == WELCOME_VOICE_REQUEST)
                state.speech_reply_completed = 0;
            if (state.speech_reply_failed == WELCOME_VOICE_REQUEST)
                state.speech_reply_failed = 0;
            bool started = StartWelcomeVoice(welcome_job);
            ESP_LOGI("welcome", "local voice ready=%u line=%u male=%u", (unsigned)started,
                (unsigned)welcome_job.line, (unsigned)welcome_job.male);
            if (!started)
                atomic_store(&welcome_voice_busy, false);
        }
        if (state.speech_status == SPEECH_STATUS_ANSWER || state.speech_status == SPEECH_STATUS_IDLE)
            ResumeDialogueMusic();
#ifdef PETBOX_SILENT_DIAG
        PollGatewayProbe();
#endif
        /* Пока идёт запрос из тихого диалога, запись архива может задержать чтение PCM ответа. */
        bool idle_between_replies = AudioIdle() && !ActionVoiceBusy() && !music_start_pending &&
            !music_speech_until && !cue_left && !alarm_left;
        DiagnosticLog_Poll(state.card, idle_between_replies && !WaitingQuietReply() && !SpeechGateway_Busy() &&
            !OtaUpdate_Busy() && !uxQueueMessagesWaiting(requests));
        if (idle_between_replies && !WaitingQuietReply()) {
            PollMessageArchive();
            PollMessageOutbox();
            EmojiAsset_Poll(!OtaUpdate_Busy() && !SettingsBrowser_Busy() && !uxQueueMessagesWaiting(requests));
        }
        if (BackupIo_Poll(state.card, idle_between_replies))
            quiet_until = Now() + 350000;
        ApplyPetState();
        ApplyPetPreview();
        unsigned ring_level = atomic_load_explicit(&ring_volume, memory_order_relaxed);
        bool timer_signal = alarm_left || (state.mode == AUDIO_EFFECT && sound == SOUND_TIMER);
        bool ringing = ring_level && !timer_signal;
        if (ringing || timer_signal || state.mode == AUDIO_RECORD || state.mode == AUDIO_SPEECH)
            wheel_ticks = 0;
        if (!cue_left && wheel_ticks && volume) {
            --wheel_ticks;
            cue_sound = SOUND_WHEEL_TICK;
            cue_volume = volume;
            cue_left = BLOCK;
        }
        unsigned preview_level = atomic_load_explicit(&alarm_preview_volume, memory_order_relaxed);
        bool previewing = preview_level && !ringing && !timer_signal && !cue_left && !wake_cue_left &&
            (state.mode == AUDIO_QUIET || state.mode == AUDIO_MUSIC);
        if (!previewing)
            preview_frame = 0;
        if (ringing)
            pending_wink = false;
        if (ringing || timer_signal || previewing || !volume ||
            atomic_load_explicit(&pet_state, memory_order_relaxed) == PET_MUTED)
            CancelMusicReply();
        if ((state.mode == AUDIO_SPEECH || state.speech_reply || state.personal_playing) && (ringing || timer_signal))
            Stop();
        bool button_speech = music_speech_until && speech_entry_reason && !strcmp(speech_entry_reason, "button");
        if (music_speech_until) {
            if (ringing || timer_signal || (!volume && !button_speech))
                CancelSpeech();
            else if (state.speech_status == SPEECH_STATUS_WAITING && Now() >= music_speech_until) {
                state.speech_status = SPEECH_STATUS_EMPTY;
                FinishSpeechCapture(false);
            }
        }
        if (state.message_status == AUDIO_MESSAGE_PLAYING && (ringing || timer_signal || !volume)) {
            Stop();
            state.message_status = AUDIO_MESSAGE_ERROR;
            state.message_error_reason = ringing || timer_signal ? AUDIO_MESSAGE_ERROR_SIGNAL : AUDIO_MESSAGE_ERROR_VOLUME;
        }
        if (state.speech_reply && (!volume || atomic_load_explicit(&pet_state, memory_order_relaxed) == PET_MUTED))
            Stop();
        if (ringing || timer_signal || state.mode == AUDIO_RECORD || state.mode == AUDIO_SPEECH)
            cue_left = 0;
        if (!ring_level)
            ring_frame = 0;
        /* Вход задает такт работы даже при отключенном динамике */
#ifdef SPEECH_INTERRUPT_ENABLED
        CodecRxStamp_t stamp;
        bool received = Codec_ReadTimed(&codec, input, &stamp);
#else
        bool received = Codec_Read(&codec, input);
#endif
        if (!received) {
#ifdef PETBOX_AUDIO_DIAG
            if (atomic_load_explicit(&probe_speech, memory_order_relaxed))
                FinishSpeechProbe();
#endif
            if (wake_listening)
                WakeWord_Reset();
            wake_listening = false;
            state.error = true;
            state.locating = false;
            state.signal_ms = 0;
            state.bearing_ms = 0;
            focus = (AcousticFocus_t){0};
            impulse_bearing = BEARING_UNKNOWN;
            Acoustics_DirectionReset(&direction);
            listen_index = listen_count = 0;
            bool message_playing = state.message_status == AUDIO_MESSAGE_PLAYING;
            Stop();
            if (message_playing) {
                state.message_status = AUDIO_MESSAGE_ERROR;
                state.message_error_reason = AUDIO_MESSAGE_ERROR_UNAVAILABLE;
            }
            PublishAudio();
            vTaskDelay(pdMS_TO_TICKS(40));
            continue;
        }
        bool listen_wake = wake_ready && !atomic_load_explicit(&startup_active, memory_order_relaxed) &&
            AudioIdle() && !ActionVoiceBusy() && !music_start_pending && !music_speech_until &&
            volume && !cue_left && !alarm_left && !previewing &&
            atomic_load_explicit(&pet_state, memory_order_relaxed) != PET_MUTED;
        bool sensitive_wake = listen_wake && !wake_cue_left && !dialogue_purr_output && Now() >= quiet_until;
#ifdef MUSIC_VOICE_ENABLED
        bool reply_listening = state.speech_reply && speech_reply_pcm && !ringing && !timer_signal &&
            !atomic_load_explicit(&speech_cancel, memory_order_relaxed);
#ifdef PETBOX_AUDIO_DIAG
        if (AudioProbe_ReplyTraceActive()) {
            bool action_listening = ActionVoiceBusy();
            bool hosted_music = state.mode == AUDIO_MUSIC && music.radio && state.music_origin != MUSIC_ORIGIN_LOCAL &&
                !music_speech_until && !reply_listening && !action_listening;
            if (action_listening) {
                // При готовом клипе AEC отключён. Отдельная нумерация относится к принятым блокам стенда.
                CodecRxStamp_t action_stamp = { .seq = ++action_trace_sequence, .valid = true };
                AudioProbe_ReplyTraceRaw(action_stamp, input, true, false, false);
                int16_t reference[BLOCK]; // Отсчёты отвода динамика, PCM16
                for (unsigned index = 0; index < BLOCK; ++index) {
                    int32_t sample = MUSIC_ANALOG_REF_GAIN * input[index * MIC_FRAME_WORDS + MUSIC_ANALOG_REF_SLOT];
                    reference[index] = sample > INT16_MAX ? INT16_MAX : sample < INT16_MIN ? INT16_MIN : (int16_t)sample;
                }
                AudioProbe_ReplyTraceReference(action_stamp.seq, reference);
            } else {
                action_trace_sequence = 0;
                AudioProbe_ReplyTraceRaw(stamp, input, reply_listening, hosted_music, reply_barge_check_at != 0);
            }
        } else
            action_trace_sequence = 0;
#endif
        SpeechInterruptProfile_t music_speech_profile = MusicSpeechProfile(reply_listening);
        sensitive_wake = sensitive_wake || SpeechInterrupt_ContinuousWake(music_speech_profile);
#endif
        unsigned wake_threshold = sensitive_wake ? WAKE_QUIET_THRESHOLD : 0;
#ifdef PETBOX_AUDIO_DIAG
        if (atomic_load_explicit(&probe_speech, memory_order_relaxed) &&
            probe_speech_config.dsp != SPEECH_INTERRUPT_DIAG_PRODUCT_WAKE)
            wake_threshold = probe_speech_config.wake_threshold;
#endif
        bool personal_wake = state.mode == AUDIO_QUIET || state.mode == AUDIO_MUSIC;
#ifdef PETBOX_AUDIO_DIAG
        if (atomic_load_explicit(&probe_speech, memory_order_relaxed) &&
            probe_speech_config.dsp != SPEECH_INTERRUPT_DIAG_PRODUCT_WAKE)
            personal_wake = false;
#endif
        WakeWord_SelectPersonal(personal_wake, state.mode == AUDIO_MUSIC);
        WakeWord_SetThreshold(wake_threshold);
        if (wake_listening && !listen_wake)
            WakeWord_Reset();
        wake_listening = listen_wake;
        unsigned probe_block = 0;
        bool probe_cycle = false;
#ifdef PETBOX_AUDIO_DIAG
        probe_cycle = atomic_load_explicit(&probe_speech, memory_order_relaxed);
        probe_block = ProbeSpeechInput();
#endif
        bool speech_before_capture = state.mode == AUDIO_SPEECH;
#ifdef MUSIC_VOICE_ENABLED
        bool music_wake = wake_ready && !previewing && !cue_left && !music_speech_until;
        bool reply_probe = false;
#ifdef PETBOX_AUDIO_DIAG
        bool running_probe = probe_cycle && atomic_load_explicit(&probe_speech, memory_order_relaxed);
        reply_probe = running_probe && probe_reply_playing;
        bool continuous = running_probe && probe_mode == PROBE_MUSIC && probe_speech_config.continuous &&
            probe_speech_config.dsp != SPEECH_INTERRUPT_DIAG_PRODUCT_WAKE;
        if (continuous && music_wake)
            ProbeWakeContinuous();
        music_wake = music_wake && !continuous;
#endif
        CaptureMusicVoice(stamp, !ActionVoiceBusy() && !music_start_pending && !music_speech_until && state.speech_gateway &&
            (state.mode == AUDIO_MUSIC || reply_probe || reply_listening) &&
            !ringing && !timer_signal && volume &&
            atomic_load_explicit(&pet_state, memory_order_relaxed) != PET_MUTED, music_wake, reply_listening,
            music_speech_profile, probe_block);
#endif
        if (action_voice.pcm && Now() >= action_voice_until)
            action_voice = (PetVoice_t){0};
        if (music_action_reply.stream) {
            WriteMusicReply();
        } else if (music_reply_draining) {
            /* Последний блок фонового подтверждения завершает вывод перед командой. */
        } else if (action_voice.pcm && !ringing && !timer_signal && !previewing) {
            WriteActionVoice();
        } else if (music_start_pending) {
            // Последний блок подтверждения ещё идёт через DMA.
        } else if (state.mode == AUDIO_QUIET || state.mode == AUDIO_RECORD || state.mode == AUDIO_SPEECH ||
                music_speech_until) {
            for (unsigned index = 0; index < BLOCK; ++index)
                mono[index] = ((int)input[index * MIC_FRAME_WORDS + MIC_FIRST_SLOT] +
                    input[index * MIC_FRAME_WORDS + MIC_SECOND_SLOT]) / 2;
            bool cue = cue_left != 0;
            AcousticBlock_t block = Acoustics_Measure(mono, BLOCK);
#ifdef PETBOX_AUDIO_DIAG
            // После остановки сохраняется продолжение реплики. Первые три блока содержат шлейф динамика.
            if (probe_block && probe_reply_cut && probe_block - probe_reply_cut > 3 && state.mode == AUDIO_QUIET)
                ProbeTrack(probe_block, PROBE_REQUEST_PCM, mono, PROBE_REQUEST_VALID);
#endif
            if (wake_listening
#ifdef PETBOX_AUDIO_DIAG
                && !(probe_cycle && probe_mode == PROBE_REPLY)
#endif
                ) {
                const int16_t *wake_pcm = mono;
#ifdef PETBOX_AUDIO_DIAG
                int16_t digital[BLOCK];
                if (probe_block && probe_mode == PROBE_WAKE_PCM_INPUT) {
                    unsigned frame = (probe_blocks - 1) * BLOCK;
                    for (unsigned index = 0; index < BLOCK; ++index)
                        digital[index] = frame + index < probe_speech_config.track_frames ?
                            probe_speech_config.track_pcm[frame + index] : 0;
                    wake_pcm = digital;
                }
#endif
                bool wake = (!probe_cycle || probe_block) && WakeWord_Feed(wake_pcm, BLOCK);
#ifdef PETBOX_AUDIO_DIAG
                if (probe_block) {
                    if (wake)
                        ProbeWakeDetected();
                    else
                        ProbeTrack(probe_block, PROBE_WAKE_PCM, wake_pcm, PROBE_WAKE_VALID);
                } else
#endif
                if (wake)
                    atomic_store_explicit(&wake_detected, true, memory_order_release);
            }
            Analyze(block, !probe_cycle && state.mode == AUDIO_QUIET && !music_speech_until && !ringing && !previewing && !cue);
            if (wake_cue_left) {
                state.error = !WritePlayback(NULL, false);
                speech_after_us = Now() + WAKE_CUE_TAIL_US;
            }
            else if (dialogue_purr.pcm)
                PlayDialoguePurr();
            // После обращения музыка ждёт на текущей позиции. Микрофоны работают как в тихом диалоге.
            // Блок, подтвердивший перебивание, уже сохранён в начале записи.
            else if ((speech_before_capture && state.mode == AUDIO_SPEECH) ||
                    music_speech_until) {
                CaptureSpeech(block, true);
                if (dialogue_purr_requested) {
                    dialogue_purr_requested = false;
                    // Речь отменяет мурчание.
                    if (DialoguePurrAllowed() && PetVoice_Start(&dialogue_purr, SOUND_PURR, false, DIALOGUE_PURR_GAIN)) {
                        dialogue_purr.position = DIALOGUE_PURR_OFFSET;
                        PlayDialoguePurr();
                    }
                }
            }
            if (cue) {
                state.error = !WritePlayback(NULL, false);
                quiet_until = Now() + 350000;
            }
            if (state.mode == AUDIO_RECORD) {
                /* Запись с потерей DMA завершается до склейки разорванных блоков */
                if (codec.rx_overruns != record_overruns) {
                    state.error = true;
                    Stop();
                    PublishAudio();
                    continue;
                }
                if (stream) {
#ifdef PETBOX_AUDIO_DIAG
                    int64_t file_at = Now();
#endif
                    state.error = fwrite(mono, sizeof(*mono), BLOCK, stream) != BLOCK;
#ifdef PETBOX_AUDIO_DIAG
                    unsigned elapsed = Now() - file_at;
                    if (elapsed > file_write_us)
                        file_write_us = elapsed;
#endif
                }
                else
                    memcpy(memory + position, mono, sizeof(mono));
                /* Таймер звучит вовремя при записи, счетчик и файл остаются у диктофона */
                if (alarm_left) {
                    if (!WriteSignal(RING_SIGNAL_FRAMES - alarm_left, volume))
                        alarm_left = 0;
                    else
                        alarm_left -= BLOCK;
                    quiet_until = Now() + 350000;
                }
                position += BLOCK;
                state.recorded_ms = position / (RATE / 1000);
                if (state.error || position >= (stream ? 600u : RAM_SECONDS) * RATE)
                    Stop();
            }
        }
        else if (!ringing && !previewing) {
#ifdef MUSIC_VOICE_ENABLED
            // При разрыве синхронизации пауза ответа всё равно ограничена по времени.
            if (reply_barge_check_at && Now() - reply_barge_check_at >= REPLY_BARGE_CHECK_US)
                RetryReplyBarge(Now());
#endif
            bool pause_reply = reply_barge_check_at != 0;
#ifdef PETBOX_AUDIO_DIAG
            pause_reply = pause_reply || probe_reply_check_at;
#endif
            if (pause_reply) {
#ifdef PETBOX_AUDIO_DIAG
                if (speech_reply_pcm)
                    ++reply_pause_blocks;
#endif
                state.error = !WritePlayback(NULL, false);
            } else
                PlayBlock();
        }
        /* Будильник сохраняет позицию плеера и не прерывает запись */
        if (previewing) {
            state.error = !WriteSignal(preview_frame, preview_level);
            preview_frame = (preview_frame + BLOCK) % RING_PERIOD_FRAMES;
            quiet_until = Now() + 350000;
        }
        if (ringing) {
            if (!WriteSignal(ring_frame, ring_level))
                state.error = true;
            ring_frame = (ring_frame + BLOCK) % RING_PERIOD_FRAMES;
            quiet_until = Now() + 350000;
        }
        /* Настройка показывает тот же порог амплитуды, что использует детектор */
        state.voice_gate = LevelTenths(Acoustics_VoiceGate(acoustics.background, sensitivity));
        PublishAudio();
    }
}

/* Очередь команд и однопозиционный снимок отделяют графику от I2S и SD */
bool Audio_Init(Board_t *board, int initial_volume, int initial_sensitivity, MusicOrigin_t origin)
{
    state.music_origin = (unsigned)origin < MUSIC_ORIGIN_COUNT ? origin : MUSIC_ORIGIN_LOCAL;
    HostedMusic_SetOrigin(state.music_origin);
    volume = initial_volume;
    sensitivity = initial_sensitivity;
    state.ready = board->bus && Codec_Init(&codec, board->bus) == ESP_OK;
    // Эти очереди обслуживают задачи. Внутренняя память остаётся у Wi-Fi и DMA.
    unsigned psram = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
    requests = xQueueCreateWithCaps(16, sizeof(Request_t), psram);
    welcome_voice_jobs = xQueueCreateWithCaps(1, sizeof(WelcomeVoiceJob_t), psram);
    welcome_message_jobs = xQueueCreate(1, MESSAGE_ID_BYTES);
    snapshots = xQueueCreateWithCaps(1, sizeof(state), psram);
    track_pages = xQueueCreateWithCaps(1, sizeof(AudioTrackPage_t), psram);
    music_catalog_lock = xSemaphoreCreateMutex();
    if (music_catalog_lock)
        music_catalog = heap_caps_calloc(1, sizeof(*music_catalog), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    message_store_jobs = xQueueCreateWithCaps(1, sizeof(AudioMessageStore_t), psram);
    message_store_results = xQueueCreate(1, sizeof(bool));
    message_unheard = xQueueCreateWithCaps(1, sizeof(AudioMessageIncoming_t), psram);
    message_outgoing = xQueueCreateWithCaps(1, sizeof(AudioMessageOutgoing_t), psram);
    message_sent = xQueueCreate(1, MESSAGE_ID_BYTES);
    message_receipt = xQueueCreate(1, MESSAGE_ID_BYTES);
    message_delivered = xQueueCreate(1, MESSAGE_ID_BYTES);
    message_history_cache = heap_caps_calloc(1, sizeof(*message_history_cache), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    message_history_jobs = xQueueCreate(1, sizeof(MessageHistoryRequest_t));
    message_history_results = xQueueCreateWithCaps(1, sizeof(AudioMessageHistory_t), psram);
    message_delete_jobs = xQueueCreate(1, MESSAGE_ID_BYTES);
    message_delete_results = xQueueCreate(1, sizeof(AudioMessageDeletion_t));
    BackupIo_Init();
    return requests && welcome_voice_jobs && welcome_message_jobs && snapshots && track_pages && message_store_jobs && message_store_results && message_unheard &&
        message_outgoing && message_sent && message_receipt && message_delivered &&
        message_history_jobs && message_history_results &&
        message_delete_jobs && message_delete_results &&
        xTaskCreatePinnedToCore(AudioTask, "audio", 8192, NULL, 5, NULL, 0) == pdPASS;
}

/* Команда ограничена емкостью очереди, вызывающая задача не ждет */
void Audio_PreviewVolume(unsigned percent)
{
    if (percent <= 100)
        atomic_store(&preview_volume, percent + 1);
}

bool Audio_Command(AudioCommand_t command, int value)
{
    if (command == AUDIO_PERSONAL_STOP && requests) {
        atomic_store_explicit(&personal_stop, true, memory_order_release);
        return true;
    }
    if (command == AUDIO_SPEECH_CANCEL && requests) {
        unsigned cancel = SPEECH_CANCEL | (value ? SPEECH_END_CUE : 0);
        atomic_fetch_or_explicit(&speech_cancel, cancel, memory_order_release);
        return true;
    }
    Request_t request = { .command = command, .value = value, .queued_us = Now(), .action_number = -1 };
    return requests && xQueueSend(requests, &request, 0) == pdTRUE;
}

bool Audio_CommandConfirmed(AudioCommand_t command, int value)
{
    Request_t request = { .command = command, .value = value, .queued_us = Now(),
        .action_number = -1, .action_confirmed = true };
    return requests && xQueueSend(requests, &request, 0) == pdTRUE;
}

bool Audio_ActionVoice(AudioActionVoice_t phrase, int number, AudioActionValue_t units, unsigned previous_volume)
{
    Request_t request = { .command = AUDIO_ACTION_VOICE, .value = phrase,
        .action_number = number, .action_units = units, .action_volume = previous_volume };
    return requests && xQueueSend(requests, &request, 0) == pdTRUE;
}

bool Audio_SendSpeech(uint32_t request, SpeechMessageKind_t kind)
{
    Request_t job = { .command = AUDIO_SPEECH_SEND, .value = (int)request, .speech_kind = kind };
    return requests && xQueueSend(requests, &job, 0) == pdTRUE;
}

void Audio_SpeechResolved(uint32_t request)
{
    atomic_store_explicit(&speech_resolved, request, memory_order_release);
}

bool Audio_WakeSpeech(bool announce, uint32_t request, AudioWakeMusic_t music, const char *reason)
{
    Request_t job = { .command = AUDIO_SPEECH_WAKE, .value = announce, .wake_request = request, .queued_us = Now(),
        .wake_music = music, .wake_reason = reason };
    return requests && xQueueSend(requests, &job, 0) == pdTRUE;
}

bool Audio_TakeWake(void)
{
    return atomic_exchange_explicit(&wake_detected, false, memory_order_acquire);
}

bool Audio_TakeReplyBarge(void)
{
    return atomic_exchange_explicit(&reply_barged, false, memory_order_acquire);
}

void Audio_ConfirmMusicWake(void)
{
    atomic_store_explicit(&wake_detected, true, memory_order_release);
}

bool Audio_PlayMessage(uint32_t attempt, const Message_t *entry)
{
    if (!requests || !attempt || !entry || !Messages_Validate(entry))
        return false;
    Request_t job = { .command = AUDIO_MESSAGE_PLAY, .message_attempt = attempt };
    memcpy(job.message_audio, entry->audio_id, sizeof(job.message_audio));
    memcpy(job.message_id, entry->id, sizeof(job.message_id));
    return xQueueSend(requests, &job, 0) == pdTRUE;
}

bool Audio_StopMessage(uint32_t attempt)
{
    Request_t job = { .command = AUDIO_MESSAGE_STOP, .message_attempt = attempt };
    return requests && attempt && xQueueSend(requests, &job, 0) == pdTRUE;
}

bool Audio_DraftMessage(SpeechMessageKind_t kind, const char *reply_to)
{
    if (!requests || !reply_to || !Messages_ValidId(reply_to, true))
        return false;
    Request_t job = { .command = AUDIO_MESSAGE_DRAFT, .speech_kind = kind };
    strlcpy(job.message_id, reply_to, sizeof(job.message_id));
    return xQueueSend(requests, &job, 0) == pdTRUE;
}

bool Audio_SendMessageEvent(uint32_t serial, MessageEvent_t event)
{
    Request_t job = { .command = AUDIO_MESSAGE_EVENT, .value = event, .message_attempt = serial };
    return requests && serial && Messages_EventText(event) && xQueueSend(requests, &job, 0) == pdTRUE;
}

void Audio_SetPetVoiceStyle(int style)
{
    int selected = style < 0 ? -1 : style > 0 ? 1 : 0;
    atomic_store_explicit(&welcome_voice_style, selected, memory_order_release);
    PetVoice_SetStyle(selected);
}

void Audio_WelcomeCancel(void)
{
    if (atomic_load(&welcome_voice_busy))
        atomic_store(&welcome_voice_cancel, true);
}

bool Audio_WelcomeSpeak(WelcomeVoice_t line)
{
    if (!welcome_voice_jobs || (unsigned)line <= WELCOME_VOICE_NONE || (unsigned)line >= WELCOME_VOICE_COUNT)
        return false;
    bool available = false;
    if (!atomic_compare_exchange_strong(&welcome_voice_busy, &available, true))
        return false;
    WelcomeVoiceJob_t job = {
        .line = line,
        .male = atomic_load_explicit(&welcome_voice_style, memory_order_acquire) < 0
    };
    if (xQueueSend(welcome_voice_jobs, &job, 0) == pdTRUE)
        return true;
    atomic_store(&welcome_voice_busy, false);
    return false;
}

bool Audio_WelcomeMessage(const char *id)
{
    if (!welcome_message_jobs || !id || strncmp(id, "petbox-welcome-", sizeof("petbox-welcome-") - 1) ||
        !Messages_ValidId(id, false))
        return false;
    char copy[MESSAGE_ID_BYTES] = {0}; // ID с завершающим нулём
    strlcpy(copy, id, sizeof(copy));
    return xQueueSend(welcome_message_jobs, copy, 0) == pdTRUE;
}

bool Audio_StoreMessage(const AudioMessageStore_t *request)
{
    return request && message_store_jobs && xQueueSend(message_store_jobs, request, 0) == pdTRUE;
}

bool Audio_StoreMessageResult(bool *stored)
{
    return stored && message_store_results && xQueueReceive(message_store_results, stored, 0) == pdTRUE;
}

bool Audio_NextMessage(AudioMessageIncoming_t *incoming)
{
    return incoming && message_unheard && xQueueReceive(message_unheard, incoming, 0) == pdTRUE;
}

void Audio_RequestOutgoing(void)
{
    atomic_store(&message_outgoing_requested, true);
}

bool Audio_TakeOutgoing(AudioMessageOutgoing_t *outgoing)
{
    return outgoing && message_outgoing && xQueueReceive(message_outgoing, outgoing, 0) == pdTRUE;
}

static bool QueueMessageStatus(QueueHandle_t queue, const char *id)
{
    if (!queue || !id || !Messages_ValidId(id, false))
        return false;
    char copy[MESSAGE_ID_BYTES] = {0};
    strlcpy(copy, id, sizeof(copy));
    return xQueueSend(queue, copy, 0) == pdTRUE;
}

bool Audio_MarkOutgoingSaved(const char *id)
{
    return QueueMessageStatus(message_sent, id);
}

void Audio_RequestMessageReceipt(void)
{
    atomic_store(&message_receipt_requested, true);
}

bool Audio_TakeMessageReceipt(char id[MESSAGE_ID_BYTES])
{
    return id && message_receipt && xQueueReceive(message_receipt, id, 0) == pdTRUE;
}

bool Audio_MarkMessageDelivered(const char *id)
{
    return QueueMessageStatus(message_delivered, id);
}

bool Audio_RequestMessageHistory(MessageArchiveCursor_t before)
{
    if (!message_history_jobs || !message_history_cache)
        return false;
    MessageHistoryRequest_t request = { .before = before, .serial = atomic_fetch_add(&message_history_serial, 1) + 1 };
    return xQueueOverwrite(message_history_jobs, &request) == pdTRUE;
}

bool Audio_TakeMessageHistory(AudioMessageHistory_t *history)
{
    return history && message_history_results && xQueueReceive(message_history_results, history, 0) == pdTRUE &&
        history->serial == atomic_load(&message_history_serial);
}

bool Audio_DeleteMessage(const char *id)
{
    if (!message_delete_jobs || !id || !Messages_ValidId(id, false))
        return false;
    char copy[MESSAGE_ID_BYTES] = {0};
    strlcpy(copy, id, sizeof(copy));
    return xQueueSend(message_delete_jobs, copy, 0) == pdTRUE;
}

bool Audio_TakeMessageDeletion(AudioMessageDeletion_t *deletion)
{
    return deletion && message_delete_results && xQueueReceive(message_delete_results, deletion, 0) == pdTRUE;
}

void Audio_Alarm(unsigned level)
{
    atomic_store_explicit(&ring_volume, level, memory_order_relaxed);
}

void Audio_AlarmPreview(unsigned level)
{
    atomic_store_explicit(&alarm_preview_volume, level <= 100 ? level : 100, memory_order_relaxed);
}

void Audio_PetState(Sound_t held, bool enabled, bool sleeping)
{
    int desired = enabled ? (int)held : PET_MUTED;
    if (atomic_load_explicit(&pet_state, memory_order_relaxed) != desired)
        atomic_store_explicit(&pet_state, desired, memory_order_relaxed);
    if (atomic_load_explicit(&pet_sleeping, memory_order_relaxed) != sleeping)
        atomic_store_explicit(&pet_sleeping, sleeping, memory_order_relaxed);
}

void Audio_PreviewPet(Sound_t effect)
{
    if (effect > SOUND_NONE && effect < SOUND_TIMER)
        atomic_store(&pet_preview_request, effect);
}

void Audio_PetFace(bool visible)
{
    atomic_store_explicit(&pet_on_face, visible, memory_order_relaxed);
}

void Audio_StartupActive(bool active)
{
    atomic_store_explicit(&startup_active, active, memory_order_relaxed);
}

/* Только рабочая задача меняет исходный снимок */
void Audio_Status(AudioStatus_t *status)
{
    if (snapshots && xQueuePeek(snapshots, status, 0) == pdTRUE && !PersonalAvailableNow())
        status->personal_audio = false;
}

bool Audio_PersonalAvailableAt(const struct tm *date)
{
    return PersonalAvailableOn(PersonalClockDay(date));
}

void Audio_PersonalDate(const struct tm *date)
{
    atomic_store_explicit(&personal_clock_day, PersonalClockDay(date), memory_order_release);
}

const char *Audio_PersonalNote(void)
{
    if (!atomic_load_explicit(&personal_note_ready, memory_order_acquire) || !PersonalAvailableNow())
        return NULL;
    return personal_note;
}

/* Выдача страницы не блокирует обработчик LVGL. */
bool Audio_TrackPage(AudioTrackPage_t *page)
{
    return track_pages && xQueueReceive(track_pages, page, 0) == pdTRUE;
}

bool Audio_MusicCatalog(AudioMusicCatalog_t *catalog)
{
    if (!catalog || !music_catalog || xSemaphoreTake(music_catalog_lock, pdMS_TO_TICKS(20)) != pdTRUE)
        return false;
    bool ready = music_catalog->generation != 0;
    if (ready)
        *catalog = *music_catalog;
    xSemaphoreGive(music_catalog_lock);
    return ready;
}

static bool PlayFoundTrack(MusicOrigin_t origin, const char *ticket, bool confirmed)
{
    if (origin != MUSIC_ORIGIN_YANDEX && origin != MUSIC_ORIGIN_VK)
        return false;
    Request_t request = { .command = AUDIO_MUSIC_FIND, .value = origin, .action_confirmed = confirmed };
    strlcpy(request.music_ticket, ticket, sizeof(request.music_ticket));
    return requests && xQueueSend(requests, &request, 0) == pdTRUE;
}

bool Audio_PlayFoundTrack(MusicOrigin_t origin, const char *ticket)
{
    return PlayFoundTrack(origin, ticket, false);
}

bool Audio_PlayFoundTrackConfirmed(MusicOrigin_t origin, const char *ticket)
{
    return PlayFoundTrack(origin, ticket, true);
}

static bool PlayTrack(uint32_t generation, unsigned index, bool confirmed)
{
    Request_t request = { .command = AUDIO_TRACK_PLAY, .value = index, .track_generation = generation,
        .action_confirmed = confirmed };
    return requests && generation && index < AUDIO_TRACK_LIMIT && xQueueSend(requests, &request, 0) == pdTRUE;
}

bool Audio_PlayTrack(uint32_t generation, unsigned index)
{
    return PlayTrack(generation, index, false);
}

bool Audio_PlayTrackConfirmed(uint32_t generation, unsigned index)
{
    return PlayTrack(generation, index, true);
}

bool Audio_PlayHostedTrack(MusicOrigin_t origin, unsigned index, unsigned playlist)
{
    Request_t request = { .command = AUDIO_HOSTED_TRACK_PLAY, .value = index,
        .hosted_track = { .origin = origin, .playlist = playlist } };
    return requests && origin > MUSIC_ORIGIN_LOCAL && origin < MUSIC_ORIGIN_COUNT &&
        index && index <= HOSTED_MUSIC_TRACK_LIMIT && playlist <= HOSTED_MUSIC_TRACK_LIMIT &&
        xQueueSend(requests, &request, 0) == pdTRUE;
}
