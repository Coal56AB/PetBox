#pragma once

#include <stdbool.h>
#include <stdint.h>

enum {
    SPEECH_START_BLOCKS = 8,      // Блоки над порогом для подтверждения начала
    SPEECH_WAKE_START_WINDOW = 14, // Последние блоки для мягкого начала после пробуждения
    SPEECH_WAIT_BLOCKS = 250,     // Предел ожидания начала, блоки
    SPEECH_WAKE_WAIT_BLOCKS = 6000, // Минута ожидания вопроса, блоки
    SPEECH_PREROLL_BLOCKS = 30,   // Предыстория перед речью, блоки
    SPEECH_SILENCE_BLOCKS = 55,   // Тихие блоки для подтверждения окончания
    SPEECH_BUFFERED_SILENCE_BLOCKS = 85, // Пауза после перебивания, блоки по 10 мс
    SPEECH_LONG_AFTER_BLOCKS = 400, // Длительность реплики для более длинной паузы, блоки
    SPEECH_LONG_SILENCE_BLOCKS = 95, // Пауза для завершения длинной реплики, блоки
    SPEECH_TAIL_BLOCKS = 18,      // Тихие блоки в сохраненном хвосте
    SPEECH_BUFFERED_TAIL_BLOCKS = 30, // Блоки для тихих слогов после перебивания
    SPEECH_ACTIVE_BLOCKS = 2000,  // Предел от первого речевого блока, 20 секунд
    SPEECH_SESSION_BLOCKS = SPEECH_WAIT_BLOCKS - SPEECH_START_BLOCKS + SPEECH_ACTIVE_BLOCKS
};

enum {
    SPEECH_QUIET_BACKGROUND_MAX = 35, // Фон тихого разговора, средний модуль PCM16
    SPEECH_QUIET_START_MIN = 24,       // Нижний порог начала после пробуждения, средний модуль PCM16
    SPEECH_QUIET_START_EDGE_RATIO = 8, // Максимальное отношение среднего модуля к разности отсчётов при начале речи
    SPEECH_QUIET_CONTINUE_MIN = 24,   // Нижний порог продолжения, средний модуль PCM16
    SPEECH_QUIET_START_MARGIN = 4,    // Добавка к фону в ожидании речи, средний модуль PCM16
    SPEECH_QUIET_CONTINUE_MARGIN = 7, // Добавка к фону, средний модуль PCM16
    SPEECH_QUIET_START_PERCENT = 125, // Множитель фона при начале, %
    SPEECH_QUIET_CONTINUE_PERCENT = 115, // Множитель фона при продолжении, %
    SPEECH_ACTIVITY_WINDOW = 12,      // Окно подтверждения активности в конце фразы, блоки
    SPEECH_ACTIVITY_VOTES = 5,        // Минимум речевых блоков в окне
    SPEECH_NOISE_TAIL_BLOCKS = 10     // Тихие блоки до подавления фона, по 10 мс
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
    unsigned wait_blocks;       // Предел ожидания начала вопроса, блоки
    unsigned waited;            // Блоки ожидания, включая отброшенную тишину
    uint16_t wake_window;       // Бит по возрасту блока для прерывистых слогов
    uint16_t activity_window;   // Бит по возрасту блока для конца фразы на фоне импульсного шума
    unsigned begin;             // Индекс первого блока отрезка, включая предысторию
    unsigned end;               // Индекс за последним блоком отрезка, действителен в SPEECH_READY
    unsigned speech_begin;      // Индекс первого блока подтвержденной серии
    unsigned active_limit;      // Максимальная речь после подтверждения, блоки по 10 мс
    unsigned tail_blocks;       // Сохраняемый хвост ниже порога, блоки по 10 мс
    unsigned silence_blocks;    // Пауза для завершения короткой реплики, блоки по 10 мс
    unsigned run;               // Серия громких блоков при ручном запуске или тихих в ACTIVE
} SpeechSegment_t;

/* Сессией владеет один поток. Индексы отсчитываются от нуля. */
void SpeechSegment_Reset(SpeechSegment_t *segment, bool wake);
/* Подтверждённое начало уже лежит в буфере с нулевого блока. */
void SpeechSegment_StartBuffered(SpeechSegment_t *segment, unsigned blocks);
/* Одиночные звуки после речи не продлевают фразу. */
bool SpeechSegment_Activity(SpeechSegment_t *segment, bool above_gate);
/* Принимает очередной блок 10 мс. После завершения состояние сохраняется до сброса. */
SpeechSegmentState_t SpeechSegment_Push(SpeechSegment_t *segment, bool above_gate);
