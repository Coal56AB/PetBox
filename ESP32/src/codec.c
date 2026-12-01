#include "codec.h"

#include "driver/i2s_std.h"
#include "esp_check.h"
#include "esp_codec_dev_defaults.h"

/* Разделяет тактовые линии двух кодеков, сохраняет четырехканальную раскладку Waveshare */
esp_err_t Codec_Init(Codec_t *codec, i2c_master_bus_handle_t bus)
{
    i2s_chan_handle_t tx, rx;
    i2s_chan_config_t channel = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_1, I2S_ROLE_MASTER);
    channel.auto_clear = true;
    i2s_std_config_t format = { .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(16000),
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_32BIT, I2S_SLOT_MODE_STEREO),
        .gpio_cfg = { .mclk = 2, .bclk = 48, .ws = 38, .dout = 47, .din = 39 } };
    ESP_RETURN_ON_ERROR(i2s_new_channel(&channel, &tx, &rx), "audio", "I2S");
    ESP_RETURN_ON_ERROR(i2s_channel_init_std_mode(tx, &format), "audio", "TX");
    ESP_RETURN_ON_ERROR(i2s_channel_init_std_mode(rx, &format), "audio", "RX");

    /* Адаптер кодека при открытии сначала останавливает действующие каналы */
    ESP_RETURN_ON_ERROR(i2s_channel_enable(tx), "audio", "TX start");
    ESP_RETURN_ON_ERROR(i2s_channel_enable(rx), "audio", "RX start");

    audio_codec_i2s_cfg_t stream = { .port = I2S_NUM_1, .rx_handle = rx, .tx_handle = tx };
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
