#pragma once

#include <stdbool.h>
#include <stdio.h>

enum { ID3_TEXT_BYTES = 96 };

typedef struct {
    char title[ID3_TEXT_BYTES];  // Название, байты UTF-8 по позиции с завершающим нулем
    char artist[ID3_TEXT_BYTES]; // Исполнитель, байты UTF-8 по позиции с завершающим нулем
} Id3Info_t;

/* Возвращает хотя бы одно поле с восстановлением исходной позиции открытого файла. При отказе поля пусты. */
bool Id3_Read(FILE *file, Id3Info_t *info);
