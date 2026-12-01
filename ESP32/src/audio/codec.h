#pragma once

#include "board/board.h"
#include "esp_codec_dev.h"

typedef struct {
    esp_codec_dev_handle_t microphone; // Вход ES7210
    esp_codec_dev_handle_t speaker;    // Выход ES8311
} Codec_t;

/* Открывает общий синхронный тракт 16 кГц */
esp_err_t Codec_Init(Codec_t *codec, i2c_master_bus_handle_t bus);
