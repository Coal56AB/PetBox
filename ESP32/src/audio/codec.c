#include "codec.h"

#include "driver/i2s_std.h"
#include "esp_check.h"
#include "esp_codec_dev_defaults.h"
#include "esp_attr.h"
#include "esp_timer.h"

enum { FRAME_BYTES = 8, BLOCK_BYTES = CODEC_BLOCK_FRAMES * FRAME_BYTES,
    DMA_WINDOW_FRAMES = 6 * 240, IO_TIMEOUT_MS = 60 };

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

#ifdef PETBOX_AUDIO_DIAG
/* У тестового тона контрольные отсчеты каждого дескриптора ненулевые */
static bool IRAM_ATTR TxSent(i2s_chan_handle_t channel, i2s_event_data_t *event, void *context)
{
    Codec_t *codec = context;
    if (codec->tx_probe) {
        const uint32_t *words = event->dma_buf;
        if (!(words[0] | words[event->size / 8] | words[event->size / 4 - 2]))
            ++codec->tx_zero_blocks;
    }
    return false;
}
#endif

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

bool Codec_Read(Codec_t *codec, int16_t *slots)
{
    int64_t start = esp_timer_get_time();
    size_t actual = 0;
    esp_err_t result = i2s_channel_read(codec->rx, slots, BLOCK_BYTES, &actual, IO_TIMEOUT_MS);
    return TransferResult(&codec->rx_io, &codec->rx_at_us, start, result, BLOCK_BYTES, actual);
}

bool Codec_Write(Codec_t *codec, const int32_t *stereo)
{
    int64_t start = esp_timer_get_time();
    size_t actual = 0;
    esp_err_t result = i2s_channel_write(codec->tx, stereo, BLOCK_BYTES, &actual, IO_TIMEOUT_MS);
    return TransferResult(&codec->tx_io, &codec->tx_at_us, start, result, BLOCK_BYTES, actual);
}

/* Разделяет тактовые линии двух кодеков, сохраняет четырехканальную раскладку Waveshare */
esp_err_t Codec_Init(Codec_t *codec, i2c_master_bus_handle_t bus)
{
    i2s_chan_config_t channel = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_1, I2S_ROLE_MASTER);
    channel.auto_clear = true;
    /* Один вызов занимает весь дескриптор, общий запас DMA сохраняется */
    channel.dma_frame_num = CODEC_BLOCK_FRAMES;
    channel.dma_desc_num = DMA_WINDOW_FRAMES / CODEC_BLOCK_FRAMES;
    i2s_std_config_t format = { .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(16000),
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_32BIT, I2S_SLOT_MODE_STEREO),
        .gpio_cfg = { .mclk = 2, .bclk = 48, .ws = 38, .dout = 47, .din = 39 } };
    ESP_RETURN_ON_ERROR(i2s_new_channel(&channel, &codec->tx, &codec->rx), "audio", "I2S");
    ESP_RETURN_ON_ERROR(i2s_channel_init_std_mode(codec->tx, &format), "audio", "TX");
    ESP_RETURN_ON_ERROR(i2s_channel_init_std_mode(codec->rx, &format), "audio", "RX");
    i2s_event_callbacks_t rx_events = { .on_recv_q_ovf = RxOverrun };
    i2s_event_callbacks_t tx_events = { .on_send_q_ovf = TxQueueFull,
#ifdef PETBOX_AUDIO_DIAG
        .on_sent = TxSent,
#endif
    };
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
    ESP_RETURN_ON_ERROR(esp_codec_dev_set_in_gain(codec->microphone, 30), "audio", "MIC");
    return esp_codec_dev_set_out_vol(codec->speaker, 60);
}
