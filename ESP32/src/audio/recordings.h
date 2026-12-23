#pragma once

#include <stdbool.h>
#include <stdint.h>

enum { RECORDING_MAX = 99999, RECORDING_INDEX_BYTES = (RECORDING_MAX + 7) / 8 };

typedef struct {
    uint8_t bits[RECORDING_INDEX_BYTES]; // Бит по номеру записи минус один
    unsigned count;                    // Число отмеченных записей
} RecordingIndex_t;

/* Возвращает номер имени PB00001.WAV...PB99999.WAV или ноль */
unsigned RecordingNumber(const char *name);
/* Удаляет файлы собственных записей при полном сбросе. */
bool Recordings_ClearHistory(const char *directory);
/* Отмечает запись и возвращает признак изменения индекса */
bool RecordingIndex_Mark(RecordingIndex_t *index, unsigned number);
/* Убирает запись и возвращает признак изменения индекса */
bool RecordingIndex_Remove(RecordingIndex_t *index, unsigned number);
/* Ищет больший номер с переходом к первому. Ноль означает начало списка */
unsigned RecordingIndex_Next(const RecordingIndex_t *index, unsigned number);
/* Ищет меньший номер с переходом к последнему. Ноль означает конец списка */
unsigned RecordingIndex_Previous(const RecordingIndex_t *index, unsigned number);
