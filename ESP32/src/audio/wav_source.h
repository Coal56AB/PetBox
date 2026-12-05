#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

typedef struct WavSource WavSource_t;

/* Проверяет PCM16 и открывает преобразование из частоты файла в 16 кГц */
WavSource_t *WavSource_Open(FILE *file);
/* Освобождает состояние источника, файл принадлежит вызывающей стороне */
void WavSource_Close(WavSource_t *source);
/* Сдвигает позицию от последнего выданного отсчета в секундах */
bool WavSource_Seek(WavSource_t *source, int seconds);
/* Позиция в выходных отсчетах на 16 кГц. */
uint64_t WavSource_Position(const WavSource_t *source);
/* Длительность в выходных отсчетах на 16 кГц. */
uint64_t WavSource_Duration(const WavSource_t *source);
/* Возвращает отсчеты моно PCM16 16 кГц и состояние конца файла */
unsigned WavSource_Read(WavSource_t *source, int16_t *mono, unsigned capacity, bool *ended, bool *error);
