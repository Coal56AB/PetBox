#pragma once

#include "board/board.h"
#include "driver/i2s_std.h"
#include "esp_codec_dev.h"
#include <stdatomic.h>

enum { CODEC_BLOCK_FRAMES = 160 };

typedef struct {
    uint32_t calls;          // Число попыток передачи
    uint32_t frames;         // Фактически переданные кадры I2S
    uint32_t errors;         // Ошибки, включая тайм-ауты
    uint32_t partial;        // Операции короче запрошенного размера
    uint32_t missing;        // Непереданные в этих операциях кадры
    uint32_t gap_min_us;     // Минимальный интервал между началами операций, мкс
    uint32_t gap_max_us;     // Максимальный интервал между началами операций, мкс
    uint32_t wait_max_us;    // Максимальное время операции, мкс
} CodecIo_t;

typedef struct {
    esp_codec_dev_handle_t microphone; // Вход ES7210
    esp_codec_dev_handle_t speaker;    // Выход ES8311
    i2s_chan_handle_t rx, tx;           // Каналы DMA общего I2S
    volatile uint32_t rx_overruns;     // Потерянные RX DMA-буферы
    volatile uint32_t rx_lost_frames;  // Кадры в потерянных RX DMA-буферах
    volatile uint32_t tx_queue_full;   // Отброшенные уведомления о свободном TX-буфере
    atomic_uint tx_mark;              // Номер ожидаемого блока и признак ненулевого PCM
    atomic_uint tx_match;             // Номер совпавшего завершенного блока, пишет прерывание
    atomic_uint tx_hash;              // Отпечаток обоих слотов ожидаемого блока
    atomic_uint tx_deadline_us;       // Монотонная граница ожидания, мкс по модулю 2^32
    unsigned tx_generation;           // Последний номер отметки, владелец аудиозадача
#ifdef PETBOX_AUDIO_DIAG
    volatile bool tx_probe;            // Активен непрерывный тестовый тон
    volatile uint32_t tx_zero_blocks;  // DMA-блоки без тона в трех контрольных точках
#endif
    CodecIo_t rx_io, tx_io;            // Статистика операций
    int64_t rx_at_us, tx_at_us;          // Начало предыдущей операции, мкс
} Codec_t;

/* Открывает общий синхронный тракт 16 кГц */
esp_err_t Codec_Init(Codec_t *codec, i2c_master_bus_handle_t bus);
/* Передает один полный DMA-блок, иначе фиксирует длину и ошибку */
bool Codec_Read(Codec_t *codec, int16_t *slots);
bool Codec_Write(Codec_t *codec, const int32_t *stereo);
/* Отмечает один блок для ожидания его выхода. PCM остается исходным. */
bool Codec_WriteMarked(Codec_t *codec, const int32_t *stereo);
/* Аудиозадача сверяет завершение блока или истечение окна DMA. */
bool Codec_OutputPending(Codec_t *codec);
