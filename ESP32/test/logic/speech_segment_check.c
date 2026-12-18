#include "audio/speech_segment.h"

#include <assert.h>
#include <stdio.h>

/* Между тихими слогами остаются короткие провалы ниже порога. */
static void WakeWithGaps(void)
{
    SpeechSegment_t speech;
    SpeechSegment_Reset(&speech, true);
    for (unsigned block = 0; block < 320; ++block)
        assert(SpeechSegment_Push(&speech, false) == SPEECH_WAIT);
    for (unsigned block = 0; block < 10; ++block)
        assert(SpeechSegment_Push(&speech, block != 3 && block != 7) ==
            (block == 9 ? SPEECH_ACTIVE : SPEECH_WAIT));
    assert(speech.begin <= 320);
    for (unsigned block = 0; block < SPEECH_SILENCE_BLOCKS; ++block)
        assert(SpeechSegment_Push(&speech, false) ==
            (block + 1 == SPEECH_SILENCE_BLOCKS ? SPEECH_READY : SPEECH_ACTIVE));
}

/* Одиночные звуки не складываются в фразу за всё окно ожидания. */
static void WakeWithoutSpeech(void)
{
    SpeechSegment_t speech;
    SpeechSegment_Reset(&speech, true);
    for (unsigned block = 0; block < SPEECH_WAKE_WAIT_BLOCKS; ++block) {
        if (speech.blocks == SPEECH_WAIT_BLOCKS)
            speech.blocks = SPEECH_PREROLL_BLOCKS;
        assert(SpeechSegment_Push(&speech, block % 9 == 0) ==
            (block + 1 == SPEECH_WAKE_WAIT_BLOCKS ? SPEECH_NO_SPEECH : SPEECH_WAIT));
    }
}

/* При ручной записи сохраняется прежний срок и непрерывный старт. */
static void ManualWithoutSpeech(void)
{
    SpeechSegment_t speech;
    SpeechSegment_Reset(&speech, false);
    for (unsigned block = 0; block < SPEECH_WAIT_BLOCKS; ++block)
        assert(SpeechSegment_Push(&speech, block % 5 != 3) ==
            (block + 1 == SPEECH_WAIT_BLOCKS ? SPEECH_NO_SPEECH : SPEECH_WAIT));
}

/* Длинная реплика достигает полного нового предела без ранней остановки. */
static void LongSpeech(void)
{
    SpeechSegment_t speech;
    SpeechSegment_Reset(&speech, true);
    for (unsigned block = 0; block < SPEECH_ACTIVE_BLOCKS; ++block) {
        SpeechSegmentState_t state = SpeechSegment_Push(&speech, true);
        if (block + 1 >= SPEECH_START_BLOCKS && block + 1 < SPEECH_ACTIVE_BLOCKS)
            assert(state == SPEECH_ACTIVE);
    }
    assert(speech.state == SPEECH_READY);
    assert(speech.end - speech.begin == 2000);
}

/* Длинная реплика переживает паузу, после которой короткая уже закончилась бы. */
static void LongPause(void)
{
    SpeechSegment_t speech;
    SpeechSegment_Reset(&speech, true);
    for (unsigned block = 0; block < SPEECH_LONG_AFTER_BLOCKS; ++block)
        SpeechSegment_Push(&speech, true);
    for (unsigned block = 0; block < 70; ++block)
        assert(SpeechSegment_Push(&speech, false) == SPEECH_ACTIVE);
    assert(SpeechSegment_Push(&speech, true) == SPEECH_ACTIVE);
    for (unsigned block = 1; block < SPEECH_LONG_SILENCE_BLOCKS; ++block)
        assert(SpeechSegment_Push(&speech, false) == SPEECH_ACTIVE);
    assert(SpeechSegment_Push(&speech, false) == SPEECH_READY);
}

/* Уже подтверждённая короткая фраза сохраняется даже без новых громких блоков. */
static void BufferedSpeech(void)
{
    SpeechSegment_t speech;
    SpeechSegment_StartBuffered(&speech, 29);
    for (unsigned block = 1; block < SPEECH_BUFFERED_SILENCE_BLOCKS; ++block)
        assert(SpeechSegment_Push(&speech, false) == SPEECH_ACTIVE);
    assert(SpeechSegment_Push(&speech, false) == SPEECH_READY);
    assert(speech.begin == 0 && speech.end == 29 + SPEECH_BUFFERED_TAIL_BLOCKS);

    SpeechSegment_StartBuffered(&speech, 29);
    for (unsigned block = 0; block < SPEECH_SILENCE_BLOCKS; ++block)
        assert(SpeechSegment_Push(&speech, false) == SPEECH_ACTIVE);
    assert(SpeechSegment_Push(&speech, true) == SPEECH_ACTIVE);
}

/* После речи продолжающаяся печать не удерживает активную запись. */
static void SpeechWithTyping(void)
{
    SpeechSegment_t speech;
    SpeechSegment_Reset(&speech, true);
    for (unsigned block = 0; block < 90; ++block)
        SpeechSegment_Push(&speech, SpeechSegment_Activity(&speech, block % 7 != 3));
    assert(speech.state == SPEECH_ACTIVE);
    unsigned end = speech.blocks;
    for (unsigned block = 0; block < SPEECH_SILENCE_BLOCKS; ++block) {
        bool click = block % 11 < 2;
        SpeechSegment_Push(&speech, SpeechSegment_Activity(&speech, click));
    }
    for (unsigned block = 0; block < SPEECH_ACTIVITY_WINDOW && speech.state == SPEECH_ACTIVE; ++block)
        SpeechSegment_Push(&speech, SpeechSegment_Activity(&speech, block % 11 < 2));
    assert(speech.state == SPEECH_READY);
    assert(speech.blocks <= end + SPEECH_SILENCE_BLOCKS + SPEECH_ACTIVITY_WINDOW);
    assert(speech.end >= end);
}

int main(void)
{
    WakeWithGaps();
    WakeWithoutSpeech();
    ManualWithoutSpeech();
    LongSpeech();
    LongPause();
    BufferedSpeech();
    SpeechWithTyping();
    puts("speech segment: OK");
}
