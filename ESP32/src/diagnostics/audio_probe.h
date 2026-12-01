#pragma once

#include <stdbool.h>

#ifdef PETBOX_AUDIO_DIAG
#include "audio/codec.h"

typedef enum { PROBE_STATS, PROBE_RAW, PROBE_TONE, PROBE_LOOP } ProbeMode_t;

typedef struct {
    CodecIo_t rx, tx;       // Счетчики операций по направлению
    unsigned rx_overruns;  // Потерянные RX DMA-буферы
    unsigned rx_lost;      // Кадры в потерянных RX DMA-буферах
    unsigned tx_queue;     // Потерянные уведомления TX
    unsigned tx_zero;      // Немые DMA-блоки тестового тона
    unsigned file_read_us, file_write_us; // Максимальная задержка файловой операции, мкс
    unsigned frames;       // Кадры сырого файла или проверочного тона
    unsigned elapsed_us;   // Длительность тестового цикла, мкс
} ProbeReport_t;

/* Между запуском и получением результата буфер принадлежит аудиозадаче */
bool Audio_ProbeStart(ProbeMode_t mode, int16_t *raw, unsigned seconds);
bool Audio_ProbeResult(ProbeReport_t *report);
void AudioProbe_Init(void);
bool AudioProbe_Paused(void);
#else
static inline void AudioProbe_Init(void) {}
static inline bool AudioProbe_Paused(void) { return false; }
#endif
