#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

typedef struct Mp3Source Mp3Source_t;

/* Возвращает число байтов, ноль без признаков конца и ошибки означает ожидание данных. */
typedef size_t (*Mp3InputRead_t)(void *context, uint8_t *dst, size_t capacity, bool *ended, bool *error);

/* Открывает декодер с текущей позиции файла. Все вызовы принадлежат аудиозадаче. */
Mp3Source_t *Mp3Source_Open(FILE *file);
/* Открывает декодер для неблокирующего входа, контекст принадлежит вызывающей стороне. */
Mp3Source_t *Mp3Source_OpenInput(Mp3InputRead_t read, void *context);
/* Освобождает состояние источника. Файл принадлежит вызывающей стороне. */
void Mp3Source_Close(Mp3Source_t *source);
/* Доступность перемотки зависит от подтвержденного индекса локального файла. */
bool Mp3Source_CanSeek(const Mp3Source_t *source);
/* Ставит смещение в секундах, работу выполняют очередные чтения PCM. */
bool Mp3Source_Seek(Mp3Source_t *source, int seconds);
bool Mp3Source_Seeking(const Mp3Source_t *source);
/* Позиция или цель перемотки, выходные отсчеты на 16 кГц. */
uint64_t Mp3Source_Position(const Mp3Source_t *source);
/* Длительность в выходных отсчетах на 16 кГц. Ноль означает отсутствие данных. */
uint64_t Mp3Source_Duration(const Mp3Source_t *source);
/* Возвращает отсчеты моно PCM16 16 кГц. Ноль без признаков конца или ошибки означает продолжение разбора. */
unsigned Mp3Source_Read(Mp3Source_t *source, int16_t *mono, unsigned capacity, bool *ended, bool *error);
