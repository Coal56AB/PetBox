#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

typedef struct Mp3Source Mp3Source_t;

/* Открывает декодер с текущей позиции файла. Все вызовы принадлежат аудиозадаче. */
Mp3Source_t *Mp3Source_Open(FILE *file);
/* Освобождает состояние источника. Файл принадлежит вызывающей стороне. */
void Mp3Source_Close(Mp3Source_t *source);
/* Возвращает отсчеты моно PCM16 16 кГц. Ноль без признаков конца или ошибки означает продолжение разбора. */
unsigned Mp3Source_Read(Mp3Source_t *source, int16_t *mono, unsigned capacity, bool *ended, bool *error);
