#include "codec.h"

#include "driver/i2s_std.h"
#if defined(PETBOX_AUDIO_DIAG) && defined(PETBOX_SILENT_DIAG)
#include "driver/gpio.h"
#endif
#include "esp_check.h"
#include "esp_codec_dev_defaults.h"
#include "esp_attr.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <string.h>

enum { SAMPLE_RATE_HZ = 16000, FRAME_BYTES = 8, BLOCK_BYTES = CODEC_BLOCK_FRAMES * FRAME_BYTES,
    IO_TIMEOUT_MS = 60, TX_MATCHABLE = 1,
    DMA_WINDOW_US = CODEC_DMA_WINDOW_FRAMES * 1000000 / SAMPLE_RATE_HZ,
    DMA_BLOCK_US = CODEC_BLOCK_FRAMES * 1000000 / SAMPLE_RATE_HZ };
enum { ECHO_RX_SIZE = 16, ECHO_TX_SIZE = 8, ECHO_JITTER_US = 2500 };
enum { MIC_GAIN_NORMAL_DB = 30, MIC_GAIN_RETRY_US = 200000 };

typedef struct {
    uint32_t end_us;                     // Завершение TX DMA, мкс
    int16_t samples[CODEC_BLOCK_FRAMES]; // Моно из первого слота динамика
} CodecEchoTx_t;

struct CodecEcho {
    atomic_bool enabled;                  // Признак активной привязки для обработчиков DMA
    uint32_t rx_ends[ECHO_RX_SIZE];        // Отметки конца RX DMA по номеру блока
    CodecEchoTx_t tx[ECHO_TX_SIZE];        // Завершенные блоки по порядку передачи
    uint32_t rx_seq, tx_seq;               // Число отметок, пишет DMA на ядре владельца
    unsigned tx_count;                     // Число доступных блоков до емкости кольца
    uint32_t rx_next, rx_overruns, epoch;  // Курсор FIFO, потери и поколение захвата
    uint32_t anchor_rx, anchor_tx;          // Номера одновременно выбранных блоков
    int32_t anchor_age_us;                  // Измеренная фаза пары с запасом, мкс
    bool rx_synced;                        // Номер очередного RX блока известен
    bool tx_synced;                        // Установлено соответствие номеров RX и TX
    unsigned music_gain_db;                // Усиление музыки, дБ, ноль после восстановления
    int64_t gain_restore_at_us;             // Срок повтора после ошибки восстановления, мкс
};
static portMUX_TYPE echo_lock = portMUX_INITIALIZER_UNLOCKED;

static CodecEcho_t *IRAM_ATTR EchoActive(const Codec_t *codec)
{
    CodecEcho_t *echo = atomic_load_explicit(&codec->echo, memory_order_acquire);
    if (!echo || !atomic_load_explicit(&echo->enabled, memory_order_relaxed))
        return NULL;
    if (xPortGetCoreID() != codec->echo_core) {
        atomic_store_explicit(&echo->enabled, false, memory_order_relaxed);
        return NULL;
    }
    return echo;
}

/* Метка публикуется до помещения дескриптора в очередь драйвера. */
static bool IRAM_ATTR RxReceived(i2s_chan_handle_t channel, i2s_event_data_t *event, void *context)
{
    CodecEcho_t *echo = EchoActive(context);
    if (echo && event->size == BLOCK_BYTES) {
        unsigned seq = ++echo->rx_seq;
        echo->rx_ends[seq % ECHO_RX_SIZE] = esp_timer_get_time();
    }
    return false;
}

/* RX ISR сообщает размер вытесненного дескриптора */
static bool IRAM_ATTR RxOverrun(i2s_chan_handle_t channel, i2s_event_data_t *event, void *context)
{
    Codec_t *codec = context;
    ++codec->rx_overruns;
    codec->rx_lost_frames += event->size / FRAME_BYTES;
    return false;
}

/* TX ISR сообщает потерю уведомления, включая незанятый динамик */
static bool IRAM_ATTR TxQueueFull(i2s_chan_handle_t channel, i2s_event_data_t *event, void *context)
{
    Codec_t *codec = context;
    ++codec->tx_queue_full;
    return false;
}

/* Отпечаток включает оба слота всех кадров DMA. */
static uint32_t IRAM_ATTR BlockHash(const uint32_t *words, bool *nonzero)
{
    uint32_t hash = UINT32_C(2166136261), present = 0;
    for (unsigned index = 0; index < BLOCK_BYTES / sizeof(*words); ++index) {
        uint32_t word = words[index];
        present |= word;
        hash = (hash ^ word) * UINT32_C(16777619);
    }
    if (nonzero)
        *nonzero = present != 0;
    return hash;
}

/* Вычитание по модулю сохраняет порядок в коротком окне DMA. */
static bool IRAM_ATTR BeforeDeadline(uint32_t now, uint32_t deadline)
{
    return (int32_t)(deadline - now) > 0;
}

/* ISR подтверждает только совпавшее завершение текущего ненулевого блока. */
static bool IRAM_ATTR TxSent(i2s_chan_handle_t channel, i2s_event_data_t *event, void *context)
{
    Codec_t *codec = context;
    const uint32_t *words = event->dma_buf;
    if (!words || event->size != BLOCK_BYTES)
        return false;
    CodecEcho_t *echo = EchoActive(codec);
    if (echo) {
        CodecEchoTx_t *block = &echo->tx[echo->tx_seq++ % ECHO_TX_SIZE];
        block->end_us = esp_timer_get_time();
        for (unsigned index = 0; index < CODEC_BLOCK_FRAMES; ++index)
            block->samples[index] = (int16_t)(words[2 * index] >> 16);
        if (echo->tx_count < ECHO_TX_SIZE)
            ++echo->tx_count;
    }
    unsigned mark = atomic_load_explicit(&codec->tx_mark, memory_order_acquire);
    if ((mark & TX_MATCHABLE) && mark != atomic_load_explicit(&codec->tx_match, memory_order_relaxed) &&
        BeforeDeadline(esp_timer_get_time(), atomic_load_explicit(&codec->tx_deadline_us, memory_order_relaxed)) &&
        BlockHash(words, NULL) == atomic_load_explicit(&codec->tx_hash, memory_order_relaxed) &&
        mark == atomic_load_explicit(&codec->tx_mark, memory_order_acquire))
        atomic_store_explicit(&codec->tx_match, mark, memory_order_relaxed);

#ifdef PETBOX_AUDIO_DIAG
    // У тестового тона контрольные отсчеты дескриптора ненулевые.
    if (codec->tx_probe) {
        if (!(words[0] | words[event->size / 8] | words[event->size / 4 - 2]))
            ++codec->tx_zero_blocks;
    }
#endif
    return false;
}

static bool TransferResult(CodecIo_t *io, int64_t *previous, int64_t start, esp_err_t result,
    size_t requested, size_t actual)
{
    uint32_t wait_us = esp_timer_get_time() - start;
    if (*previous) {
        uint32_t gap_us = start - *previous;
        if (!io->gap_min_us || gap_us < io->gap_min_us)
            io->gap_min_us = gap_us;
        if (gap_us > io->gap_max_us)
            io->gap_max_us = gap_us;
    }
    *previous = start;
    if (wait_us > io->wait_max_us)
        io->wait_max_us = wait_us;
    ++io->calls;
    io->frames += actual / FRAME_BYTES;
    if (result != ESP_OK)
        ++io->errors;
    if (actual < requested) {
        ++io->partial;
        io->missing += requested / FRAME_BYTES - actual / FRAME_BYTES;
    }
    return result == ESP_OK && actual == requested;
}

static bool SetMicGain(Codec_t *codec, unsigned gain_db)
{
    return codec->microphone && esp_codec_dev_set_in_gain(codec->microphone, gain_db) == ESP_OK;
}

static bool RestoreMicGain(Codec_t *codec, CodecEcho_t *echo)
{
    bool restored = SetMicGain(codec, MIC_GAIN_NORMAL_DB);
    if (restored)
        echo->music_gain_db = 0;
    echo->gain_restore_at_us = restored ? 0 : esp_timer_get_time() + MIC_GAIN_RETRY_US;
    return restored;
}

static bool EchoEnable(Codec_t *codec, bool enabled, unsigned gain_db)
{
    if (!codec || xPortGetCoreID() != codec->echo_core || (enabled && (!codec->rx || !codec->microphone)))
        return false;
    CodecEcho_t *echo = atomic_load_explicit(&codec->echo, memory_order_acquire);
    if (!echo) {
        if (!enabled)
            return true;
        /* Прерывание с отключенным кэшем обращается только к внутренней памяти. */
#if CONFIG_I2S_ISR_IRAM_SAFE || CONFIG_GDMA_ISR_IRAM_SAFE
        unsigned caps = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
#else
        unsigned caps = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
#endif
        echo = heap_caps_calloc(1, sizeof(*echo), caps);
        if (!echo)
            return false;
        atomic_init(&echo->enabled, false);
        atomic_store_explicit(&codec->echo, echo, memory_order_release);
    }
    if (atomic_load_explicit(&echo->enabled, memory_order_relaxed) == enabled &&
        echo->music_gain_db == gain_db && !echo->gain_restore_at_us)
        return true;
    atomic_store_explicit(&echo->enabled, false, memory_order_relaxed);
    ++echo->epoch;
    echo->rx_synced = echo->tx_synced = false;
    echo->tx_count = 0;
    if (gain_db) {
        echo->music_gain_db = gain_db;
        if (!SetMicGain(codec, gain_db)) {
            RestoreMicGain(codec, echo);
            return false;
        }
        echo->gain_restore_at_us = 0;
    }
    else if (echo->music_gain_db && !RestoreMicGain(codec, echo))
        return false;
    atomic_store_explicit(&echo->enabled, enabled, memory_order_release);
    return true;
}

bool Codec_EchoEnable(Codec_t *codec, bool enabled)
{
    return EchoEnable(codec, enabled, 0);
}

bool Codec_EchoEnableMusic(Codec_t *codec, unsigned gain_db)
{
    return EchoEnable(codec, true, gain_db);
}

bool Codec_ReadTimed(Codec_t *codec, int16_t *slots, CodecRxStamp_t *stamp)
{
    int64_t start = esp_timer_get_time();
    CodecEcho_t *pending = atomic_load_explicit(&codec->echo, memory_order_acquire);
    if (pending && xPortGetCoreID() == codec->echo_core && pending->gain_restore_at_us &&
        start >= pending->gain_restore_at_us)
        RestoreMicGain(codec, pending);
    CodecEcho_t *echo = EchoActive(codec);
    size_t actual = 0;
    if (stamp)
        stamp->valid = false;
    if (echo && echo->rx_synced && codec->rx_overruns != echo->rx_overruns) {
        ++echo->epoch;
        echo->rx_synced = echo->tx_synced = false;
    }
    esp_err_t result = ESP_ERR_TIMEOUT;
    if (echo && !echo->rx_synced) {
        portENTER_CRITICAL(&echo_lock);
        uint32_t seq = echo->rx_seq, lost = codec->rx_overruns;
        portEXIT_CRITICAL(&echo_lock);
        // Пустая очередь привязывает следующее чтение к следующему завершению DMA.
        result = i2s_channel_read(codec->rx, slots, BLOCK_BYTES, &actual, 0);
        portENTER_CRITICAL(&echo_lock);
        if (result == ESP_ERR_TIMEOUT && !actual && seq == echo->rx_seq && lost == codec->rx_overruns) {
            echo->rx_next = seq + 1;
            echo->rx_overruns = lost;
            echo->rx_synced = true;
        }
        portEXIT_CRITICAL(&echo_lock);
    }
    if (result == ESP_ERR_TIMEOUT && !actual)
        result = i2s_channel_read(codec->rx, slots, BLOCK_BYTES, &actual, IO_TIMEOUT_MS);
#if defined(PETBOX_AUDIO_DIAG) && defined(PETBOX_SILENT_DIAG)
    /* В тихом стенде вход нужен только для тактирования; физический звук не обрабатывается. */
    memset(slots, 0, BLOCK_BYTES);
#endif
    bool complete = TransferResult(&codec->rx_io, &codec->rx_at_us, start, result, BLOCK_BYTES, actual);
    if (!echo || !echo->rx_synced)
        return complete;
    portENTER_CRITICAL(&echo_lock);
    uint32_t seq = echo->rx_next;
    if (complete && codec->rx_overruns == echo->rx_overruns && echo->rx_seq - seq < ECHO_RX_SIZE) {
        if (stamp)
            *stamp = (CodecRxStamp_t){echo->rx_ends[seq % ECHO_RX_SIZE], seq, echo->epoch, true};
        ++echo->rx_next;
    }
    else {
        ++echo->epoch;
        echo->rx_synced = echo->tx_synced = false;
    }
    portEXIT_CRITICAL(&echo_lock);
    return complete;
}

bool Codec_Read(Codec_t *codec, int16_t *slots)
{
    return Codec_ReadTimed(codec, slots, NULL);
}

bool Codec_EchoReference(Codec_t *codec, CodecRxStamp_t stamp, int16_t *mono)
{
    CodecEcho_t *echo = EchoActive(codec);
    if (!echo || !stamp.valid || !mono || stamp.epoch != echo->epoch)
        return false;
    bool found = false;
    portENTER_CRITICAL(&echo_lock);
    if (codec->rx_overruns != echo->rx_overruns)
        goto exit;
    if (!echo->tx_synced) {
        // Запас в один блок оставляет фильтру положительные задержки.
        int32_t distance = DMA_BLOCK_US / 2 + ECHO_JITTER_US;
        for (unsigned index = 0; index < echo->tx_count; ++index) {
            uint32_t seq = echo->tx_seq - 1 - index;
            const CodecEchoTx_t *block = &echo->tx[seq % ECHO_TX_SIZE];
            int32_t age = (int32_t)(stamp.end_us - block->end_us);
            if (age < 0 || age > 2 * DMA_BLOCK_US)
                continue;
            int32_t error = age - DMA_BLOCK_US;
            if (error < 0)
                error = -error;
            if (error < distance) {
                distance = error;
                echo->anchor_rx = stamp.seq;
                echo->anchor_tx = seq;
                echo->anchor_age_us = age;
                echo->tx_synced = true;
            }
        }
    }
    if (echo->tx_synced) {
        // После привязки номера сохраняют фазу при джиттере прерываний.
        uint32_t seq = echo->anchor_tx + (stamp.seq - echo->anchor_rx);
        if (echo->tx_seq - 1 - seq < echo->tx_count) {
            const CodecEchoTx_t *block = &echo->tx[seq % ECHO_TX_SIZE];
            int32_t age = (int32_t)(stamp.end_us - block->end_us);
            if (age >= echo->anchor_age_us - ECHO_JITTER_US && age <= echo->anchor_age_us + ECHO_JITTER_US) {
                memcpy(mono, block->samples, sizeof(block->samples));
                found = true;
            }
        }
        if (!found) {
            echo->tx_synced = false;
            ++echo->epoch;
        }
    }
exit:
    portEXIT_CRITICAL(&echo_lock);
    return found;
}

bool Codec_Write(Codec_t *codec, const int32_t *stereo)
{
    int64_t start = esp_timer_get_time();
    size_t actual = 0;
    esp_err_t result = i2s_channel_write(codec->tx, stereo, BLOCK_BYTES, &actual, IO_TIMEOUT_MS);
    return TransferResult(&codec->tx_io, &codec->tx_at_us, start, result, BLOCK_BYTES, actual);
}

/* Публикация перед записью охватывает EOF даже при задержке аудиозадачи. */
bool Codec_WriteMarked(Codec_t *codec, const int32_t *stereo)
{
    atomic_store_explicit(&codec->tx_mark, 0, memory_order_release);
    bool nonzero;
    uint32_t hash = BlockHash((const uint32_t *)stereo, &nonzero);
    uint32_t start = esp_timer_get_time();
    uint32_t limit = start + DMA_WINDOW_US + DMA_BLOCK_US;
    unsigned mark = (codec->tx_generation += 2) | (nonzero ? TX_MATCHABLE : 0);
    if (!mark || mark == atomic_load_explicit(&codec->tx_match, memory_order_relaxed))
        mark = (codec->tx_generation += 2) | (nonzero ? TX_MATCHABLE : 0);
    atomic_store_explicit(&codec->tx_hash, hash, memory_order_relaxed);
    atomic_store_explicit(&codec->tx_deadline_us, limit, memory_order_relaxed);
    atomic_store_explicit(&codec->tx_mark, mark, memory_order_release);
    if (!Codec_Write(codec, stereo)) {
        atomic_store_explicit(&codec->tx_mark, 0, memory_order_release);
        return false;
    }

    // Полный круг DMA отсчитывается от заполнения буфера с ограничением от начала записи.
    uint32_t deadline = (uint32_t)esp_timer_get_time() + DMA_WINDOW_US;
    if (BeforeDeadline(deadline, limit))
        atomic_store_explicit(&codec->tx_deadline_us, deadline, memory_order_relaxed);
    return true;
}

bool Codec_OutputPending(Codec_t *codec)
{
    unsigned mark = atomic_load_explicit(&codec->tx_mark, memory_order_relaxed);
    if (!mark)
        return false;
    if (mark != atomic_load_explicit(&codec->tx_match, memory_order_relaxed) &&
        BeforeDeadline(esp_timer_get_time(), atomic_load_explicit(&codec->tx_deadline_us, memory_order_relaxed)))
        return true;
    atomic_store_explicit(&codec->tx_mark, 0, memory_order_release);
    return false;
}

/* Разделяет тактовые линии двух кодеков, сохраняет четырехканальную раскладку Waveshare */
esp_err_t Codec_Init(Codec_t *codec, i2c_master_bus_handle_t bus)
{
#if defined(PETBOX_AUDIO_DIAG) && defined(PETBOX_SILENT_DIAG)
    /* На стенде усилитель остаётся выключенным при любом цифровом сигнале. */
    ESP_RETURN_ON_ERROR(gpio_set_level(GPIO_NUM_15, 0), "audio", "Silent PA level");
    ESP_RETURN_ON_ERROR(gpio_set_direction(GPIO_NUM_15, GPIO_MODE_OUTPUT), "audio", "Silent PA output");
#endif
    codec->echo_core = xPortGetCoreID();
    atomic_init(&codec->echo, NULL);
    i2s_chan_config_t channel = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_1, I2S_ROLE_MASTER);
    channel.auto_clear_after_cb = true;
    /* Один вызов занимает весь дескриптор, общий запас DMA сохраняется */
    channel.dma_frame_num = CODEC_BLOCK_FRAMES;
    channel.dma_desc_num = CODEC_DMA_WINDOW_FRAMES / CODEC_BLOCK_FRAMES;
    i2s_std_config_t format = { .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(SAMPLE_RATE_HZ),
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_32BIT, I2S_SLOT_MODE_STEREO),
        .gpio_cfg = { .mclk = 2, .bclk = 48, .ws = 38, .dout = 47, .din = 39 } };
    ESP_RETURN_ON_ERROR(i2s_new_channel(&channel, &codec->tx, &codec->rx), "audio", "I2S");
    ESP_RETURN_ON_ERROR(i2s_channel_init_std_mode(codec->tx, &format), "audio", "TX");
    ESP_RETURN_ON_ERROR(i2s_channel_init_std_mode(codec->rx, &format), "audio", "RX");
    i2s_event_callbacks_t rx_events = { .on_recv = RxReceived, .on_recv_q_ovf = RxOverrun };
    i2s_event_callbacks_t tx_events = { .on_send_q_ovf = TxQueueFull, .on_sent = TxSent };
    ESP_RETURN_ON_ERROR(i2s_channel_register_event_callback(codec->rx, &rx_events, codec), "audio", "RX events");
    ESP_RETURN_ON_ERROR(i2s_channel_register_event_callback(codec->tx, &tx_events, codec), "audio", "TX events");

    /* Адаптер кодека при открытии сначала останавливает действующие каналы */
    ESP_RETURN_ON_ERROR(i2s_channel_enable(codec->tx), "audio", "TX start");
    ESP_RETURN_ON_ERROR(i2s_channel_enable(codec->rx), "audio", "RX start");

    audio_codec_i2s_cfg_t stream = { .port = I2S_NUM_1, .rx_handle = codec->rx, .tx_handle = codec->tx };
    const audio_codec_data_if_t *data = audio_codec_new_i2s_data(&stream);
    audio_codec_i2c_cfg_t link = { .addr = ES7210_CODEC_DEFAULT_ADDR, .bus_handle = bus };
    es7210_codec_cfg_t input = { .ctrl_if = audio_codec_new_i2c_ctrl(&link),
        .mic_selected = ES7210_SEL_MIC1 | ES7210_SEL_MIC2 | ES7210_SEL_MIC3 | ES7210_SEL_MIC4 };
    link.addr = ES8311_CODEC_DEFAULT_ADDR;
    es8311_codec_cfg_t output = { .ctrl_if = audio_codec_new_i2c_ctrl(&link),
        .gpio_if = audio_codec_new_gpio(), .codec_mode = ESP_CODEC_DEV_WORK_MODE_DAC,
        .pa_pin = 15, .use_mclk = false };
#if defined(PETBOX_AUDIO_DIAG) && defined(PETBOX_SILENT_DIAG)
    output.pa_pin = -1;
#endif
    ESP_RETURN_ON_FALSE(data && input.ctrl_if && output.ctrl_if && output.gpio_if, ESP_ERR_NO_MEM, "audio", "I2C");

    /* Оба направления сохраняют одинаковые частоту и ширину слота */
    esp_codec_dev_cfg_t dev = { .data_if = data, .codec_if = es7210_codec_new(&input),
        .dev_type = ESP_CODEC_DEV_TYPE_IN };
    ESP_RETURN_ON_FALSE(dev.codec_if, ESP_FAIL, "audio", "ES7210");
    codec->microphone = esp_codec_dev_new(&dev);
    dev.codec_if = es8311_codec_new(&output);
    dev.dev_type = ESP_CODEC_DEV_TYPE_OUT;
    ESP_RETURN_ON_FALSE(dev.codec_if, ESP_FAIL, "audio", "ES8311");
    codec->speaker = esp_codec_dev_new(&dev);
    ESP_RETURN_ON_FALSE(codec->microphone && codec->speaker, ESP_ERR_NO_MEM, "audio", "codec");

    esp_codec_dev_sample_info_t info = { .sample_rate = 16000, .channel = 2, .bits_per_sample = 32 };
    ESP_RETURN_ON_ERROR(esp_codec_dev_open(codec->microphone, &info), "audio", "MIC");
    ESP_RETURN_ON_ERROR(esp_codec_dev_open(codec->speaker, &info), "audio", "DAC");
    ESP_RETURN_ON_ERROR(esp_codec_dev_set_in_gain(codec->microphone, MIC_GAIN_NORMAL_DB), "audio", "MIC");
#if defined(PETBOX_AUDIO_DIAG) && defined(PETBOX_SILENT_DIAG)
    ESP_RETURN_ON_ERROR(esp_codec_dev_set_out_vol(codec->speaker, 60), "audio", "DAC volume");
    ESP_RETURN_ON_ERROR(esp_codec_dev_set_out_mute(codec->speaker, true), "audio", "Silent DAC mute");
    return ESP_OK;
#else
    return esp_codec_dev_set_out_vol(codec->speaker, 60);
#endif
}
