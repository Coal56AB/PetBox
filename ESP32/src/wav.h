#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

/* Определяет границы блока моно PCM16 с частотой 16 кГц */
bool Wav_Open(FILE *file, uint32_t *samples);
/* Записывает заголовок моно PCM16 для заданного числа отсчетов */
bool Wav_Header(FILE *file, uint32_t samples);
