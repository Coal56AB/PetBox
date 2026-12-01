#pragma once

#include <stdbool.h>

enum {
    SPEECH_START_BLOCKS = 8,      // Блоки над порогом для подтверждения начала
    SPEECH_WAIT_BLOCKS = 250,     // Предел ожидания начала, блоки
    SPEECH_PREROLL_BLOCKS = 20,   // Предыстория перед речью, блоки
    SPEECH_SILENCE_BLOCKS = 55,   // Тихие блоки для подтверждения окончания
    SPEECH_TAIL_BLOCKS = 10,      // Тихие блоки в сохраненном хвосте
    SPEECH_ACTIVE_BLOCKS = 800,   // Предел от первого речевого блока, блоки
    SPEECH_SESSION_BLOCKS = SPEECH_WAIT_BLOCKS - SPEECH_START_BLOCKS + SPEECH_ACTIVE_BLOCKS
};

typedef enum {
    SPEECH_WAIT,
    SPEECH_ACTIVE,
    SPEECH_READY,
    SPEECH_NO_SPEECH
} SpeechSegmentState_t;

typedef struct {
    SpeechSegmentState_t state; // Состояние ручной сессии
    unsigned blocks;            // Число принятых блоков по 10 мс
    unsigned begin;             // Индекс первого блока отрезка, включая предысторию
    unsigned end;               // Индекс за последним блоком отрезка, действителен в SPEECH_READY
    unsigned speech_begin;      // Индекс первого блока подтвержденной серии
    unsigned run;               // Серия громких блоков в WAIT или тихих в ACTIVE
} SpeechSegment_t;

/* Сессией владеет один поток. Индексы отсчитываются от нуля. */
void SpeechSegment_Reset(SpeechSegment_t *segment);
/* Принимает очередной блок 10 мс. После завершения состояние сохраняется до сброса. */
SpeechSegmentState_t SpeechSegment_Push(SpeechSegment_t *segment, bool above_gate);
