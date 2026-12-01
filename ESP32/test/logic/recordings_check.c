#include "audio/recordings.h"

#include <assert.h>
#include <stdio.h>

static void TestNames(void)
{
    assert(RecordingNumber("PB00001.WAV") == 1);
    assert(RecordingNumber("pB00042.WaV") == 42);
    assert(RecordingNumber("PB99999.WAV") == RECORDING_MAX);
    static const char *const invalid[] = {
        NULL, "", "PB00000.WAV", "PB0001.WAV", "PB123456.WAV", "PB0123a.WAV",
        "pA12345.WAV", "/PB12345.WAV", "PB12345.TMP", "PB12345.WAV ", "PB12345.wav.tmp"
    };
    for (unsigned index = 0; index < sizeof(invalid) / sizeof(*invalid); ++index)
        assert(!RecordingNumber(invalid[index]));
}

static void TestSparse(void)
{
    static const unsigned numbers[] = {1, 7, 8, 9, 15, 16, 17, 2000, 90001, RECORDING_MAX}; // Возрастание номеров
    const unsigned count = sizeof(numbers) / sizeof(*numbers);
    RecordingIndex_t index = {0};
    assert(!RecordingIndex_Next(&index, 0) && !RecordingIndex_Previous(&index, 0));
    assert(!RecordingIndex_Mark(&index, 0) && !RecordingIndex_Mark(&index, RECORDING_MAX + 1));
    for (unsigned i = 0; i < count; ++i) {
        assert(RecordingIndex_Mark(&index, numbers[i]));
        assert(!RecordingIndex_Mark(&index, numbers[i]));
        assert(index.count == i + 1);
    }

    unsigned next = 0;
    for (unsigned i = 0; i < count; ++i) {
        next = RecordingIndex_Next(&index, next);
        assert(next == numbers[i]);
    }
    assert(RecordingIndex_Next(&index, next) == numbers[0]);
    unsigned previous = 0;
    for (unsigned i = count; i > 0; --i) {
        previous = RecordingIndex_Previous(&index, previous);
        assert(previous == numbers[i - 1]);
    }
    assert(RecordingIndex_Previous(&index, previous) == numbers[count - 1]);
    assert(RecordingIndex_Next(&index, 2500) == 90001);
    assert(RecordingIndex_Previous(&index, 2500) == 2000);

    for (unsigned i = 0; i + 1 < count; ++i) {
        assert(RecordingIndex_Remove(&index, numbers[i]));
        assert(!RecordingIndex_Remove(&index, numbers[i]));
        assert(index.count == count - i - 1);
    }
    assert(RecordingIndex_Next(&index, RECORDING_MAX) == RECORDING_MAX);
    assert(RecordingIndex_Previous(&index, RECORDING_MAX) == RECORDING_MAX);
    assert(RecordingIndex_Remove(&index, RECORDING_MAX));
    assert(!index.count && !RecordingIndex_Next(&index, 1) && !RecordingIndex_Previous(&index, 1));
}

static void TestFull(void)
{
    RecordingIndex_t index = {0};
    for (unsigned number = 1; number <= RECORDING_MAX; ++number)
        assert(RecordingIndex_Mark(&index, number));
    assert(index.count == RECORDING_MAX);
    for (unsigned number = 1; number < RECORDING_MAX; ++number) {
        assert(RecordingIndex_Next(&index, number) == number + 1);
        assert(RecordingIndex_Previous(&index, number + 1) == number);
    }
    for (unsigned number = RECORDING_MAX; number > 0; --number)
        assert(RecordingIndex_Remove(&index, number));
    assert(!index.count);
}

int main(void)
{
    TestNames();
    TestSparse();
    TestFull();
    puts("recordings index: OK");
    return 0;
}
