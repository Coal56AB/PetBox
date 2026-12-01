#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum { SRC16_SECTIONS = 4, SRC16_TAPS = 6, SRC16_SOURCE_STEP = 160, SRC16_TAIL_COUNT = 2 };

typedef struct {
    float delay[SRC16_SECTIONS][2]; // Состояния по секции и номеру задержки, отсчеты PCM16
    float history[SRC16_TAPS];      // Отфильтрованные отсчеты по возрастанию времени, PCM16
    uint16_t phase;                // Срок следующего выхода, единицы 1/160 входного отсчета
    uint16_t step;                 // Интервал выхода в тех же единицах, ноль вне потока
} Src16_t;

/* Усредняет левый и правый каналы в моно на месте. */
void Src16_MixStereo(int16_t *interleaved, size_t frames);
/* Выбирает допустимую входную частоту и сбрасывает временное состояние */
bool Src16_Init(Src16_t *state, unsigned rate);
/* Возвращает число принятых входных отсчетов и сообщает число выходных */
size_t Src16_Process(Src16_t *state, const int16_t *input, size_t count,
    int16_t *output, size_t capacity, size_t *written);
/* Завершает поток и возвращает число отсчетов в выходном хвосте */
size_t Src16_Finish(Src16_t *state, int16_t tail[SRC16_TAIL_COUNT]);
