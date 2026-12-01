#include "audio/src16.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

enum { INPUT_COUNT = 2305 };

static int16_t input[INPUT_COUNT];                     // Входной PCM16 по номеру отсчета
static int16_t reference[INPUT_COUNT + SRC16_TAIL_COUNT]; // Выход целого блока по номеру отсчета
static int16_t split[INPUT_COUNT + SRC16_TAIL_COUNT];    // Выход разбитых блоков по номеру отсчета

/* После последнего входного отсчета хвост добавляется ровно один раз */
static size_t Complete(Src16_t *state, int16_t *output, size_t count)
{
    int16_t tail[SRC16_TAIL_COUNT]; // Выходные отсчеты за последней границей блока
    size_t tail_count = Src16_Finish(state, tail);
    assert(tail_count <= SRC16_TAIL_COUNT);
    memcpy(output + count, tail, tail_count * sizeof(*output));
    assert(!Src16_Finish(state, tail));
    size_t written;
    assert(!Src16_Process(state, input, 1, tail, SRC16_TAIL_COUNT, &written) && !written);
    return count + tail_count;
}

static void Compare(unsigned rate, size_t length)
{
    Src16_t whole, blocks;
    assert(Src16_Init(&whole, rate) && Src16_Init(&blocks, rate));
    size_t written;
    assert(Src16_Process(&whole, input, length, reference, INPUT_COUNT, &written) == length);
    size_t total = Complete(&whole, reference, written);
    assert(total == (length * 16000 + rate - 1) / rate);
    if (rate == 16000)
        assert(!memcmp(reference, input, length * sizeof(*input)));

    /* Разные размеры входа и выхода включают нулевой лимит приема */
    static const size_t pieces[] = {1, 21, 576, 70, 1152, 17}; // Число отсчетов по номеру шага
    static const size_t caps[] = {0, 7, 1, 160, 39, 38};       // Вместимость выхода по номеру шага
    size_t taken = 0, produced = 0;
    for (unsigned index = 0; taken < length; ++index) {
        unsigned step = index % (sizeof(pieces) / sizeof(*pieces));
        size_t remain = length - taken;
        size_t portion = pieces[step] < remain ? pieces[step] : remain;
        size_t capacity = caps[step];
        size_t room = INPUT_COUNT - produced;
        if (capacity > room)
            capacity = room;
        size_t used = Src16_Process(&blocks, input + taken, portion, split + produced, capacity, &written);
        assert(used <= portion && written <= capacity && (used || !capacity));
        taken += used;
        produced += written;
    }
    assert(Complete(&blocks, split, produced) == total);
    assert(!memcmp(reference, split, total * sizeof(*split)));
}

int main(void)
{
    uint32_t random = 17;
    for (size_t sample = 0; sample < INPUT_COUNT; ++sample) {
        random = random * UINT32_C(1664525) + UINT32_C(1013904223);
        input[sample] = (int16_t)((int)(random >> 16) - 32768);
    }
    static const unsigned rates[] = {16000, 32000, 44100, 48000}; // Входные частоты по сценарию, Гц
    for (unsigned index = 0; index < sizeof(rates) / sizeof(*rates); ++index) {
        for (size_t length = 0; length < 20; ++length)
            Compare(rates[index], length);
        Compare(rates[index], 441);
        Compare(rates[index], 1152);
        Compare(rates[index], INPUT_COUNT);
    }
    Src16_t state;
    assert(!Src16_Init(&state, 22050));
    puts("src16: OK");
    return 0;
}
