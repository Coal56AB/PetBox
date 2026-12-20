#pragma once

#include <stdbool.h>

#ifdef PETBOX_AUDIO_DIAG
#include "audio/codec.h"

typedef enum {
    PROBE_STATS, PROBE_RAW, PROBE_TONE, PROBE_LOOP, PROBE_MUSIC, PROBE_WAKE, PROBE_WAKE_PCM_INPUT, PROBE_REPLY
#ifdef PETBOX_SILENT_DIAG
    , PROBE_GATEWAY_INPUT, PROBE_GATEWAY_STREAM_INPUT, PROBE_MUSIC_COMMAND_INPUT
#endif
} ProbeMode_t;

enum { PROBE_SPEECH_CHANNELS = 7 }; // Микрофоны, опора, AEC, WakeNet, запрос, флаги
enum { PROBE_MIC_DELAY_MAX = 128 }; // Максимальная задержка входа для акустической пробы, отсчёты
enum { PROBE_RING_BLOCKS = 40 }; // Блоки для непрерывного WakeNet без записи WAV

typedef struct {
    unsigned volume; // Громкость плеера, проценты
    unsigned dsp;    // Режим обработки микрофонов
    unsigned gain;   // Аппаратное усиление микрофонов, дБ
    unsigned continuous; // Непрерывная подача очищенных блоков в WakeNet
    unsigned wake_threshold; // Порог WakeNet, сотые доли, ноль для штатного значения
    unsigned votes; // Число речевых блоков в окне перебивания, ноль для штатного значения
    unsigned pause_gate; // Голосование только в естественной паузе ответа
    int mic_delay; // Задержка микрофонов относительно опоры, отсчёты, минус один для штатного значения
    unsigned counts_only; // Признак прогона без выгрузки WAV
    unsigned analog_reference; // Признак штатного аналогового отвода динамика
    const int16_t *track_pcm; // Загруженный моно PCM16, 16 кГц, или NULL
    unsigned track_frames; // Число отсчётов загруженного PCM
#ifdef PETBOX_SILENT_DIAG
    bool force_hosted_recovery; // Обрыв действующего сетевого трека после отправки цифровой команды
#endif
} ProbeSpeechConfig_t;

typedef struct {
    CodecIo_t rx, tx;       // Счетчики операций по направлению
    unsigned rx_overruns;  // Потерянные RX DMA-буферы
    unsigned rx_lost;      // Кадры в потерянных RX DMA-буферах
    unsigned tx_queue;     // Потерянные уведомления TX
    unsigned tx_zero;      // Немые DMA-блоки тестового тона
    unsigned file_read_us, file_write_us; // Максимальная задержка файловой операции, мкс
    unsigned frames;       // Кадры сырого файла или проверочного тона
    unsigned elapsed_us;   // Длительность тестового цикла, мкс
    unsigned aligned, wake, requests; // Блоки с опорой, обращения и выделенные запросы
    unsigned wake_ms; // Момент первого срабатывания от начала захвата, мс
    unsigned track; // Номер композиции, ноль для встроенной мелодии
    unsigned ram, psram; // Свободная внутренняя и внешняя память, байты
    unsigned dsp_resets, dsp_overflows; // Сбросы и переполнения очередей DSP за прогон
    unsigned wake_resets, wake_overflows; // Сбросы и переполнения очереди WakeNet за прогон
    unsigned cpu_load[2]; // Загрузка ядра по индексу, проценты
} ProbeReport_t;

/* Между запуском и получением результата буферы захвата и PCM принадлежат аудиозадаче */
bool Audio_ProbeStart(ProbeMode_t mode, int16_t *raw, unsigned seconds, ProbeSpeechConfig_t config);
bool Audio_ProbeResult(ProbeReport_t *report);
void AudioProbe_DspBlock(unsigned sequence, const int16_t *clean, unsigned flags);
bool AudioProbe_ReplyTraceActive(void);
bool AudioProbe_MusicTraceActive(void);
void AudioProbe_ReplyTraceRaw(CodecRxStamp_t stamp, const int16_t *slots, bool reply, bool music, bool confirming);
void AudioProbe_ReplyTraceReference(unsigned sequence, const int16_t *reference);
void AudioProbe_ReplyTraceClean(unsigned sequence, const int16_t *clean, unsigned flags);
void AudioProbe_MusicTraceSpatial(unsigned sequence, const int16_t *samples);
void AudioProbe_Init(void);
bool AudioProbe_Paused(void);
#else
static inline void AudioProbe_Init(void) {}
static inline bool AudioProbe_Paused(void) { return false; }
#endif
