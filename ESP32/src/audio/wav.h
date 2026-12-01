#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

enum { WAV_HEADER_BYTES = 44 };

typedef struct {
    uint32_t frames;   // Число кадров PCM, по одному отсчету на канал
    uint32_t rate;     // Частота PCM, Гц
    uint32_t channels; // Число каналов в кадре
} WavPcmInfo_t;

/* Проверяет PCM16 и ставит указатель файла на начало звуковых данных */
bool Wav_OpenMusic(FILE *file, WavPcmInfo_t *info);
/* Определяет границы блока моно PCM16 с частотой 16 кГц */
bool Wav_Open(FILE *file, uint32_t *samples);
/* Формирует заголовок моно PCM16 на 16 кГц без записи в файл. */
bool Wav_MakeHeader(uint8_t header[WAV_HEADER_BYTES], uint32_t samples);
/* Записывает заголовок моно PCM16 для заданного числа отсчетов */
bool Wav_Header(FILE *file, uint32_t samples);
