#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum { MP3_INDEX_FEED_BYTES = 4096 };

typedef struct Mp3Index Mp3Index_t;
typedef struct Mp3IndexScan Mp3IndexScan_t;

typedef enum {
    MP3_INDEX_MORE, MP3_INDEX_FOUND, MP3_INDEX_END, MP3_INDEX_INVALID
} Mp3IndexResult_t;

typedef struct {
    uint32_t offset;            // Абсолютная позиция опорного заголовка, байты
    uint32_t frame;             // Номер опорного физического кадра от нуля, включая Xing/Info
    uint32_t start_frame;       // Искомый кадр начала прогрева
    uint32_t target_frame;      // Искомый кадр начала воспроизведения
    uint32_t audio_first_frame; // Номер первого звукового кадра после Xing/Info либо ноль
    uint32_t sample_rate;       // Частота PCM источника, Гц
    uint16_t samples_per_frame; // Отсчеты PCM на канал в одном кадре MPEG
} Mp3IndexPlan_t;

/* Индекс получает один последовательный проход от начала файла и не владеет FILE. */
Mp3Index_t *Mp3Index_Open(void);
void Mp3Index_Close(Mp3Index_t *index);
/* Куски смежные, не длиннее MP3_INDEX_FEED_BYTES. eof отмечает последний кусок, в том числе пустой. */
Mp3IndexResult_t Mp3Index_Feed(Mp3Index_t *index, uint32_t offset, const uint8_t *bytes, size_t size, bool eof);
/* Возвращает абсолютное смещение следующего ожидаемого входного байта. */
uint32_t Mp3Index_NextOffset(const Mp3Index_t *index);
/* Длительность в выходных отсчетах на 16 кГц. Ноль означает отсутствие данных. */
uint64_t Mp3Index_Duration(const Mp3Index_t *index);
/* Строит план от последней подтвержденной опоры. Номера относятся к MPEG-кадрам, без поправки на задержку кодека. */
bool Mp3Index_Plan(const Mp3Index_t *index, uint32_t target_frame, uint32_t preroll, Mp3IndexPlan_t *plan);

/* Отдельный скан читает смежные куски с plan->offset, не меняет исходный индекс и не владеет FILE. */
Mp3IndexScan_t *Mp3IndexScan_Open(const Mp3IndexPlan_t *plan);
void Mp3IndexScan_Close(Mp3IndexScan_t *scan);
/* При FOUND возвращает абсолютную позицию начала прогрева. END означает чистый конец до цели. */
Mp3IndexResult_t Mp3IndexScan_Feed(Mp3IndexScan_t *scan, uint32_t offset, const uint8_t *bytes,
    size_t size, bool eof, uint32_t *found_offset);
