#include "speech_segment.h"

void SpeechSegment_Reset(SpeechSegment_t *segment)
{
    *segment = (SpeechSegment_t){.state = SPEECH_WAIT};
}

SpeechSegmentState_t SpeechSegment_Push(SpeechSegment_t *segment, bool above_gate)
{
    if (segment->state == SPEECH_READY || segment->state == SPEECH_NO_SPEECH)
        return segment->state;

    ++segment->blocks;
    if (segment->state == SPEECH_WAIT) {
        segment->run = above_gate ? segment->run + 1 : 0;
        /* Последний блок ожидания еще может подтвердить начало речи. */
        if (segment->run == SPEECH_START_BLOCKS) {
            unsigned first = segment->blocks - SPEECH_START_BLOCKS;
            segment->speech_begin = first;
            segment->begin = first > SPEECH_PREROLL_BLOCKS ? first - SPEECH_PREROLL_BLOCKS : 0;
            segment->run = 0;
            segment->state = SPEECH_ACTIVE;
        }
        else if (segment->blocks == SPEECH_WAIT_BLOCKS)
            segment->state = SPEECH_NO_SPEECH;
        return segment->state;
    }

    segment->run = above_gate ? 0 : segment->run + 1;
    if (segment->run == SPEECH_SILENCE_BLOCKS ||
        segment->blocks - segment->speech_begin == SPEECH_ACTIVE_BLOCKS) {
        /* В отрезок входит только начало завершающей тишины. */
        unsigned discard = segment->run > SPEECH_TAIL_BLOCKS ? segment->run - SPEECH_TAIL_BLOCKS : 0;
        segment->end = segment->blocks - discard;
        segment->state = SPEECH_READY;
    }
    return segment->state;
}
