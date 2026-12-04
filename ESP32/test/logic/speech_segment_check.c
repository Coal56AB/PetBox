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

int main(void)
{
    WakeWithGaps();
    WakeWithoutSpeech();
    ManualWithoutSpeech();
    puts("speech segment: OK");
}
