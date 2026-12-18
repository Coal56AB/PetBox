#include "speech_interrupt.h"

#include "esp_aec.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_vad.h"
#ifdef PETBOX_AUDIO_DIAG
#include "diagnostics/audio_probe.h"
#include "speech_afe_probe.h"
#include "speech_direction_probe.h"
#include "speech_echo_evidence.h"
#include "speech_echo_fit.h"
#include "speech_echo_spectrum.h"
#include "esp_timer.h"
#include "esp_vadn_models.h"
#endif
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/queue.h"
#include "freertos/task.h"

#include <stdatomic.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

enum {
    INTERRUPT_RATE = 16000,          // Частота PCM, Гц
    INTERRUPT_BLOCK_MS = 10,        // Длительность блока VAD, мс
    INTERRUPT_AEC_SAMPLES = 512,    // Отсчётов кадра SR_HIGH_PERF
    INTERRUPT_INPUT_BLOCKS = 12,    // Максимум блоков в очереди DSP
    INTERRUPT_CLEAN_BLOCKS = 12,    // Максимум блоков непрерывного выхода для WakeNet
    INTERRUPT_COMMAND_GAIN_Q15 = 11627, // Ослабление первого канала на 9 дБ, Q15
    INTERRUPT_WORKING_HISTORY = 24, // Предыстория рабочей команды, блоки
#ifdef PETBOX_AUDIO_DIAG
    INTERRUPT_HISTORY_BLOCKS = 144, // Предыстория ответа, блоки
    INTERRUPT_OUTPUT_BLOCKS = 156,  // Предыстория и очередь продолжения, блоки
    INTERRUPT_MUSIC_HISTORY = 48,   // Предыстория музыкальной команды, блоки
    INTERRUPT_DIRECTION_BLOCKS = 16, // Метки направленного признака до выдачи AEC
    INTERRUPT_DIRECTION_POWER_BLOCKS = 10, // Окно энергии очищенного сигнала, блоки
    INTERRUPT_DIRECTION_POWER_NEEDED = 3,  // Минимум блоков выше порога энергии в окне
#else
    INTERRUPT_HISTORY_BLOCKS = SPEECH_INTERRUPT_REPLY_HISTORY, // Блоков очищенной предыстории
    INTERRUPT_OUTPUT_BLOCKS = SPEECH_INTERRUPT_REPLY_HISTORY + 12, // Предыстория и продолжение, блоки
#endif
    INTERRUPT_STACK_BYTES = 8192,   // Стек задачи DSP в PSRAM, байт
    INTERRUPT_WARM_BLOCKS = 24,     // Блоки активного вывода для адаптации фильтра
    INTERRUPT_VOTE_BLOCKS = 20,     // Окно оценки речи, блоки
    INTERRUPT_VOTES_NEEDED = 5,     // Минимум речевых блоков в окне
    INTERRUPT_NAME_START_VOTES = 12, // Подтверждения ослабления эха в окне 32 блоков
    INTERRUPT_NAME_HOLD_BLOCKS = 40, // Продолжение короткого имени после двух подтверждённых блоков
    INTERRUPT_NAME_HOLD_PAUSE = 30,  // Пауза между проверками короткого имени, блоки
    INTERRUPT_REPLY_VOTES = 2,      // Блоки для паузы перед проверкой внешнего голоса
    INTERRUPT_REPLY_WEAK_VOTES = 4, // Блоки тихой речи перед проверочной паузой громкого ответа
    INTERRUPT_REPLY_WEAK_MAX_RMS = 180, // Верхняя граница слабого остатка, PCM16
    INTERRUPT_REPLY_SETTLE_BLOCKS = 60, // Начальная адаптация до слабого кандидата, блоки по 10 мс
    INTERRUPT_MIN_RMS = 95,          // Минимальная амплитуда очищенной речи, PCM16
    INTERRUPT_REPLY_MIN_RMS = 60,    // Нижний порог ответа до проверки в паузе, PCM16
    INTERRUPT_CLIP_LEVEL = 30000,   // Абсолютная амплитуда клиппинга входа, PCM16
    INTERRUPT_CLIPPED_MAX = 3,      // Допустимое число ограниченных отсчётов в блоке
    INTERRUPT_PLATEAU_LEVEL = 22000, // Амплитуда проверки плоской вершины, PCM16
    INTERRUPT_PLATEAU_DELTA = 40,   // Допустимое изменение отсчёта плоской вершины, PCM16
    INTERRUPT_CLIP_TAIL = 3,         // Защитное окно после блока с насыщением, блоки
    INTERRUPT_ACTIVE_REF_RMS = 120, // Среднеквадратичная амплитуда активного вывода, PCM16
    INTERRUPT_DECIMATION = 4,       // Шаг усреднения для оценки корреляции, отсчёты
    INTERRUPT_CORR_BLOCK = SPEECH_INTERRUPT_SAMPLES / INTERRUPT_DECIMATION,
    INTERRUPT_REF_HISTORY = 128,   // Кольцо опорных усреднённых отсчётов, 32 мс
    INTERRUPT_LEAD_BINS = 8,        // 2 мс микрофон опережает оценку времени опоры
    INTERRUPT_LAG_BINS = 80,        // 20 мс остаточного запаздывания эха
};

typedef struct {
    unsigned generation;                              // Номер непрерывной сессии
    unsigned sequence;                                // Идентификатор исходного блока, ноль вне прогона
    SpeechInterruptProfile_t profile;                 // Рабочий тракт обработки блока
    bool loud_reply;                                  // Голосовой ответ звучит на верхнем участке шкалы
    bool music_ducked;                                // Подтверждённое приглушение музыкального кандидата
    bool hosted_music;                                // Громкая музыка Яндекса или VK на аналоговой опоре
    bool raw_clipped[SPEECH_INTERRUPT_SAMPLES];       // Насыщение любого входа до пространственного FIR
#ifdef PETBOX_AUDIO_DIAG
    SpeechInterruptDiagMode_t mode;                   // Режим сравнения в диагностической сборке
    int16_t raw_first[SPEECH_INTERRUPT_SAMPLES];      // Первый микрофон до пространственного FIR
    int16_t mic_second[SPEECH_INTERRUPT_SAMPLES];     // Второй микрофон по времени
#endif
    int16_t mic_first[SPEECH_INTERRUPT_SAMPLES];      // Первый микрофон по времени
    int16_t mic_wake[SPEECH_INTERRUPT_SAMPLES];       // Разность микрофонов для WakeNet, PCM16
    int16_t reference[SPEECH_INTERRUPT_SAMPLES];        // Отсчёты синхронного вывода
} InterruptInput_t;

typedef struct {
    unsigned generation;                              // Номер непрерывной сессии
    unsigned sequence;                                // Идентификатор первого исходного отсчёта блока
    unsigned clean_index;                             // Позиция блока в непрерывном выходе
    int16_t samples[SPEECH_INTERRUPT_SAMPLES];          // Очищенные отсчёты по времени
    bool speech;                                      // Речь в очищенном блоке
    bool name_voice;                                  // Признак речи только для границ локального имени
} InterruptOutput_t;

enum { REFERENCE_TAPS = 128 }; // Отводы линейной модели динамика
enum { WAKE_CLARITY_TAPS = 7 }; // Отводы коррекции входа WakeNet

typedef struct {
    float weights[REFERENCE_TAPS];       // Отводы от старого отсчёта к новому
    float raw[REFERENCE_TAPS * 2];       // Кольцо опоры с непрерывной копией
    float white[REFERENCE_TAPS * 2];     // Кольцо предыскажённой опоры с копией
    float previous_ref;                 // Прошлый отсчёт опоры, PCM16
    float previous_mic;                 // Прошлый отсчёт микрофона, PCM16
    float power;                        // Мощность предыскажённой опоры, PCM16 в квадрате
    float prediction_power;             // Энергия оценки эха за блок, PCM16 в квадрате
    float error_power;                  // Энергия остатка за блок, PCM16 в квадрате
    float prediction_dot;               // Корреляция оценки эха и остатка за блок
    unsigned next;                      // Следующая позиция в кольце
    unsigned learned;                   // Отсчёты от начала настройки
    unsigned training_updates;          // Начальные шаги фильтра при активной аналоговой опоре
    unsigned tracking_samples;          // Отсчёты незавершённого блока оценки
    bool tracking;                      // Разрешение подстройки после начальной настройки
} ReferenceFilter_t;

#ifdef PETBOX_AUDIO_DIAG
typedef struct {
    int16_t mic;       // Усреднённый отсчёт двух микрофонов
    int16_t reference; // Отсчёт опоры в исходной временной шкале
    unsigned sequence; // Номер исходного блока
    bool clipped;      // Клиппинг хотя бы одного микрофона
} SpectrumStamp_t;

typedef struct {
    int64_t posted_us;   // Время постановки оценки в очередь, мкс
    unsigned generation; // Поколение входного потока DSP
    unsigned first;      // Первый блок переданного запроса, 10 мс
    unsigned last;       // Последний блок переданного запроса, 10 мс
} EchoEvidenceRequest_t;
#endif

typedef struct {
    _Alignas(16) int16_t mic[INTERRUPT_AEC_SAMPLES];       // Микрофон, кадр AEC
    _Alignas(16) int16_t reference[INTERRUPT_AEC_SAMPLES]; // Опорный вывод, кадр AEC
    _Alignas(16) int16_t output[INTERRUPT_AEC_SAMPLES];    // Очищенный кадр AEC
    int16_t reply_linear[INTERRUPT_AEC_SAMPLES];          // Остаток до нелинейного этапа AEC, PCM16
    int16_t reply_history[SPEECH_INTERRUPT_SAMPLES];      // Отсчёты предыстории подтверждённого перебивания
    _Alignas(16) int16_t mic_wake[INTERRUPT_AEC_SAMPLES];  // Пространственный вход AEC для WakeNet
    _Alignas(16) int16_t output_wake[INTERRUPT_AEC_SAMPLES]; // Очищенный кадр AEC для WakeNet
    unsigned sequence[INTERRUPT_AEC_SAMPLES];             // Метки входных блоков по отсчётам
    bool raw_clipped[INTERRUPT_AEC_SAMPLES];              // Насыщение микрофонов по отсчётам кадра
#ifdef PETBOX_AUDIO_DIAG
    _Alignas(16) int16_t mic_second[INTERRUPT_AEC_SAMPLES]; // Второй микрофон, кадр AEC
    _Alignas(16) int16_t output_second[INTERRUPT_AEC_SAMPLES]; // Выход независимого AEC второго микрофона
    _Alignas(16) int16_t dual_mic[INTERRUPT_AEC_SAMPLES * 2]; // Планарные входные каналы двухмикрофонного AEC
    _Alignas(16) int16_t dual_output[INTERRUPT_AEC_SAMPLES * 2]; // Планарные выходные каналы AEC
#endif
    InterruptOutput_t history[INTERRUPT_HISTORY_BLOCKS];  // Кольцо по порядку времени
    InterruptOutput_t block;                            // Сборка блока VAD
    InterruptOutput_t wake_block;                       // Сборка блока WakeNet
    int16_t wake_clarity[WAKE_CLARITY_TAPS];              // История очищенных отсчётов, от нового к старому
    unsigned filled;                                    // Отсчёты текущего кадра AEC
    unsigned block_samples;                             // Отсчёты текущего блока VAD
    unsigned history_next;                              // Позиция следующего блока в кольце
    unsigned history_count;                             // Сохранённые блоки кольца
    uint64_t clean_power;                                // Сумма квадратов очищенных отсчётов
    uint64_t echo_power;                                 // Сумма квадратов удалённого компонента
    uint64_t reference_power;                            // Сумма квадратов отсчётов вывода
    float recent_echo_power;                             // Спадающий максимум энергии недавнего эха
    float residual_ratio;                                // Оценка отношения остатка AEC к удалённому эху
    float recent_reference_power, duck_reference_power;  // Недавняя и исходная энергия опоры до приглушения
    int16_t near_short[INTERRUPT_CORR_BLOCK];              // Усреднённые отсчёты очищенного блока
    int16_t ref_short[INTERRUPT_REF_HISTORY];              // Кольцо усреднённых отсчётов вывода
    unsigned ref_next;                                   // Позиция записи в кольце опоры
    unsigned ref_count;                                  // Число действительных отсчётов в кольце опоры
    int mic_previous;                                    // Предыдущий отсчёт микрофона, PCM16
    int near_sum, ref_sum;                               // Суммы незавершённой группы усреднения
    unsigned clipped;                                    // Ограниченные отсчёты микрофона в блоке
    unsigned clip_tail;                                  // Оставшиеся защитные блоки после насыщения
    unsigned warm;                                       // Оставшиеся блоки адаптации
    unsigned votes;                                      // Речь по возрасту блока, младший бит новый
    unsigned reply_weak_votes;                           // Число последовательных блоков тихого остатка
    bool loud_reply;                                     // Усиленная проверка кандидата громкого ответа
    bool music_ducked;                                   // Подтверждённое приглушение текущего музыкального кандидата
    bool hosted_music;                                   // Громкая музыка Яндекса или VK на аналоговой опоре
    bool triggered;                                      // История опубликована в этой сессии
    aec_handle_t *wake_aec;                               // Независимое эхоподавление для WakeNet
    aec_handle_t *reply_aec;                              // Полнодуплексное эхоподавление ответа
    SpeechInterruptProfile_t profile;                    // Текущий рабочий тракт обработки
    vad_handle_t sensitive_vad;                          // VAD для тихого остаточного сигнала
    unsigned stable_echo;                                // Число блоков со слабым остаточным эхом
    uint32_t name_echo_votes;                             // Блоки ослабления эха в окне 32 по 10 мс
    unsigned name_hold, name_hold_pause;                  // Остаток проверки имени и паузы между проверками, блоки
    bool name_echo_ready, name_near_previous;             // Начальная проверка эха и предыдущий сильный блок имени
    ReferenceFilter_t linear_reference;                  // Линейная адаптивная модель динамика
#ifdef PETBOX_AUDIO_DIAG
    SpeechInterruptDiagMode_t mode;                     // Текущий режим сравнения
    SpeechInterruptDiagMode_t requested_mode;           // Запрошенный режим до проверки ресурсов
    unsigned quiet_reference;                          // Последовательные тихие блоки опоры
    aec_handle_t *duplex;                               // Экземпляр полнодуплексного AEC
    const esp_vadn_iface_t *vadnet;                     // Интерфейс нейросетевого VAD
    model_iface_data_t *vadnet_model;                   // Состояние VADNet
    int16_t vadnet_pcm[1024];                           // Отсчёты очередного кадра VADNet
    unsigned vadnet_size;                              // Размер кадра, отсчёты
    unsigned vadnet_filled;                            // Заполненная часть кадра, отсчёты
    bool vadnet_speech;                                // Результат последнего полного кадра
    SpeechEchoFit_t fitted_reference;                   // Модель по корреляциям микрофона и опоры
    SpeechEchoSpectrum_t *spectrum;                    // Частотная модель динамика
    SpectrumStamp_t spectrum_delay[SPEECH_ECHO_SPECTRUM_LATENCY]; // Метки отложенного выхода
    unsigned spectrum_next;                            // Индекс следующей метки выходного отсчёта
    unsigned spectrum_samples;                         // Число отсчётов до конца адаптации
    SpeechAfeProbe_t *afe;                              // Диагностический тракт ESP-SR AFE
    bool afe_failed;                                    // Тракт AFE недоступен в текущей пробе
    SpeechDirectionProbe_t *direction;                 // Дополнительный признак внешней речи
    unsigned direction_blocks[INTERRUPT_DIRECTION_BLOCKS]; // Метки блоков, прошедших направленную проверку
    unsigned direction_power;                         // Блоки очищенного сигнала выше порога энергии, по битам
    SpeechEchoEvidence_t *evidence;                    // Частотные огибающие опоры и очищенного запроса
    int16_t evidence_reference[SPEECH_INTERRUPT_SAMPLES]; // Отсчёты опоры текущего блока VAD
    EchoEvidenceRequest_t evidence_request;            // Границы текущей оценки
    int evidence_lag;                                  // Следующий сдвиг на 20 мс
    float evidence_best;                               // Наибольшая медиана корреляции или -2 без оценки
    unsigned evidence_peak_us;                         // Наибольшее время добавления признаков, мкс
    unsigned evidence_step_us;                         // Наибольшее время шага поиска сдвига, мкс
#endif
#ifdef PETBOX_SPEECH_INTERRUPT_DIAG
    unsigned blocks, active, speech, coherent, clipped_blocks, low_margin, near_blocks; // Счётчики решения
    unsigned adapting, clip_guard, vote_wait; // Блоки адаптации, защиты и ожидания голосов
    float max_corr, max_margin;                          // Пики корреляции в квадрате и отношения остатка к порогу
    unsigned last_clean, last_echo;                      // Средняя мощность последнего блока PCM16
#endif
} InterruptWorker_t;

static QueueHandle_t input_frames, output_frames, clean_frames;
static atomic_uint generation = 1;
static atomic_uint detected, broken;
static atomic_uint rearm; // Поколение, в котором завершён предыдущий речевой сегмент
static atomic_bool ready;
static unsigned reading; // Поколение чтения речевого сегмента
static unsigned clean_read_generation, clean_read_next; // Поколение и ожидаемая позиция выхода WakeNet
static unsigned clean_read_sequence; // Исходная метка последнего блока WakeNet
static bool feed_started; // Текущая сессия уже получила входной блок
static SpeechInterruptProfile_t feed_profile; // Тракт последнего входного блока

void SpeechInterrupt_Rearm(void)
{
    reading = 0;
    atomic_store(&rearm, atomic_load(&generation));
}

#ifdef PETBOX_AUDIO_DIAG
static atomic_uint diag_mode;
static atomic_bool diag_reply;
static atomic_uint diag_votes = INTERRUPT_VOTES_NEEDED; // Порог голосования в стендовой пробе
static atomic_bool diag_pause_gate; // Признак отбора блоков в естественных паузах ответа
static atomic_uint diag_mic_delay; // Задержка микрофонов для направленной пробы, отсчёты
static atomic_uint diag_resets, diag_overflows;
static QueueHandle_t diag_evidence_requests; // Последний завершённый музыкальный запрос

void SpeechInterrupt_DiagEchoScore(unsigned first, unsigned last)
{
    if (diag_evidence_requests && first && last >= first) {
        EchoEvidenceRequest_t request = {esp_timer_get_time(), atomic_load(&generation), first, last};
        xQueueOverwrite(diag_evidence_requests, &request);
    }
}

void SpeechInterrupt_SetDiagDetection(unsigned votes, bool pause_gate, bool reply, unsigned mic_delay)
{
    atomic_store(&diag_reply, reply);
    atomic_store(&diag_votes, votes ? votes : INTERRUPT_VOTES_NEEDED);
    atomic_store(&diag_pause_gate, pause_gate);
    atomic_store(&diag_mic_delay, mic_delay);
}
static int spatial_previous; // Предыдущий отсчёт первого микрофона, PCM16
static float spatial_weight; // Коэффициент эха второго микрофона относительно первого
#endif

// Отводы k соответствуют отсчётам второго микрофона n-k, оценка на встроенной мелодии стенда.
static const float spatial_fir[] = {
    1.965082f, -0.073745f, -0.350155f, -0.550053f, 0.234929f, -0.022158f, 0.581238f, -0.159184f,
    0.171648f, -0.263893f, -0.361664f, -0.562025f, 0.538626f, 0.436915f, 0.604522f, -0.841182f,
};
enum { SPATIAL_TAPS = sizeof(spatial_fir) / sizeof(*spatial_fir) };
static int16_t spatial_fixed_history[SPATIAL_TAPS]; // Последние отсчёты микрофона 2, PCM16
static unsigned spatial_fixed_next; // Позиция записи в кольце фиксированного FIR

// Оценка по двум контрольным записям без внешней речи, с запасом на фазу между микрофонами.
static const float spatial_wide[] = {
    -0.01567505f, 0.14343106f, -0.06680222f, 0.27348717f, 0.92928090f, 0.36032770f, -0.32868169f, 0.12946279f,
    0.08915527f, -0.16581156f, 0.12907846f, 0.00953003f, -0.05071862f, 0.08874827f, -0.15714469f, -0.19477760f,
    0.08041265f, 0.24362526f, -0.05799861f, -0.16386210f, -0.02838544f, 0.08270909f, 0.03909916f, -0.07179365f,
    -0.03030555f, 0.02692747f, -0.03801386f, 0.04027511f, 0.00969587f, -0.04041104f, -0.05489016f, 0.05084247f,
    -0.00154968f, 0.01203018f, -0.02258183f, -0.03379508f, -0.03830098f, 0.08389088f, -0.00812549f, -0.02174256f,
    -0.04231824f, 0.03343260f, -0.02101681f, 0.00545522f, -0.00615656f, 0.01495479f, -0.00599721f, 0.02913874f,
    -0.03631682f, -0.00583735f, 0.00390037f, 0.01015141f, -0.03708452f, -0.00974348f, 0.01983238f, 0.01539687f,
    0.01470123f, -0.02982493f, -0.05674448f, -0.00310107f, 0.07296122f, 0.05075921f, -0.01611940f, -0.05809139f,
};
enum { SPATIAL_WIDE_TAPS = sizeof(spatial_wide) / sizeof(*spatial_wide), SPATIAL_WIDE_DELAY = 4 };
enum {
    SPATIAL_GAIN_BLOCKS = 20,      // Блоки подтверждённого эха для поправки усиления
    SPATIAL_GAIN_WINDOW = 100,     // Первые активные блоки музыки, до одной секунды воспроизведения
    SPATIAL_GAIN_MIN_RMS = 500,    // Нижняя амплитуда опоры и оценки эха, PCM16
    SPATIAL_GAIN_REF_LAG = 32,     // Максимальная задержка от отвода до микрофона, отсчёты
    SPATIAL_GAIN_RAMP_BLOCKS = 12  // Плавное применение поправки, блоки по 10 мс
};
static int16_t spatial_history[SPATIAL_WIDE_TAPS]; // Последние отсчёты микрофона 2, PCM16
static int16_t spatial_delay[SPATIAL_WIDE_DELAY]; // Задержка микрофона 1 для широкополосного FIR, PCM16
static unsigned spatial_next; // Индекс следующего отсчёта в кольце
static struct {
    float scale, target;              // Действующая и оценённая поправка чувствительности микрофонов
    float dot, power;                 // Сумма произведений и энергия оценки
    unsigned observed, accepted;     // Блоки с начала окна и число подтверждённых блоков эха
    unsigned ramp;                    // Оставшиеся блоки плавного изменения поправки
    bool enabled;                    // Тракт громкой музыки сервиса допускает настройку
} spatial_gain = { .scale = 1.0f, .target = 1.0f };

#ifdef PETBOX_AUDIO_DIAG
typedef struct {
    float auto_corr[SPATIAL_TAPS][SPATIAL_TAPS]; // Корреляции задержанных отсчётов микрофона 2, PCM16 в квадрате
    float cross_corr[SPATIAL_TAPS]; // Корреляция первого микрофона с задержанным вторым, PCM16 в квадрате
    float fit[SPATIAL_TAPS][SPATIAL_TAPS]; // Нижний треугольник разложения матрицы корреляций
    float weights[SPATIAL_TAPS]; // Действующие отводы FIR от текущего отсчёта к прошлым
    unsigned samples; // Число учтённых отсчётов за окно оценки
} SpatialFit_t;
static SpatialFit_t *spatial_fit; // Рабочая память оценки в PSRAM
#endif
static const unsigned caps = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;

static bool SpeakerReference(SpeechInterruptProfile_t profile)
{
    return profile == SPEECH_INTERRUPT_PROFILE_ANALOG || profile == SPEECH_INTERRUPT_PROFILE_REPLY;
}

static aec_handle_t *CreateDuplexAec(void)
{
    aec_config_t config = {
        .mic_num = 1, .ref_num = 1, .out_num = 1, .filter_length = 4, .sample_rate = INTERRUPT_RATE,
        .caps = caps, .mode = AEC_MODE_FD_HIGH_PERF, .nlp_level = AEC_NLP_LEVEL_AGGR,
    };
    aec_handle_t *aec = aec_create_from_config(&config);
    int samples = aec ? aec_get_chunksize(aec) : 0;
    if (samples > 0 && samples <= INTERRUPT_AEC_SAMPLES)
        return aec;
    if (aec)
        aec_destroy(aec);
    return NULL;
}

static void ResetWideSpatial(void)
{
    memset(spatial_history, 0, sizeof(spatial_history));
    memset(spatial_delay, 0, sizeof(spatial_delay));
    spatial_next = 0;
    memset(&spatial_gain, 0, sizeof(spatial_gain));
    spatial_gain.scale = spatial_gain.target = 1.0f;
}

static void ClearBlock(InterruptWorker_t *worker)
{
    worker->clean_power = 0;
    worker->echo_power = 0;
    worker->reference_power = 0;
    worker->near_sum = worker->ref_sum = 0;
    worker->clipped = 0;
    worker->block_samples = 0;
}

#ifdef PETBOX_AUDIO_DIAG
void SpeechInterrupt_SetDiagMode(SpeechInterruptDiagMode_t mode)
{
    spatial_previous = 0;
    spatial_weight = 1.0f;
    ResetWideSpatial();
    memset(spatial_fixed_history, 0, sizeof(spatial_fixed_history));
    spatial_fixed_next = 0;
    heap_caps_free(spatial_fit);
    spatial_fit = NULL;
    if (mode == SPEECH_INTERRUPT_DIAG_ADAPTIVE_FIR || mode == SPEECH_INTERRUPT_DIAG_ADAPTIVE_FIR_AEC) {
        spatial_fit = heap_caps_calloc(1, sizeof(*spatial_fit), caps);
        if (spatial_fit)
            spatial_fit->weights[0] = 1.0f;
        else
            ESP_LOGW("interrupt", "Adaptive diagnostic FIR unavailable");
    }
    atomic_store(&diag_mode, mode);
}

void SpeechInterrupt_DiagCounters(unsigned *resets, unsigned *overflows)
{
    if (resets)
        *resets = atomic_load(&diag_resets);
    if (overflows)
        *overflows = atomic_load(&diag_overflows);
}
#endif

/* Состояние фильтра сохраняется, а пороги и фрагменты прошлого ответа сбрасываются. */
#ifdef PETBOX_AUDIO_DIAG
bool SpeechInterrupt_DiagUsesAfe(SpeechInterruptDiagMode_t mode)
{
    return mode == SPEECH_INTERRUPT_DIAG_AFE_SR || mode == SPEECH_INTERRUPT_DIAG_AFE_FD ||
        mode == SPEECH_INTERRUPT_DIAG_AFE_FD_NORMAL || mode == SPEECH_INTERRUPT_DIAG_AFE_DENOISE;
}

static bool FittedDiagMode(SpeechInterruptDiagMode_t mode)
{
    return mode == SPEECH_INTERRUPT_DIAG_REFERENCE_FIT || mode == SPEECH_INTERRUPT_DIAG_FITTED_TRACKING ||
        mode == SPEECH_INTERRUPT_DIAG_FITTED_VADNET;
}

static bool UsesDuplexMode(SpeechInterruptDiagMode_t mode)
{
    return mode == SPEECH_INTERRUPT_DIAG_WIDE_FIR_AGGR ||
        mode == SPEECH_INTERRUPT_DIAG_WIDE_FIR_SENSITIVE ||
        mode == SPEECH_INTERRUPT_DIAG_DIRECTIONAL_REPLY;
}

/* Размер входного кадра задаёт модель, блок подавителя короче. */
static bool VadNetSpeech(InterruptWorker_t *worker, const int16_t *samples)
{
    if (!worker->vadnet_model)
        return false;
    for (unsigned index = 0; index < SPEECH_INTERRUPT_SAMPLES; ++index) {
        worker->vadnet_pcm[worker->vadnet_filled++] = samples[index];
        if (worker->vadnet_filled == worker->vadnet_size) {
            worker->vadnet_speech =
                worker->vadnet->detect(worker->vadnet_model, worker->vadnet_pcm) == VAD_SPEECH;
            worker->vadnet_filled = 0;
        }
    }
    return worker->vadnet_speech;
}
#endif

static bool TracksReference(const InterruptWorker_t *worker)
{
#ifdef PETBOX_AUDIO_DIAG
    if (worker->mode == SPEECH_INTERRUPT_DIAG_REFERENCE_TRACKING)
        return true;
#endif
    return worker->profile == SPEECH_INTERRUPT_PROFILE_ANALOG;
}

static bool UsesSensitiveDetector(const InterruptWorker_t *worker)
{
#ifdef PETBOX_AUDIO_DIAG
    if (worker->mode >= SPEECH_INTERRUPT_DIAG_WIDE_FIR_SENSITIVE)
        return true;
#endif
    return SpeakerReference(worker->profile);
}

static void StartStream(InterruptWorker_t *worker, unsigned current)
{
    ClearBlock(worker);
    worker->block.generation = current;
    worker->block.clean_index = 0;
    worker->wake_block.generation = current;
    worker->wake_block.clean_index = 0;
    worker->wake_block.speech = false;
    worker->wake_block.name_voice = false;
    memset(worker->wake_clarity, 0, sizeof(worker->wake_clarity));
    worker->filled = 0;
    worker->history_next = 0;
    worker->history_count = 0;
    worker->votes = 0;
    worker->reply_weak_votes = 0;
    worker->mic_previous = 0;
    worker->clip_tail = 0;
    worker->ref_next = worker->ref_count = 0;
    worker->recent_echo_power = 0.0f;
    worker->recent_reference_power = worker->duck_reference_power = 0.0f;
    worker->residual_ratio = 0.01f;
    worker->warm = INTERRUPT_WARM_BLOCKS;
    worker->triggered = false;
    worker->stable_echo = 0;
    worker->name_echo_votes = 0;
    worker->name_hold = worker->name_hold_pause = 0;
    worker->name_echo_ready = worker->name_near_previous = false;
    memset(&worker->linear_reference, 0, sizeof(worker->linear_reference));
#ifdef PETBOX_AUDIO_DIAG
    worker->quiet_reference = 0;
    worker->evidence_request = (EchoEvidenceRequest_t){0};
    worker->evidence_peak_us = worker->evidence_step_us = 0;
    if (worker->evidence)
        SpeechEchoEvidence_Reset(worker->evidence);
    if (FittedDiagMode(worker->mode)) {
        memset(&worker->fitted_reference, 0, sizeof(worker->fitted_reference));
        worker->fitted_reference.tracking = worker->mode != SPEECH_INTERRUPT_DIAG_REFERENCE_FIT;
    }
    worker->vadnet_filled = 0;
    worker->vadnet_speech = false;
    if (worker->vadnet_model)
        worker->vadnet->clean(worker->vadnet_model);
    if (worker->spectrum)
        SpeechEchoSpectrum_Reset(worker->spectrum);
    if (worker->direction)
        SpeechDirectionProbe_Reset(worker->direction, atomic_load(&diag_mic_delay));
    memset(worker->direction_blocks, 0, sizeof(worker->direction_blocks));
    worker->direction_power = 0;
    worker->spectrum_next = 0;
    worker->spectrum_samples = 0;
    if (SpeechInterrupt_DiagUsesAfe(worker->mode))
        worker->afe_failed = worker->afe && !SpeechAfeProbe_Reset(worker->afe);
#endif
#ifdef PETBOX_SPEECH_INTERRUPT_DIAG
    worker->blocks = worker->active = worker->speech = worker->coherent = worker->clipped_blocks = 0;
    worker->low_margin = worker->near_blocks = 0;
    worker->adapting = worker->clip_guard = worker->vote_wait = 0;
    worker->max_corr = worker->max_margin = 0.0f;
    worker->last_clean = worker->last_echo = 0;
#endif
}

static bool Send(InterruptOutput_t *block)
{
    if (block->generation != atomic_load(&generation))
        return false;
    if (xQueueSend(output_frames, block, 0) == pdTRUE)
        return true;
#ifdef PETBOX_AUDIO_DIAG
    atomic_fetch_add(&diag_overflows, 1);
#endif
    atomic_store(&broken, block->generation);
    return false;
}

/* На каждой задержке сравнивается общая часть блока и фактически прошедшего вывода. */
static float PeakCorrelation(const InterruptWorker_t *worker)
{
    float peak = 0.0f;
    for (int lag = -INTERRUPT_LEAD_BINS; lag <= INTERRUPT_LAG_BINS; ++lag) {
        int first = lag < 0 ? -lag : 0;
        int last = INTERRUPT_CORR_BLOCK;
        if (INTERRUPT_CORR_BLOCK + lag > (int)worker->ref_count)
            first = INTERRUPT_CORR_BLOCK + lag - worker->ref_count;
        if (last - first < INTERRUPT_CORR_BLOCK - INTERRUPT_LEAD_BINS)
            continue;
        int64_t dot = 0;
        uint64_t clean = 0, reference = 0;
        for (int sample = first; sample < last; ++sample) {
            unsigned index = (worker->ref_next + INTERRUPT_REF_HISTORY - INTERRUPT_CORR_BLOCK +
                sample - lag) % INTERRUPT_REF_HISTORY;
            int near = worker->near_short[sample];
            int ref = worker->ref_short[index];
            dot += near * ref;
            clean += near * near;
            reference += ref * ref;
        }
        if (clean && reference >= (unsigned)(last - first) * INTERRUPT_ACTIVE_REF_RMS * INTERRUPT_ACTIVE_REF_RMS) {
            float cross = (float)dot;
            float ratio = cross * cross / ((float)clean * (float)reference);
            if (ratio > peak)
                peak = ratio;
        }
    }
    return peak;
}

#ifdef PETBOX_SPEECH_INTERRUPT_DIAG
static void Report(const InterruptWorker_t *worker, const char *event)
{
    ESP_LOGI("interrupt", "%s gen=%u blocks=%u ref=%u warm=%u vad=%u coherent=%u clip=%u low_margin=%u near=%u "
        "adapting=%u clip_guard=%u vote_wait=%u "
        "corr_x1000=%u margin_x100=%u ratio_x1000=%u clean_power=%u echo_power=%u",
        event, worker->block.generation, worker->blocks, worker->active, worker->warm, worker->speech,
        worker->coherent, worker->clipped_blocks, worker->low_margin, worker->near_blocks,
        worker->adapting, worker->clip_guard, worker->vote_wait,
        (unsigned)(worker->max_corr * 1000), (unsigned)(worker->max_margin * 100),
        (unsigned)(worker->residual_ratio * 1000), worker->last_clean, worker->last_echo);
}
#endif

/* Голос должен выделяться над измеренным остатком динамика и не повторять его форму. */
static void CompleteBlock(InterruptWorker_t *worker, vad_handle_t vad)
{
    unsigned current = worker->block.generation;
#ifdef PETBOX_AUDIO_DIAG
    if (worker->evidence) {
        int64_t start = esp_timer_get_time();
        SpeechEchoEvidence_Push(worker->evidence, worker->block.sequence, worker->block.samples,
            worker->evidence_reference);
        unsigned elapsed = (unsigned)(esp_timer_get_time() - start);
        if (elapsed > worker->evidence_peak_us)
            worker->evidence_peak_us = elapsed;
    }
#endif
    if (atomic_load(&rearm) == current) {
        xQueueReset(output_frames);
        worker->triggered = false;
        // Повторная проверка в том же ответе использует слышанное до первой паузы.
        if (worker->profile != SPEECH_INTERRUPT_PROFILE_REPLY)
            worker->history_count = 0;
        worker->votes = 0;
        worker->reply_weak_votes = 0;
        atomic_store(&detected, 0);
        unsigned pending = current;
        atomic_compare_exchange_strong(&rearm, &pending, 0);
    }
    bool speech;
#ifdef PETBOX_AUDIO_DIAG
    if (worker->mode == SPEECH_INTERRUPT_DIAG_FITTED_VADNET)
        speech = VadNetSpeech(worker, worker->block.samples);
    else
#endif
        speech = vad_process(vad, worker->block.samples, INTERRUPT_RATE, INTERRUPT_BLOCK_MS) == VAD_SPEECH;
    bool reference_active = worker->reference_power >=
        SPEECH_INTERRUPT_SAMPLES * INTERRUPT_ACTIVE_REF_RMS * INTERRUPT_ACTIVE_REF_RMS;
    bool saturated = worker->clipped > INTERRUPT_CLIPPED_MAX;
    if (!worker->triggered) {
        if (saturated)
            worker->clip_tail = INTERRUPT_CLIP_TAIL;
        else if (worker->clip_tail)
            --worker->clip_tail;
    }
    float peak_corr = speech ? PeakCorrelation(worker) : 0.0f;
    bool coherent_echo = peak_corr >= 0.38f;
    float echo = (float)worker->echo_power;
    float residual = (float)worker->clean_power;
    unsigned min_rms = worker->profile == SPEECH_INTERRUPT_PROFILE_REPLY ? INTERRUPT_REPLY_MIN_RMS :
        INTERRUPT_MIN_RMS;
    bool stable = true;
    if (UsesSensitiveDetector(worker)) {
        // Порог снижается после серии активных блоков с ослаблением не менее 18 дБ.
        // Аналоговый отвод и микрофон имеют разное усиление. Модель оценивает эхо в шкале микрофона.
        float reference = (float)worker->reference_power;
        if (worker->profile == SPEECH_INTERRUPT_PROFILE_ANALOG && echo > reference)
            reference = echo;
        if (worker->stable_echo < 12 && reference_active) {
            if (residual * 64.0f <= reference)
                ++worker->stable_echo;
            else
                worker->stable_echo = 0;
        }
        stable = worker->stable_echo >= 12;
        // Локальное имя допускает прерывистую подтверждённую адаптацию, пока основной тракт ещё не стабилен.
        if (worker->hosted_music && !stable && !worker->music_ducked) {
            worker->name_echo_votes = (worker->name_echo_votes << 1) |
                (reference_active && residual * 64.0f <= reference);
            if (__builtin_popcount(worker->name_echo_votes) >= INTERRUPT_NAME_START_VOTES)
                worker->name_echo_ready = true;
        }
        min_rms = 40;
    }
#ifdef PETBOX_AUDIO_DIAG
    if (FittedDiagMode(worker->mode))
        stable = stable && worker->fitted_reference.ready;
    if (worker->mode == SPEECH_INTERRUPT_DIAG_SPECTRUM)
        stable = stable && worker->spectrum_samples >= 100 * SPEECH_ECHO_SPECTRUM_LATENCY;
#endif
    float decayed = worker->recent_echo_power * 0.88f;
    bool warming = worker->warm != 0;
    // В начале внешней реплики VAD запаздывает. Резкий некогерентный остаток не меняет порог перебивания.
    bool learn_residual = !speech && (worker->profile != SPEECH_INTERRUPT_PROFILE_REPLY ||
        residual <= echo * worker->residual_ratio * 2.0f);
    if (!worker->triggered) {
        worker->recent_echo_power = echo > decayed ? echo : decayed;
        if (reference_active && !saturated && echo >= SPEECH_INTERRUPT_SAMPLES * INTERRUPT_MIN_RMS * INTERRUPT_MIN_RMS &&
            (warming || coherent_echo || learn_residual)) {
            float sample = residual / echo;
            if (sample < 0.005f)
                sample = 0.005f;
            if (sample > 0.18f)
                sample = 0.18f;
            worker->residual_ratio += (sample - worker->residual_ratio) * 0.125f;
        }
    }
    if (!worker->triggered && warming && reference_active && !saturated)
        --worker->warm;

    float echo_floor = worker->recent_echo_power * worker->residual_ratio * 3.5f;
    float reference_power = (float)worker->reference_power;
    bool duck_floor = false;
    if (worker->music_ducked && worker->profile == SPEECH_INTERRUPT_PROFILE_ANALOG && worker->triggered) {
        if (!worker->duck_reference_power)
            worker->duck_reference_power = fmaxf(worker->recent_reference_power, reference_power);
        // Только измеренное падение опоры на 10 дБ разрешает меньший порог. Оценка остатка остаётся замороженной.
        if (worker->duck_reference_power > 0 && reference_power <= worker->duck_reference_power * .1f) {
            echo_floor *= reference_power / worker->duck_reference_power;
            duck_floor = true;
        }
    } else
        worker->duck_reference_power = 0;
    worker->recent_reference_power = fmaxf(reference_power, worker->recent_reference_power * .88f);
    float minimum = SPEECH_INTERRUPT_SAMPLES * min_rms * min_rms;
    float threshold = echo_floor > minimum ? echo_floor : minimum;
    bool clip_guard = saturated || worker->clip_tail != 0;
    bool near_end = stable && !warming && speech && !coherent_echo && !clip_guard && residual > threshold;
#ifdef PETBOX_AUDIO_DIAG
    if (reference_active)
        worker->quiet_reference = 0;
    else if (worker->quiet_reference < 3)
        ++worker->quiet_reference;
    if (atomic_load_explicit(&diag_pause_gate, memory_order_relaxed) && worker->quiet_reference < 3)
        near_end = false;
#endif
    bool name_voice = near_end;
    if (worker->hosted_music && worker->profile == SPEECH_INTERRUPT_PROFILE_ANALOG && !stable &&
        worker->name_echo_ready && !worker->music_ducked && !warming) {
        bool voiced = speech && !coherent_echo && !clip_guard;
        bool strong = voiced && residual > threshold;
        if (worker->name_hold_pause)
            --worker->name_hold_pause;
        // Два соседних сильных блока поддерживают короткую проверку слабых слогов имени.
        if (strong && worker->name_near_previous && !worker->name_hold_pause) {
            worker->name_hold = INTERRUPT_NAME_HOLD_BLOCKS;
            worker->name_hold_pause = INTERRUPT_NAME_HOLD_BLOCKS + INTERRUPT_NAME_HOLD_PAUSE;
        }
        name_voice = strong || (worker->name_hold && voiced);
        if (worker->name_hold)
            --worker->name_hold;
        worker->name_near_previous = strong;
    } else {
        worker->name_hold = worker->name_hold_pause = 0;
        worker->name_near_previous = false;
    }
    worker->block.speech = speech && !coherent_echo;
    if ((worker->wake_aec || SpeakerReference(worker->profile)) &&
        current == atomic_load(&generation)) {
        worker->wake_block.speech = near_end;
        worker->wake_block.name_voice = name_voice;
        // Переполнение отмечается разрывом при чтении следующего доступного блока.
        BaseType_t queued = xQueueSend(clean_frames, &worker->wake_block, 0);
        ++worker->wake_block.clean_index;
#ifdef PETBOX_AUDIO_DIAG
        if (queued != pdTRUE)
            atomic_fetch_add(&diag_overflows, 1);
#else
        (void)queued;
#endif
    }
#ifdef PETBOX_AUDIO_DIAG
    unsigned flags = 0;
    if (!speech)
        flags |= SPEECH_INTERRUPT_DIAG_VAD;
    if (coherent_echo)
        flags |= SPEECH_INTERRUPT_DIAG_COHERENT;
    if (clip_guard)
        flags |= SPEECH_INTERRUPT_DIAG_CLIP_GUARD;
    if (speech && residual <= threshold)
        flags |= SPEECH_INTERRUPT_DIAG_LOW_MARGIN;
    if (warming)
        flags |= SPEECH_INTERRUPT_DIAG_WARMING;
    if (near_end)
        flags |= SPEECH_INTERRUPT_DIAG_NEAR;
    if (name_voice && !near_end)
        flags |= SPEECH_INTERRUPT_DIAG_NAME_START;
    if (duck_floor)
        flags |= SPEECH_INTERRUPT_DIAG_DUCK_FLOOR;
#else
    (void)duck_floor;
#endif
    if (!worker->triggered || worker->profile == SPEECH_INTERRUPT_PROFILE_REPLY) {
        worker->history[worker->history_next] = worker->block;
        if (worker->profile == SPEECH_INTERRUPT_PROFILE_REPLY)
            memcpy(worker->history[worker->history_next].samples, worker->reply_history, sizeof(worker->reply_history));
        worker->history_next = (worker->history_next + 1) % INTERRUPT_HISTORY_BLOCKS;
        if (worker->history_count < INTERRUPT_HISTORY_BLOCKS)
            ++worker->history_count;
    }
    if (worker->triggered) {
        Send(&worker->block);
#ifdef PETBOX_AUDIO_DIAG
        AudioProbe_DspBlock(worker->block.sequence, worker->block.samples, flags);
#endif
        return;
    }
#ifdef PETBOX_SPEECH_INTERRUPT_DIAG
    ++worker->blocks;
    worker->active += reference_active;
    worker->speech += speech;
    worker->coherent += coherent_echo;
    worker->clipped_blocks += saturated;
    worker->low_margin += speech && residual <= threshold;
    worker->near_blocks += near_end;
    worker->adapting += warming;
    worker->clip_guard += clip_guard;
    if (peak_corr > worker->max_corr)
        worker->max_corr = peak_corr;
    if (residual / threshold > worker->max_margin)
        worker->max_margin = residual / threshold;
    worker->last_clean = worker->clean_power / SPEECH_INTERRUPT_SAMPLES;
    worker->last_echo = worker->echo_power / SPEECH_INTERRUPT_SAMPLES;
    if (worker->blocks % 30 == 0)
        Report(worker, "watch");
#endif
    if (saturated)
        worker->votes = 0;
    worker->votes = ((worker->votes << 1) | near_end) & ((1u << INTERRUPT_VOTE_BLOCKS) - 1);
    unsigned votes_needed = INTERRUPT_VOTES_NEEDED;
#ifdef PETBOX_AUDIO_DIAG
    votes_needed = atomic_load_explicit(&diag_votes, memory_order_relaxed);
#endif
    if (worker->profile == SPEECH_INTERRUPT_PROFILE_REPLY)
        votes_needed = INTERRUPT_REPLY_VOTES;
    bool trigger_candidate = near_end && (unsigned)__builtin_popcount(worker->votes) >= votes_needed;
    // При громком ответе порог остаточного эха скрывает несколько блоков внешней речи.
    // Четыре последовательных слабых речевых блока запускают проверку, подтверждение остаётся на сыром входе.
    bool weak_reply = worker->loud_reply && worker->profile == SPEECH_INTERRUPT_PROFILE_REPLY &&
        worker->wake_block.clean_index >= INTERRUPT_REPLY_SETTLE_BLOCKS && stable && !warming &&
        speech && !coherent_echo && !clip_guard && residual >= minimum && residual <= threshold &&
        residual <= SPEECH_INTERRUPT_SAMPLES * INTERRUPT_REPLY_WEAK_MAX_RMS * INTERRUPT_REPLY_WEAK_MAX_RMS;
    if (!weak_reply)
        worker->reply_weak_votes = 0;
    else if (worker->reply_weak_votes < INTERRUPT_REPLY_WEAK_VOTES)
        ++worker->reply_weak_votes;
    if (worker->reply_weak_votes >= INTERRUPT_REPLY_WEAK_VOTES)
        trigger_candidate = true;
#ifdef PETBOX_AUDIO_DIAG
    if (weak_reply)
        flags |= SPEECH_INTERRUPT_DIAG_WEAK_REPLY;
    unsigned sequence = worker->block.sequence;
    if (worker->mode == SPEECH_INTERRUPT_DIAG_DIRECTIONAL_REPLY) {
        // Направление с почти пустым очищенным выходом может совпасть с собственным эхом.
        worker->direction_power = ((worker->direction_power << 1) | (residual >= minimum && !clip_guard)) &
            ((1u << INTERRUPT_DIRECTION_POWER_BLOCKS) - 1u);
        if (sequence && worker->direction_blocks[sequence % INTERRUPT_DIRECTION_BLOCKS] == sequence) {
            flags |= SPEECH_INTERRUPT_DIAG_DIRECTION;
            if (!warming && !clip_guard &&
                __builtin_popcount(worker->direction_power) >= INTERRUPT_DIRECTION_POWER_NEEDED &&
                (!atomic_load_explicit(&diag_pause_gate, memory_order_relaxed) || worker->quiet_reference >= 3))
                trigger_candidate = true;
        }
    }
#endif
#ifdef PETBOX_SPEECH_INTERRUPT_DIAG
    worker->vote_wait += near_end && !trigger_candidate;
#endif
#ifdef PETBOX_AUDIO_DIAG
    if (trigger_candidate)
        flags |= SPEECH_INTERRUPT_DIAG_TRIGGER;
    AudioProbe_DspBlock(worker->block.sequence, worker->block.samples, flags);
#endif
    if (!trigger_candidate)
        return;

    unsigned history = worker->history_count;
    if (worker->profile == SPEECH_INTERRUPT_PROFILE_REPLY) {
        if (history > SPEECH_INTERRUPT_REPLY_HISTORY)
            history = SPEECH_INTERRUPT_REPLY_HISTORY;
    } else {
#ifdef PETBOX_AUDIO_DIAG
        bool working_history = worker->profile == SPEECH_INTERRUPT_PROFILE_ANALOG ||
            worker->profile == SPEECH_INTERRUPT_PROFILE_WAKE_12 ||
            atomic_load_explicit(&diag_mode, memory_order_relaxed) == SPEECH_INTERRUPT_DIAG_ECHO_EVIDENCE;
        unsigned music_history = working_history ? INTERRUPT_WORKING_HISTORY : INTERRUPT_MUSIC_HISTORY;
        if (!atomic_load_explicit(&diag_reply, memory_order_relaxed) && history > music_history)
            history = music_history;
#else
        if (history > INTERRUPT_WORKING_HISTORY)
            history = INTERRUPT_WORKING_HISTORY;
#endif
    }
    unsigned oldest = (worker->history_next + INTERRUPT_HISTORY_BLOCKS - history) %
        INTERRUPT_HISTORY_BLOCKS;
    for (unsigned index = 0; index < history; ++index) {
        if (!Send(&worker->history[(oldest + index) % INTERRUPT_HISTORY_BLOCKS]))
            return;
    }
    worker->triggered = true;
#ifdef PETBOX_SPEECH_INTERRUPT_DIAG
    Report(worker, "trigger");
#endif
    atomic_store(&detected, current);
}

/* Предыскажение выравнивает спектр при настройке. Из микрофонов вычитается исходная опора. */
static void FilterReference(InterruptWorker_t *worker, unsigned count, bool continuous)
{
    ReferenceFilter_t *filter = &worker->linear_reference;
    bool analog = worker->profile == SPEECH_INTERRUPT_PROFILE_ANALOG;
    for (unsigned index = 0; index < count; ++index) {
        float sample = worker->reference[index];
        float mic = worker->mic[index];
        float white = sample - 0.97f * filter->previous_ref;
        float old = filter->white[filter->next];
        filter->power += white * white - old * old;
        filter->raw[filter->next] = filter->raw[filter->next + REFERENCE_TAPS] = sample;
        filter->white[filter->next] = filter->white[filter->next + REFERENCE_TAPS] = white;
        filter->next = (filter->next + 1) % REFERENCE_TAPS;
        const float *raw = filter->raw + filter->next;
        const float *basis = filter->white + filter->next;
        float predicted = 0;
        for (unsigned tap = 0; tap < REFERENCE_TAPS; ++tap)
            predicted += filter->weights[tap] * raw[tap];
        float clean = mic - predicted;
        if (clean > INT16_MAX)
            clean = INT16_MAX;
        else if (clean < INT16_MIN)
            clean = INT16_MIN;
        worker->output[index] = (int16_t)clean;
        // Ожидание облачного потока не расходует начальную настройку на тишине.
        bool learning = analog ? filter->training_updates < INTERRUPT_RATE : filter->learned < 2 * INTERRUPT_RATE;
        if ((learning || filter->tracking) && !(filter->learned & 1u) && !worker->raw_clipped[index] &&
            filter->power > 100000.0f) {
            if (analog && learning)
                ++filter->training_updates;
            float error = mic - 0.97f * filter->previous_mic;
            for (unsigned tap = 0; tap < REFERENCE_TAPS; ++tap)
                error -= filter->weights[tap] * basis[tap];
            float step = learning ? 0.15f : 0.035f;
            float correction = step * error / (filter->power + 100000.0f);
            for (unsigned tap = 0; tap < REFERENCE_TAPS; ++tap)
                filter->weights[tap] += correction * basis[tap];
        }
        if (continuous) {
            filter->prediction_power += predicted * predicted;
            filter->error_power += clean * clean;
            filter->prediction_dot += predicted * clean;
            // Слабая подстройка продолжается только при коррелированном остатке эха.
            if (++filter->tracking_samples == SPEECH_INTERRUPT_SAMPLES) {
                filter->tracking = filter->prediction_power > 100000.0f &&
                    filter->prediction_dot * filter->prediction_dot >
                        0.07f * filter->prediction_power * filter->error_power;
                filter->prediction_power = filter->error_power = filter->prediction_dot = 0;
                filter->tracking_samples = 0;
            }
        }
        ++filter->learned;
        filter->previous_ref = sample;
        filter->previous_mic = mic;
    }
}

/* Очищенное пробуждение сохраняет метку первого отсчёта и не зависит от VAD команд. */
static void PublishWakeSample(InterruptWorker_t *worker, unsigned position, unsigned sequence, int16_t sample)
{
    InterruptOutput_t *block = &worker->wake_block;
    if (worker->profile == SPEECH_INTERRUPT_PROFILE_WAKE_12) {
        // Симметричная коррекция подчёркивает согласные, задержка составляет три отсчёта.
        int16_t *history = worker->wake_clarity;
        for (unsigned index = WAKE_CLARITY_TAPS - 1; index > 0; --index)
            history[index] = history[index - 1];
        history[0] = sample;
        int corrected = (45089 * history[3] - 1049 * (history[0] + history[6]) -
            3146 * (history[1] + history[5]) - 5243 * (history[2] + history[4])) / 32768;
        if (corrected > INT16_MAX)
            corrected = INT16_MAX;
        else if (corrected < INT16_MIN)
            corrected = INT16_MIN;
        sample = (int16_t)corrected;
    }
    if (position == 0)
        block->sequence = sequence;
    block->samples[position] = sample;
}

static void CleanFrame(InterruptWorker_t *worker, unsigned frame_samples, aec_handle_t *aec,
    aec_handle_t *aec_second, aec_handle_t *aec_dual, vad_handle_t vad)
{
    bool tracking = TracksReference(worker);
    bool reply_linear = false;
    if (tracking)
        FilterReference(worker, frame_samples, true);
#ifdef PETBOX_AUDIO_DIAG
    else if (worker->mode == SPEECH_INTERRUPT_DIAG_REFERENCE_NLMS)
        FilterReference(worker, frame_samples, false);
    else if (FittedDiagMode(worker->mode)) {
        for (unsigned index = 0; index < frame_samples; ++index)
            worker->output[index] = SpeechEchoFit_Sample(&worker->fitted_reference, worker->mic[index],
                worker->reference[index], worker->raw_clipped[index]);
    }
    else if (worker->mode == SPEECH_INTERRUPT_DIAG_SPECTRUM) {
        if (!worker->spectrum ||
            !SpeechEchoSpectrum_Process(worker->spectrum, worker->mic, worker->reference, worker->output)) {
            atomic_store(&broken, worker->block.generation);
            return;
        }
    } else if (worker->mode == SPEECH_INTERRUPT_DIAG_DUAL_AEC && aec_dual) {
        memcpy(worker->dual_mic, worker->mic, sizeof(worker->mic));
        memcpy(worker->dual_mic + INTERRUPT_AEC_SAMPLES, worker->mic_second, sizeof(worker->mic_second));
        aec_process(aec_dual, worker->dual_mic, worker->reference, worker->dual_output);
        for (unsigned index = 0; index < INTERRUPT_AEC_SAMPLES; ++index)
            worker->output[index] = (int16_t)(((int32_t)worker->dual_output[index] +
                worker->dual_output[INTERRUPT_AEC_SAMPLES + index]) / 2);
    }
    else if (worker->mode == SPEECH_INTERRUPT_DIAG_SPATIAL_FIR ||
        worker->mode == SPEECH_INTERRUPT_DIAG_ADAPTIVE_FIR || worker->mode == SPEECH_INTERRUPT_DIAG_WIDE_FIR)
        memcpy(worker->output, worker->mic, sizeof(worker->output));
    else if (worker->mode == SPEECH_INTERRUPT_DIAG_SPATIAL ||
        worker->mode == SPEECH_INTERRUPT_DIAG_LINEAR_AVERAGE || worker->mode == SPEECH_INTERRUPT_DIAG_WIDE_FIR_LINEAR)
        aec_linear_process(aec, worker->mic, worker->reference, worker->output);
#endif
    else if (worker->profile == SPEECH_INTERRUPT_PROFILE_REPLY && !worker->triggered &&
        aec == worker->reply_aec) {
        aec_linear_process(aec, worker->mic, worker->reference, worker->output);
        memcpy(worker->reply_linear, worker->output, frame_samples * sizeof(*worker->output));
        aec_nlp_process(aec, worker->output);
        reply_linear = true;
    } else
        aec_process(aec, worker->mic, worker->reference, worker->output);
#ifdef PETBOX_AUDIO_DIAG
    if (worker->mode == SPEECH_INTERRUPT_DIAG_INDEPENDENT_AVERAGE && aec_second) {
        aec_process(aec_second, worker->mic_second, worker->reference, worker->output_second);
        for (unsigned index = 0; index < INTERRUPT_AEC_SAMPLES; ++index)
            worker->output[index] = (int16_t)(((int32_t)worker->output[index] + worker->output_second[index]) / 2);
    }
#else
    (void)aec_second;
#endif
    if (worker->wake_aec)
        aec_process(worker->wake_aec, worker->mic_wake, worker->reference, worker->output_wake);
    for (unsigned i = 0; i < frame_samples; ++i) {
        int clean = worker->output[i];
        int ref = worker->reference[i];
        int mic = worker->mic[i];
        unsigned sequence = worker->sequence[i];
        bool raw_clipped = worker->raw_clipped[i];
#ifdef PETBOX_AUDIO_DIAG
        if (worker->mode == SPEECH_INTERRUPT_DIAG_SPECTRUM) {
            // Очередь меток компенсирует задержку синтеза с перекрытием.
            unsigned index = worker->spectrum_next;
            SpectrumStamp_t prior = {0};
            if (worker->spectrum_samples >= SPEECH_ECHO_SPECTRUM_LATENCY)
                prior = worker->spectrum_delay[index];
            worker->spectrum_delay[index] = (SpectrumStamp_t){mic, ref, sequence, raw_clipped};
            worker->spectrum_next = (index + 1) % SPEECH_ECHO_SPECTRUM_LATENCY;
            if (worker->spectrum_samples < 100 * SPEECH_ECHO_SPECTRUM_LATENCY) {
                if (worker->spectrum_samples++ < SPEECH_ECHO_SPECTRUM_LATENCY)
                    continue;
            }
            mic = prior.mic;
            ref = prior.reference;
            sequence = prior.sequence;
            raw_clipped = prior.clipped;
        }
        if (worker->mode == SPEECH_INTERRUPT_DIAG_INDEPENDENT_AVERAGE ||
            worker->mode == SPEECH_INTERRUPT_DIAG_DUAL_AEC)
            mic = (mic + worker->mic_second[i]) / 2;
#endif
        int echo = mic - clean;
#ifdef PETBOX_AUDIO_DIAG
        if (FittedDiagMode(worker->mode) || worker->mode == SPEECH_INTERRUPT_DIAG_SPECTRUM)
            echo = mic - clean / 8;
#endif
        unsigned position = worker->block_samples++;
        if (worker->wake_aec)
            PublishWakeSample(worker, position, sequence, worker->output_wake[i]);
        else if (SpeakerReference(worker->profile))
            PublishWakeSample(worker, position, sequence, clean);
        if (position == 0)
            worker->block.sequence = sequence;
        worker->block.samples[position] = clean;
        // Детектор получает очищенный сигнал. Предыстория сохраняет слабые начальные слоги.
        if (worker->profile == SPEECH_INTERRUPT_PROFILE_REPLY)
            worker->reply_history[position] = reply_linear ? (3 * clean + worker->reply_linear[i]) / 4 : clean;
#ifdef PETBOX_AUDIO_DIAG
        if (worker->evidence)
            worker->evidence_reference[position] = ref;
#endif
        worker->clean_power += clean * clean;
        worker->reference_power += ref * ref;
        worker->echo_power += (int64_t)echo * echo;
        worker->near_sum += clean;
        worker->ref_sum += ref;
        if (worker->block_samples % INTERRUPT_DECIMATION == 0) {
            worker->near_short[position / INTERRUPT_DECIMATION] = worker->near_sum / INTERRUPT_DECIMATION;
            worker->ref_short[worker->ref_next] = worker->ref_sum / INTERRUPT_DECIMATION;
            worker->near_sum = worker->ref_sum = 0;
            worker->ref_next = (worker->ref_next + 1) % INTERRUPT_REF_HISTORY;
            if (worker->ref_count < INTERRUPT_REF_HISTORY)
                ++worker->ref_count;
        }
        int delta = mic - worker->mic_previous;
        bool plateau = (mic >= INTERRUPT_PLATEAU_LEVEL || mic <= -INTERRUPT_PLATEAU_LEVEL) &&
            delta >= -INTERRUPT_PLATEAU_DELTA && delta <= INTERRUPT_PLATEAU_DELTA;
        bool clipped = plateau || mic >= INTERRUPT_CLIP_LEVEL || mic <= -INTERRUPT_CLIP_LEVEL || raw_clipped;
        if (clipped)
            ++worker->clipped;
        worker->mic_previous = mic;
        if (worker->block_samples == SPEECH_INTERRUPT_SAMPLES) {
            CompleteBlock(worker, vad);
            ClearBlock(worker);
        }
    }
}

#ifdef PETBOX_AUDIO_DIAG
/* Непрерывная проба WakeNet принимает выход AFE по метке исходного блока. */
static void RecordAfeBlock(void *context, const int16_t *clean, unsigned sequence)
{
    (void)context;
    AudioProbe_DspBlock(sequence, clean, 0);
}
#endif

static void ProcessInput(InterruptWorker_t *worker, const InterruptInput_t *input, aec_handle_t *aec,
    aec_handle_t **aec_second, aec_handle_t **aec_dual, vad_handle_t vad)
{
#ifdef PETBOX_AUDIO_DIAG
    if (worker->requested_mode != input->mode) {
        if (worker->vadnet_model) {
            worker->vadnet->destroy(worker->vadnet_model);
            worker->vadnet_model = NULL;
        }
        if (worker->spectrum) {
            SpeechEchoSpectrum_Destroy(worker->spectrum);
            worker->spectrum = NULL;
        }
        if (worker->afe) {
            SpeechAfeProbe_Destroy(worker->afe);
            worker->afe = NULL;
        }
        if (worker->direction) {
            SpeechDirectionProbe_Destroy(worker->direction);
            worker->direction = NULL;
        }
        worker->afe_failed = false;
        worker->mode = input->mode;
        StartStream(worker, input->generation);
        worker->requested_mode = input->mode;
        if (worker->mode == SPEECH_INTERRUPT_DIAG_DIRECTIONAL_REPLY) {
            worker->direction = SpeechDirectionProbe_Create();
            if (worker->direction)
                SpeechDirectionProbe_Reset(worker->direction, atomic_load(&diag_mic_delay));
            else
                ESP_LOGW("interrupt", "Diagnostic direction probe unavailable");
        }
        if (worker->mode == SPEECH_INTERRUPT_DIAG_SPECTRUM) {
            worker->spectrum = SpeechEchoSpectrum_Create();
            if (!worker->spectrum)
                ESP_LOGW("interrupt", "Diagnostic frequency-domain model unavailable");
        }
        if (worker->mode == SPEECH_INTERRUPT_DIAG_FITTED_VADNET) {
            const char *name = "vadnet1_medium";
            worker->vadnet = esp_vadn_handle_from_name(name);
            if (worker->vadnet)
                worker->vadnet_model = worker->vadnet->create(name, VAD_MODE_1, 1, 48, 96);
            if (worker->vadnet_model) {
                int size = worker->vadnet->get_samp_chunksize(worker->vadnet_model);
                if (size > 0 && size <= sizeof(worker->vadnet_pcm) / sizeof(worker->vadnet_pcm[0]) &&
                    worker->vadnet->get_samp_rate(worker->vadnet_model) == INTERRUPT_RATE) {
                    worker->vadnet_size = size;
                    ESP_LOGI("interrupt", "Diagnostic VADNet ready, frame=%d", size);
                } else {
                    worker->vadnet->destroy(worker->vadnet_model);
                    worker->vadnet_model = NULL;
                }
            }
            if (!worker->vadnet_model)
                ESP_LOGW("interrupt", "Diagnostic VADNet unavailable");
        }
        if (UsesDuplexMode(worker->mode) && !worker->duplex) {
            worker->duplex = CreateDuplexAec();
            if (!worker->duplex) {
                worker->mode = SPEECH_INTERRUPT_DIAG_WIDE_FIR_AEC;
                ESP_LOGW("interrupt", "Full-duplex AEC unavailable, using SR AEC");
            }
        }
        if (worker->mode >= SPEECH_INTERRUPT_DIAG_WIDE_FIR_SENSITIVE &&
            !SpeechInterrupt_DiagUsesAfe(worker->mode) && !worker->sensitive_vad)
            worker->sensitive_vad = vad_create(VAD_MODE_1);
        if (worker->mode == SPEECH_INTERRUPT_DIAG_INDEPENDENT_AVERAGE && !*aec_second) {
            aec_config_t config = {
                .mic_num = 1, .ref_num = 1, .out_num = 1, .filter_length = 4, .sample_rate = INTERRUPT_RATE,
                .caps = caps, .mode = AEC_MODE_SR_HIGH_PERF, .nlp_level = AEC_NLP_LEVEL_NORMAL,
            };
            *aec_second = aec_create_from_config(&config);
            if (*aec_second && aec_get_chunksize(*aec_second) != INTERRUPT_AEC_SAMPLES) {
                aec_destroy(*aec_second);
                *aec_second = NULL;
            }
            if (!*aec_second) {
                ESP_LOGW("interrupt", "Second diagnostic AEC unavailable, using first microphone");
                worker->mode = SPEECH_INTERRUPT_DIAG_FIRST;
            }
        }
        if (worker->mode == SPEECH_INTERRUPT_DIAG_DUAL_AEC && !*aec_dual) {
            aec_config_t config = {
                .mic_num = 2, .ref_num = 1, .out_num = 2, .filter_length = 4, .sample_rate = INTERRUPT_RATE,
                .caps = caps, .mode = AEC_MODE_SR_HIGH_PERF, .nlp_level = AEC_NLP_LEVEL_NORMAL,
            };
            *aec_dual = aec_create_from_config(&config);
            if (*aec_dual && aec_get_chunksize(*aec_dual) != INTERRUPT_AEC_SAMPLES) {
                aec_destroy(*aec_dual);
                *aec_dual = NULL;
            }
            if (!*aec_dual) {
                ESP_LOGW("interrupt", "Two-microphone diagnostic AEC unavailable, using first microphone");
                worker->mode = SPEECH_INTERRUPT_DIAG_FIRST;
            }
        }
    }
    if (SpeechInterrupt_DiagUsesAfe(worker->mode)) {
        if (!worker->afe && !worker->afe_failed) {
            bool duplex = worker->mode != SPEECH_INTERRUPT_DIAG_AFE_SR;
            bool aggressive = worker->mode == SPEECH_INTERRUPT_DIAG_AFE_FD;
            bool denoise = worker->mode == SPEECH_INTERRUPT_DIAG_AFE_DENOISE;
            worker->afe = SpeechAfeProbe_Create(duplex, aggressive, denoise);
            worker->afe_failed = !worker->afe;
            if (worker->afe_failed)
                ESP_LOGW("interrupt", "Diagnostic AFE unavailable");
        }
        if (!worker->afe_failed && !SpeechAfeProbe_Feed(worker->afe, input->mic_first, input->mic_second,
                input->reference, input->sequence, RecordAfeBlock, NULL)) {
            atomic_fetch_add(&diag_overflows, 1);
            worker->afe_failed = !SpeechAfeProbe_Reset(worker->afe);
        }
        return;
    }
#endif
    unsigned frame_samples = INTERRUPT_AEC_SAMPLES;
    if (worker->profile == SPEECH_INTERRUPT_PROFILE_REPLY && worker->reply_aec) {
        aec = worker->reply_aec;
        frame_samples = aec_get_chunksize(aec);
    }
#ifdef PETBOX_AUDIO_DIAG
    if (UsesDuplexMode(worker->mode)) {
        aec = worker->duplex;
        frame_samples = aec_get_chunksize(aec);
    }
    if (worker->mode == SPEECH_INTERRUPT_DIAG_DIRECTIONAL_REPLY && worker->direction && input->sequence) {
        // AEC выдаёт более длинные кадры. Метка связывает его выход с проверкой сырых микрофонов.
        bool voice = SpeechDirectionProbe_Feed(worker->direction, input->raw_first,
            input->mic_second, input->reference);
        worker->direction_blocks[input->sequence % INTERRUPT_DIRECTION_BLOCKS] = voice ? input->sequence : 0;
    }
#endif
    if (UsesSensitiveDetector(worker) && worker->sensitive_vad)
        vad = worker->sensitive_vad;
    unsigned offset = 0;
    while (offset < SPEECH_INTERRUPT_SAMPLES) {
        unsigned count = SPEECH_INTERRUPT_SAMPLES - offset;
        unsigned space = frame_samples - worker->filled;
        if (count > space)
            count = space;
        for (unsigned index = 0; index < count; ++index) {
#ifdef PETBOX_AUDIO_DIAG
            int first = input->mic_first[offset + index];
            int second = input->mic_second[offset + index];
            switch (worker->mode) {
            case SPEECH_INTERRUPT_DIAG_SECOND:
                worker->mic[worker->filled + index] = (int16_t)second;
                break;
            case SPEECH_INTERRUPT_DIAG_AVERAGE:
            case SPEECH_INTERRUPT_DIAG_LINEAR_AVERAGE:
            case SPEECH_INTERRUPT_DIAG_REFERENCE_FIT:
            case SPEECH_INTERRUPT_DIAG_FITTED_TRACKING:
            case SPEECH_INTERRUPT_DIAG_FITTED_VADNET:
            case SPEECH_INTERRUPT_DIAG_SPECTRUM:
                worker->mic[worker->filled + index] = (int16_t)((first + second) / 2);
                break;
            default:
                worker->mic[worker->filled + index] = (int16_t)first;
                break;
            }
            worker->mic_second[worker->filled + index] = (int16_t)second;
#else
            worker->mic[worker->filled + index] = input->mic_first[offset + index];
#endif
            worker->sequence[worker->filled + index] = input->sequence;
            worker->raw_clipped[worker->filled + index] = input->raw_clipped[offset + index];
        }
        if (worker->wake_aec)
            memcpy(worker->mic_wake + worker->filled, input->mic_wake + offset, count * sizeof(*input->mic_wake));
        memcpy(worker->reference + worker->filled, input->reference + offset, count * sizeof(*input->reference));
        offset += count;
        worker->filled += count;
        if (worker->filled == frame_samples) {
            CleanFrame(worker, frame_samples, aec, *aec_second, *aec_dual, vad);
            worker->filled = 0;
        }
    }
}

#ifdef PETBOX_AUDIO_DIAG
/* Два сдвига за такт сохраняют обслуживание входной очереди. */
static void ScoreEchoEvidence(InterruptWorker_t *worker)
{
    if (!worker->evidence)
        return;
    EchoEvidenceRequest_t *request = &worker->evidence_request;
    if (!request->generation) {
        if (!diag_evidence_requests || xQueueReceive(diag_evidence_requests, request, 0) != pdTRUE)
            return;
        worker->evidence_lag = -SPEECH_ECHO_EVIDENCE_MAX_LAG;
        worker->evidence_best = -2.0f;
    }
    if (request->generation != worker->block.generation || request->generation != atomic_load(&generation)) {
        request->generation = 0;
        return;
    }
    int64_t start = esp_timer_get_time();
    for (unsigned count = 0; count < 2 && worker->evidence_lag <= SPEECH_ECHO_EVIDENCE_MAX_LAG; ++count) {
        float score;
        if (SpeechEchoEvidence_ScoreLag(worker->evidence, request->first, request->last,
                worker->evidence_lag, &score) && score > worker->evidence_best)
            worker->evidence_best = score;
        ++worker->evidence_lag;
    }
    unsigned elapsed = (unsigned)(esp_timer_get_time() - start);
    if (elapsed > worker->evidence_step_us)
        worker->evidence_step_us = elapsed;
    if (worker->evidence_lag > SPEECH_ECHO_EVIDENCE_MAX_LAG) {
        ESP_LOGI("interrupt", "Probe echo first=%u last=%u score_x1000=%d feature_peak_us=%u score_step_us=%u wait_us=%u",
            request->first, request->last, (int)lroundf(1000 * worker->evidence_best),
            worker->evidence_peak_us, worker->evidence_step_us, (unsigned)(esp_timer_get_time() - request->posted_us));
        request->generation = 0;
    }
}
#endif

static void InterruptTask(void *context)
{
    (void)context;
    InterruptWorker_t *worker = heap_caps_aligned_alloc(16, sizeof(*worker), caps);
    aec_config_t config = {
        .mic_num = 1, .ref_num = 1, .out_num = 1, .filter_length = 4, .sample_rate = INTERRUPT_RATE,
        .caps = caps, .mode = AEC_MODE_SR_HIGH_PERF, .nlp_level = AEC_NLP_LEVEL_NORMAL,
    };
    bool needs_aec = true;
#ifdef PETBOX_AUDIO_DIAG
    // У AFE собственный фильтр. При отдельном прогоне память базового AEC остаётся свободной.
    needs_aec = !SpeechInterrupt_DiagUsesAfe(atomic_load_explicit(&diag_mode, memory_order_relaxed));
#endif
    aec_handle_t *aec = worker && needs_aec ? aec_create_from_config(&config) : NULL;
    aec_handle_t *aec_second = NULL;
    aec_handle_t *aec_dual = NULL;
    vad_handle_t vad = aec ? vad_create(VAD_MODE_3) : NULL;
    if (!worker || (needs_aec && (!vad || aec_get_chunksize(aec) != INTERRUPT_AEC_SAMPLES))) {
        ESP_LOGW("interrupt", "Speech interruption DSP unavailable");
        if (vad)
            vad_destroy(vad);
        if (aec)
            aec_destroy(aec);
        heap_caps_free(worker);
        vTaskDeleteWithCaps(NULL);
        return;
    }
#ifdef PETBOX_AUDIO_DIAG
    worker->mode = worker->requested_mode = SPEECH_INTERRUPT_DIAG_FIRST;
    worker->duplex = NULL;
    worker->vadnet_model = NULL;
    worker->spectrum = NULL;
    worker->direction = NULL;
    worker->afe = NULL;
    worker->afe_failed = false;
    worker->evidence = NULL;
#endif
    worker->wake_aec = NULL;
    worker->reply_aec = NULL;
    worker->sensitive_vad = NULL;
    worker->profile = SPEECH_INTERRUPT_PROFILE_SINGLE;
    StartStream(worker, 0);
    atomic_store(&ready, true);

    InterruptInput_t input;
    unsigned wake_aec_unavailable = 0; // Поколение, в котором закончилась память AEC
    unsigned reply_aec_unavailable = 0; // Поколение, в котором не запустился AEC ответа
    unsigned sensitive_vad_unavailable = 0; // Поколение, в котором не запустился VAD
#ifdef PETBOX_AUDIO_DIAG
    unsigned evidence_unavailable = 0; // Поколение, в котором закончилась память пробы
#endif
    while (true) {
        TickType_t wait = portMAX_DELAY;
        if (worker->wake_aec || worker->reply_aec)
            wait = pdMS_TO_TICKS(40);
#ifdef PETBOX_AUDIO_DIAG
        if (worker->afe || worker->vadnet_model || worker->spectrum || worker->direction || worker->evidence)
            wait = pdMS_TO_TICKS(40);
#endif
        if (xQueueReceive(input_frames, &input, wait) != pdTRUE) {
            if (worker->wake_aec && worker->block.generation != atomic_load(&generation)) {
                aec_destroy(worker->wake_aec);
                worker->wake_aec = NULL;
            }
            if (worker->reply_aec && worker->block.generation != atomic_load(&generation)) {
                aec_destroy(worker->reply_aec);
                worker->reply_aec = NULL;
            }
#ifdef PETBOX_AUDIO_DIAG
            // После прогона задача освобождает AFE перед следующим большим USB-захватом.
            if (worker->afe && !SpeechInterrupt_DiagUsesAfe(atomic_load_explicit(&diag_mode, memory_order_relaxed))) {
                SpeechAfeProbe_Destroy(worker->afe);
                worker->afe = NULL;
            }
            if (worker->vadnet_model &&
                atomic_load_explicit(&diag_mode, memory_order_relaxed) != SPEECH_INTERRUPT_DIAG_FITTED_VADNET) {
                worker->vadnet->destroy(worker->vadnet_model);
                worker->vadnet_model = NULL;
                worker->requested_mode = SPEECH_INTERRUPT_DIAG_FIRST;
            }
            if (worker->spectrum &&
                atomic_load_explicit(&diag_mode, memory_order_relaxed) != SPEECH_INTERRUPT_DIAG_SPECTRUM) {
                SpeechEchoSpectrum_Destroy(worker->spectrum);
                worker->spectrum = NULL;
                worker->requested_mode = SPEECH_INTERRUPT_DIAG_FIRST;
            }
            if (worker->direction &&
                atomic_load_explicit(&diag_mode, memory_order_relaxed) != SPEECH_INTERRUPT_DIAG_DIRECTIONAL_REPLY) {
                SpeechDirectionProbe_Destroy(worker->direction);
                worker->direction = NULL;
                worker->requested_mode = SPEECH_INTERRUPT_DIAG_FIRST;
            }
            if (worker->evidence && atomic_load(&diag_mode) != SPEECH_INTERRUPT_DIAG_ECHO_EVIDENCE) {
                SpeechEchoEvidence_Destroy(worker->evidence);
                worker->evidence = NULL;
            }
#endif
            continue;
        }
        if (input.generation != atomic_load(&generation))
            continue;
        bool separate_wake_aec = input.profile == SPEECH_INTERRUPT_PROFILE_WAKE ||
            input.profile == SPEECH_INTERRUPT_PROFILE_WAKE_12;
        if (!separate_wake_aec && worker->wake_aec) {
            aec_destroy(worker->wake_aec);
            worker->wake_aec = NULL;
        } else if (separate_wake_aec && !worker->wake_aec && wake_aec_unavailable != input.generation) {
            worker->wake_aec = aec_create_from_config(&config);
            if (!worker->wake_aec || aec_get_chunksize(worker->wake_aec) != INTERRUPT_AEC_SAMPLES) {
                if (worker->wake_aec)
                    aec_destroy(worker->wake_aec);
                worker->wake_aec = NULL;
                wake_aec_unavailable = input.generation;
                ESP_LOGW("interrupt", "WakeNet echo filter unavailable");
            }
        }
#ifdef PETBOX_AUDIO_DIAG
        bool evidence_enabled = atomic_load(&diag_mode) == SPEECH_INTERRUPT_DIAG_ECHO_EVIDENCE;
        if (!evidence_enabled && worker->evidence) {
            SpeechEchoEvidence_Destroy(worker->evidence);
            worker->evidence = NULL;
        } else if (evidence_enabled && !worker->evidence &&
            evidence_unavailable != input.generation) {
            worker->evidence = diag_evidence_requests ? SpeechEchoEvidence_Create() : NULL;
            if (!worker->evidence) {
                evidence_unavailable = input.generation;
                ESP_LOGW("interrupt", "Echo evidence unavailable");
            }
        }
        if (!aec && input.profile != SPEECH_INTERRUPT_PROFILE_ANALOG && !SpeechInterrupt_DiagUsesAfe(input.mode)) {
            SpeechAfeProbe_Destroy(worker->afe);
            worker->afe = NULL;
            aec = aec_create_from_config(&config);
            vad = aec ? vad_create(VAD_MODE_3) : NULL;
            if (!vad || aec_get_chunksize(aec) != INTERRUPT_AEC_SAMPLES) {
                if (vad)
                    vad_destroy(vad);
                if (aec)
                    aec_destroy(aec);
                aec = NULL;
                atomic_store(&broken, input.generation);
                continue;
            }
        }
#endif
        if (input.profile != SPEECH_INTERRUPT_PROFILE_REPLY && worker->reply_aec) {
            aec_destroy(worker->reply_aec);
            worker->reply_aec = NULL;
        } else if (input.profile == SPEECH_INTERRUPT_PROFILE_REPLY && !worker->reply_aec &&
            reply_aec_unavailable != input.generation) {
            worker->reply_aec = CreateDuplexAec();
            if (!worker->reply_aec) {
                reply_aec_unavailable = input.generation;
                ESP_LOGW("interrupt", "Full-duplex reply AEC unavailable, using SR AEC");
            }
        }
        if (SpeakerReference(input.profile) && !worker->sensitive_vad &&
            sensitive_vad_unavailable != input.generation) {
            worker->sensitive_vad = vad_create(VAD_MODE_1);
            if (!worker->sensitive_vad) {
                sensitive_vad_unavailable = input.generation;
                ESP_LOGW("interrupt", "Analog reference VAD unavailable");
            }
        }
        worker->profile = input.profile;
        worker->loud_reply = input.loud_reply;
        worker->music_ducked = input.music_ducked;
        worker->hosted_music = input.hosted_music;
        if (SpeakerReference(worker->profile) && !worker->sensitive_vad)
            continue;
        if (input.generation != worker->block.generation)
            StartStream(worker, input.generation);
        ProcessInput(worker, &input, aec, &aec_second, &aec_dual, vad);
#ifdef PETBOX_AUDIO_DIAG
        ScoreEchoEvidence(worker);
#endif
    }
}

/* Непрерывный тракт передаёт распознавателю паузы и тихие слоги до сегментации команд. */
bool SpeechInterrupt_ContinuousWake(SpeechInterruptProfile_t profile)
{
    return profile != SPEECH_INTERRUPT_PROFILE_SINGLE;
}

bool SpeechInterrupt_Init(void)
{
    if (input_frames)
        return true;
    input_frames = xQueueCreateWithCaps(INTERRUPT_INPUT_BLOCKS, sizeof(InterruptInput_t), caps);
    output_frames = xQueueCreateWithCaps(INTERRUPT_OUTPUT_BLOCKS, sizeof(InterruptOutput_t), caps);
    clean_frames = xQueueCreateWithCaps(INTERRUPT_CLEAN_BLOCKS, sizeof(InterruptOutput_t), caps);
#ifdef PETBOX_AUDIO_DIAG
    diag_evidence_requests = xQueueCreateWithCaps(1, sizeof(EchoEvidenceRequest_t), caps);
#endif
    // DSP делит ядро с аудиозадачей. Приоритет распознавания имени не вытесняет обработку микрофонов.
    if (input_frames && output_frames && clean_frames &&
        xTaskCreatePinnedToCoreWithCaps(InterruptTask, "speech_interrupt", INTERRUPT_STACK_BYTES,
            NULL, 4, NULL, xPortGetCoreID(), caps) == pdPASS)
        return true;
    if (input_frames)
        vQueueDeleteWithCaps(input_frames);
    if (output_frames)
        vQueueDeleteWithCaps(output_frames);
    if (clean_frames)
        vQueueDeleteWithCaps(clean_frames);
#ifdef PETBOX_AUDIO_DIAG
    if (diag_evidence_requests)
        vQueueDeleteWithCaps(diag_evidence_requests);
    diag_evidence_requests = NULL;
#endif
    input_frames = output_frames = clean_frames = NULL;
    return false;
}

void SpeechInterrupt_Reset(void)
{
#ifdef PETBOX_AUDIO_DIAG
    atomic_fetch_add(&diag_resets, 1);
#endif
    atomic_store(&rearm, 0);
    unsigned next = atomic_load(&generation) + 1;
    atomic_store(&generation, next ? next : 1);
    atomic_store(&detected, 0);
    atomic_store(&broken, 0);
    reading = 0;
    feed_started = false;
    memset(spatial_fixed_history, 0, sizeof(spatial_fixed_history));
    spatial_fixed_next = 0;
    ResetWideSpatial();
    if (input_frames)
        xQueueReset(input_frames);
    if (output_frames)
        xQueueReset(output_frames);
    if (clean_frames)
        xQueueReset(clean_frames);
}

/* Вычитание эха второго микрофона использует отводы, проверенные в режимах 7 и 9. */
static void FixedSpatialBlock(int16_t *output, const int16_t *first, const int16_t *second, float gain)
{
    for (unsigned index = 0; index < SPEECH_INTERRUPT_SAMPLES; ++index) {
        int mic1 = first[index];
        int mic2 = second[index];
        spatial_fixed_history[spatial_fixed_next] = mic2;
        float residual = mic1;
        for (unsigned tap = 0; tap < SPATIAL_TAPS; ++tap)
            residual -= spatial_fir[tap] * spatial_fixed_history[(spatial_fixed_next - tap) % SPATIAL_TAPS];
        spatial_fixed_next = (spatial_fixed_next + 1) % SPATIAL_TAPS;
        residual *= gain;
        if (residual > INT16_MAX)
            residual = INT16_MAX;
        else if (residual < INT16_MIN)
            residual = INT16_MIN;
        output[index] = (int16_t)residual;
    }
}

/* Отвод динамика подтверждает собственное эхо независимо от сходства сигналов двух микрофонов. */
static bool SpatialGainReference(const int16_t *first, const int16_t *reference)
{
    for (unsigned lag = 0; lag <= SPATIAL_GAIN_REF_LAG; lag += INTERRUPT_DECIMATION) {
        int64_t dot = 0;
        uint64_t mic_power = 0, reference_power = 0;
        for (unsigned index = SPATIAL_GAIN_REF_LAG; index < SPEECH_INTERRUPT_SAMPLES; index += INTERRUPT_DECIMATION) {
            int mic = first[index - SPATIAL_WIDE_DELAY];
            int ref = reference[index - lag];
            dot += mic * ref;
            mic_power += mic * mic;
            reference_power += ref * ref;
        }
        float cross = (float)dot;
        if (reference_power >= (SPEECH_INTERRUPT_SAMPLES - SPATIAL_GAIN_REF_LAG) / INTERRUPT_DECIMATION *
                SPATIAL_GAIN_MIN_RMS * SPATIAL_GAIN_MIN_RMS &&
            mic_power && cross * cross >= .25f * (float)mic_power * (float)reference_power)
            return true;
    }
    return false;
}

/* Четыре отсчёта задержки первого канала учитывают фазу собственного динамика. */
static void WideSpatialBlock(InterruptInput_t *input, const int16_t *first, const int16_t *second,
    const int16_t *reference, bool normalize)
{
    if (spatial_gain.enabled != normalize) {
        memset(&spatial_gain, 0, sizeof(spatial_gain));
        spatial_gain.scale = spatial_gain.target = 1.0f;
        spatial_gain.enabled = normalize;
    }
    float start_scale = spatial_gain.scale;
    if (spatial_gain.ramp) {
        spatial_gain.scale += (spatial_gain.target - spatial_gain.scale) / spatial_gain.ramp;
        --spatial_gain.ramp;
    }
    float scale_step = (spatial_gain.scale - start_scale) / SPEECH_INTERRUPT_SAMPLES;
    bool calibrating = normalize && spatial_gain.observed < SPATIAL_GAIN_WINDOW &&
        spatial_gain.accepted < SPATIAL_GAIN_BLOCKS;
    bool learning = calibrating && !input->music_ducked;
    bool clipped = false;
    uint64_t reference_power = 0;
    float mic_power = 0, predicted_power = 0, dot = 0;
    for (unsigned index = 0; index < SPEECH_INTERRUPT_SAMPLES; ++index) {
        int mic1 = first[index];
        int mic2 = second[index];
        input->raw_clipped[index] = abs(mic1) >= INTERRUPT_CLIP_LEVEL || abs(mic2) >= INTERRUPT_CLIP_LEVEL;
        unsigned delay = spatial_next % SPATIAL_WIDE_DELAY;
        float residual = spatial_delay[delay];
        float delayed = residual;
        spatial_delay[delay] = mic1;
        spatial_history[spatial_next] = mic2;
        for (unsigned tap = 0; tap < SPATIAL_WIDE_TAPS; ++tap)
            residual -= spatial_wide[tap] * spatial_history[(spatial_next - tap) % SPATIAL_WIDE_TAPS];
        spatial_next = (spatial_next + 1) % SPATIAL_WIDE_TAPS;
        float predicted = delayed - residual;
        if (learning) {
            clipped |= input->raw_clipped[index];
            int ref = reference[index];
            reference_power += ref * ref;
            mic_power += delayed * delayed;
            predicted_power += predicted * predicted;
            dot += delayed * predicted;
        }
        if (start_scale != 1.0f || scale_step != 0)
            residual -= (start_scale + scale_step * (index + 1) - 1.0f) * predicted;
        residual *= 8;
        if (residual > INT16_MAX)
            residual = INT16_MAX;
        else if (residual < INT16_MIN)
            residual = INT16_MIN;
        input->mic_first[index] = (int16_t)residual;
    }
#ifdef PETBOX_AUDIO_DIAG
    if (scale_step != 0 && !spatial_gain.ramp)
        ESP_LOGI("interrupt", "Music spatial gain applied=%.3f", (double)spatial_gain.scale);
#endif
    // Буферизация потока и приглушение не расходуют окно настройки по реальному выводу.
    if (!learning || reference_power < SPEECH_INTERRUPT_SAMPLES * SPATIAL_GAIN_MIN_RMS * SPATIAL_GAIN_MIN_RMS)
        return;
    ++spatial_gain.observed;
    // Почти совпадающие формы сигнала и активная опора ограничивают настройку собственным эхом.
    if (!clipped && predicted_power >= SPEECH_INTERRUPT_SAMPLES * SPATIAL_GAIN_MIN_RMS * SPATIAL_GAIN_MIN_RMS &&
        dot > 0 && dot * dot >= .9801f * mic_power * predicted_power && SpatialGainReference(first, reference)) {
        spatial_gain.dot += dot;
        spatial_gain.power += predicted_power;
        ++spatial_gain.accepted;
    }
    if (spatial_gain.accepted == SPATIAL_GAIN_BLOCKS) {
        // Плавная поправка оставляет фильтру эхоподавления время на подстройку к изменённому входу.
        spatial_gain.target = fminf(1.35f, fmaxf(.75f, spatial_gain.dot / spatial_gain.power));
        spatial_gain.ramp = SPATIAL_GAIN_RAMP_BLOCKS;
#ifdef PETBOX_AUDIO_DIAG
        ESP_LOGI("interrupt", "Music spatial gain=%.3f blocks=%u observed=%u", (double)spatial_gain.target,
            spatial_gain.accepted, spatial_gain.observed);
#endif
    }
#ifdef PETBOX_AUDIO_DIAG
    else if (spatial_gain.observed == SPATIAL_GAIN_WINDOW)
        ESP_LOGI("interrupt", "Music spatial gain=1.000 timeout blocks=%u", spatial_gain.accepted);
#endif
}

#ifdef PETBOX_AUDIO_DIAG
static void FixedDiagnosticBlock(InterruptInput_t *input, const int16_t *first, const int16_t *second)
{
    for (unsigned index = 0; index < SPEECH_INTERRUPT_SAMPLES; ++index)
        input->raw_clipped[index] = abs(first[index]) >= INTERRUPT_CLIP_LEVEL ||
            abs(second[index]) >= INTERRUPT_CLIP_LEVEL;
    FixedSpatialBlock(input->mic_first, first, second, 8);
}

/* Диагональная добавка ограничивает усиление частот, которых нет в окне. */
static void FitSpatialFilter(SpatialFit_t *fit)
{
    float solution[SPATIAL_TAPS]; // Последовательно правая часть и решение системы
    for (unsigned row = 0; row < SPATIAL_TAPS; ++row) {
        for (unsigned col = 0; col <= row; ++col) {
            float value = fit->auto_corr[row][col];
            for (unsigned k = 0; k < col; ++k)
                value -= fit->fit[row][k] * fit->fit[col][k];
            if (row == col) {
                value += fit->auto_corr[0][0] * 0.00001f;
                if (value <= 0.0f)
                    return;
                fit->fit[row][col] = sqrtf(value);
            } else {
                fit->fit[row][col] = value / fit->fit[col][col];
            }
        }
        float value = fit->cross_corr[row];
        for (unsigned col = 0; col < row; ++col)
            value -= fit->fit[row][col] * solution[col];
        solution[row] = value / fit->fit[row][row];
    }
    for (unsigned row = SPATIAL_TAPS; row-- > 0;) {
        float value = solution[row];
        for (unsigned col = row + 1; col < SPATIAL_TAPS; ++col)
            value -= fit->fit[col][row] * solution[col];
        solution[row] = value / fit->fit[row][row];
        if (!(fabsf(solution[row]) <= 4.0f))
            return;
    }
    memcpy(fit->weights, solution, sizeof(fit->weights));
}

/* Межканальный фильтр использует одну историю для оценки и вычитания. */
static void SpatialFirBlock(InterruptInput_t *input, const int16_t *first, const int16_t *second,
    const int16_t *reference)
{
    if (input->mode >= SPEECH_INTERRUPT_DIAG_WIDE_FIR) {
        WideSpatialBlock(input, first, second, reference, false);
        return;
    }
    if (!spatial_fit) {
        FixedDiagnosticBlock(input, first, second);
        return;
    }
    for (unsigned index = 0; index < SPEECH_INTERRUPT_SAMPLES; ++index) {
        int mic1 = first[index];
        int mic2 = second[index];
        input->raw_clipped[index] = abs(mic1) >= INTERRUPT_CLIP_LEVEL || abs(mic2) >= INTERRUPT_CLIP_LEVEL;
        bool train = index % 4 == 0 && abs(reference[index]) >= 120 &&
            abs(mic1) < INTERRUPT_CLIP_LEVEL && abs(mic2) < INTERRUPT_CLIP_LEVEL;
        spatial_history[spatial_next] = mic2;
        float residual = mic1;
        for (unsigned tap = 0; tap < SPATIAL_TAPS; ++tap) {
            int sample = spatial_history[(spatial_next - tap) % SPATIAL_WIDE_TAPS];
            residual -= spatial_fit->weights[tap] * sample;
            if (train) {
                for (unsigned col = 0; col <= tap; ++col)
                    spatial_fit->auto_corr[tap][col] += (float)sample *
                        spatial_history[(spatial_next - col) % SPATIAL_WIDE_TAPS];
                spatial_fit->cross_corr[tap] += (float)mic1 * sample;
            }
        }
        if (train)
            ++spatial_fit->samples;
        spatial_next = (spatial_next + 1) % SPATIAL_WIDE_TAPS;
        residual *= 8;
        if (residual > INT16_MAX)
            residual = INT16_MAX;
        else if (residual < INT16_MIN)
            residual = INT16_MIN;
        input->mic_first[index] = (int16_t)residual;
    }
    if (spatial_fit->samples >= 1600) {
        FitSpatialFilter(spatial_fit);
        for (unsigned tap = 0; tap < SPATIAL_TAPS; ++tap) {
            for (unsigned col = 0; col <= tap; ++col)
                spatial_fit->auto_corr[tap][col] *= 0.75f;
            spatial_fit->cross_corr[tap] *= 0.75f;
        }
        spatial_fit->samples = 1200;
    }
}
#endif

bool SpeechInterrupt_Feed(const int16_t mic_first[SPEECH_INTERRUPT_SAMPLES],
    const int16_t mic_second[SPEECH_INTERRUPT_SAMPLES],
    const int16_t reference[SPEECH_INTERRUPT_SAMPLES], unsigned sequence, SpeechInterruptProfile_t profile,
    bool loud_reply, bool music_ducked, bool hosted_music)
{
    if (!atomic_load(&ready))
        return false;
    if (profile != SPEECH_INTERRUPT_PROFILE_SINGLE && !mic_second) {
        SpeechInterrupt_Reset();
        return false;
    }
    if (feed_started && profile != feed_profile)
        SpeechInterrupt_Reset();
    feed_started = true;
    feed_profile = profile;
    InterruptInput_t input;
    input.generation = atomic_load(&generation);
    input.sequence = sequence;
    input.profile = profile;
    input.loud_reply = loud_reply;
    input.music_ducked = music_ducked;
    input.hosted_music = hosted_music;
    memset(input.raw_clipped, 0, sizeof(input.raw_clipped));
#ifdef PETBOX_AUDIO_DIAG
    input.mode = profile == SPEECH_INTERRUPT_PROFILE_SINGLE ? atomic_load(&diag_mode) : SPEECH_INTERRUPT_DIAG_FIRST;
    if (input.mode == SPEECH_INTERRUPT_DIAG_ECHO_EVIDENCE)
        input.mode = SPEECH_INTERRUPT_DIAG_FIRST;
#endif
    if (atomic_load(&broken) != input.generation) {
#ifdef PETBOX_AUDIO_DIAG
        bool directional = input.mode == SPEECH_INTERRUPT_DIAG_DIRECTIONAL_REPLY;
        if (directional)
            memcpy(input.raw_first, mic_first, sizeof(input.raw_first));
#endif
        if (profile == SPEECH_INTERRUPT_PROFILE_WAKE) {
            // Сегментация команд сохраняет рабочий уровень первого микрофона при общем усилении 21 дБ.
            for (unsigned index = 0; index < SPEECH_INTERRUPT_SAMPLES; ++index) {
                int sample = mic_first[index];
                input.raw_clipped[index] = abs(sample) >= INTERRUPT_CLIP_LEVEL;
                input.mic_first[index] = (int16_t)(sample * INTERRUPT_COMMAND_GAIN_Q15 / 32768);
            }
            FixedSpatialBlock(input.mic_wake, mic_first, mic_second, 8);
        } else if (profile == SPEECH_INTERRUPT_PROFILE_WAKE_12) {
            // Усиление 2,6214 компенсирует измеренную разницу PGA только перед AEC WakeNet.
            memcpy(input.mic_first, mic_first, sizeof(input.mic_first));
            FixedSpatialBlock(input.mic_wake, mic_first, mic_second, 8 * 2.6214f);
        } else if (SpeakerReference(profile)) {
            WideSpatialBlock(&input, mic_first, mic_second, reference,
                hosted_music && profile == SPEECH_INTERRUPT_PROFILE_ANALOG);
#ifdef PETBOX_AUDIO_DIAG
            if (profile == SPEECH_INTERRUPT_PROFILE_ANALOG)
                AudioProbe_MusicTraceSpatial(sequence, input.mic_first);
#endif
        }
#ifdef PETBOX_AUDIO_DIAG
        else if (mic_second && input.mode == SPEECH_INTERRUPT_DIAG_AFE_DENOISE)
            FixedDiagnosticBlock(&input, mic_first, mic_second);
        else if ((FittedDiagMode(input.mode) || input.mode == SPEECH_INTERRUPT_DIAG_SPECTRUM) && mic_second) {
            for (unsigned index = 0; index < SPEECH_INTERRUPT_SAMPLES; ++index) {
                input.raw_clipped[index] = abs(mic_first[index]) >= INTERRUPT_CLIP_LEVEL ||
                    abs(mic_second[index]) >= INTERRUPT_CLIP_LEVEL;
            }
            memcpy(input.mic_first, mic_first, sizeof(input.mic_first));
        } else if (mic_second && ((input.mode >= SPEECH_INTERRUPT_DIAG_SPATIAL_FIR &&
            input.mode < SPEECH_INTERRUPT_DIAG_REFERENCE_FIT) ||
            input.mode == SPEECH_INTERRUPT_DIAG_REFERENCE_TRACKING || directional)) {
            SpatialFirBlock(&input, mic_first, mic_second, reference);
        } else if (input.mode == SPEECH_INTERRUPT_DIAG_SPATIAL && mic_second) {
            int64_t dot = 0;
            uint64_t power = 0;
            for (unsigned index = 0; index < SPEECH_INTERRUPT_SAMPLES; ++index) {
                int first = spatial_previous;
                int second = mic_second[index];
                dot += first * second;
                power += second * second;
                // Один отсчёт задержки выравнивает собственное эхо микрофонов.
                spatial_previous = mic_first[index];
                input.mic_first[index] = (int16_t)((first - spatial_weight * second) * 0.3f);
            }
            if (power > SPEECH_INTERRUPT_SAMPLES * 500u * 500u && dot > (int64_t)power / 2 &&
                dot < 2 * (int64_t)power)
                spatial_weight += 0.12f * ((float)dot / (float)power - spatial_weight);
        }
#endif
        else
            memcpy(input.mic_first, mic_first, sizeof(input.mic_first));
#ifdef PETBOX_AUDIO_DIAG
        if (mic_second)
            memcpy(input.mic_second, mic_second, sizeof(input.mic_second));
        else
            memset(input.mic_second, 0, sizeof(input.mic_second));
#endif
        memcpy(input.reference, reference, sizeof(input.reference));
        if (xQueueSend(input_frames, &input, 0) == pdTRUE)
            return true;
    }
#ifdef PETBOX_AUDIO_DIAG
    atomic_fetch_add(&diag_overflows, 1);
#endif
    SpeechInterrupt_Reset();
    return false;
}

bool SpeechInterrupt_Triggered(void)
{
    unsigned current = atomic_load(&generation);
    if (atomic_load(&rearm) == current)
        return false;
    if (atomic_exchange(&detected, 0) != current || atomic_load(&broken) == current)
        return false;
    reading = current;
    return true;
}

bool SpeechInterrupt_ReadClean(int16_t clean[SPEECH_INTERRUPT_SAMPLES], bool *gap, unsigned *sequence, bool *voice, bool *name_voice)
{
    if (!clean_frames)
        return false;
    unsigned current = atomic_load(&generation);
    InterruptOutput_t block;
    while (xQueueReceive(clean_frames, &block, 0) == pdTRUE) {
        if (block.generation != current)
            continue;
        bool same_stream = clean_read_generation == current;
        bool skipped_source = same_stream && clean_read_sequence && block.sequence &&
            block.sequence != clean_read_sequence + 1;
        if (gap)
            *gap = (!same_stream && clean_read_generation) || skipped_source ||
                block.clean_index != (same_stream ? clean_read_next : 0);
        clean_read_generation = current;
        clean_read_next = block.clean_index + 1;
        clean_read_sequence = block.sequence;
        if (sequence)
            *sequence = block.sequence;
        if (voice)
            *voice = block.speech;
        if (name_voice)
            *name_voice = block.name_voice;
        memcpy(clean, block.samples, sizeof(block.samples));
        return true;
    }
    return false;
}

bool SpeechInterrupt_Read(int16_t clean[SPEECH_INTERRUPT_SAMPLES], bool *speech, unsigned *sequence)
{
    if (!reading || atomic_load(&broken) == reading)
        return false;
    InterruptOutput_t block;
    while (xQueueReceive(output_frames, &block, 0) == pdTRUE) {
        if (block.generation != reading)
            continue;
        memcpy(clean, block.samples, sizeof(block.samples));
        if (speech)
            *speech = block.speech;
        if (sequence)
            *sequence = block.sequence;
        return true;
    }
    return false;
}
