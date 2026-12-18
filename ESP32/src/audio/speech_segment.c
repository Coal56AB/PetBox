#include "speech_segment.h"

void SpeechSegment_Reset(SpeechSegment_t *segment, bool wake)
{
    *segment = (SpeechSegment_t){
        .state = SPEECH_WAIT,
        .wait_blocks = wake ? SPEECH_WAKE_WAIT_BLOCKS : SPEECH_WAIT_BLOCKS,
        .active_limit = SPEECH_ACTIVE_BLOCKS,
        .tail_blocks = SPEECH_TAIL_BLOCKS,
        .silence_blocks = SPEECH_SILENCE_BLOCKS,
    };
}

void SpeechSegment_StartBuffered(SpeechSegment_t *segment, unsigned blocks)
{
    *segment = (SpeechSegment_t){
        .state = SPEECH_ACTIVE,
        .blocks = blocks,
        .active_limit = SPEECH_ACTIVE_BLOCKS,
        .tail_blocks = SPEECH_BUFFERED_TAIL_BLOCKS,
        .silence_blocks = SPEECH_BUFFERED_SILENCE_BLOCKS,
    };
}

bool SpeechSegment_Activity(SpeechSegment_t *segment, bool above_gate)
{
    const unsigned mask = (1u << SPEECH_ACTIVITY_WINDOW) - 1;
    segment->activity_window = (uint16_t)(((segment->activity_window << 1) | above_gate) & mask);
    return above_gate && (segment->state != SPEECH_ACTIVE ||
        (unsigned)__builtin_popcount(segment->activity_window) >= SPEECH_ACTIVITY_VOTES);
}

SpeechSegmentState_t SpeechSegment_Push(SpeechSegment_t *segment, bool above_gate)
{
    if (segment->state == SPEECH_READY || segment->state == SPEECH_NO_SPEECH)
        return segment->state;

    ++segment->blocks;
    if (segment->state == SPEECH_WAIT) {
        ++segment->waited;
        if (segment->wait_blocks == SPEECH_WAKE_WAIT_BLOCKS) {
            // Короткие провалы между слогами не стирают уже услышанное.
            unsigned mask = (1u << SPEECH_WAKE_START_WINDOW) - 1;
            segment->wake_window = (uint16_t)(((segment->wake_window << 1) | above_gate) & mask);
            segment->run = (unsigned)__builtin_popcount(segment->wake_window);
        }
        else
            segment->run = above_gate ? segment->run + 1 : 0;
        /* Последний блок ожидания еще может подтвердить начало речи. */
        if (segment->run == SPEECH_START_BLOCKS) {
            unsigned first = segment->blocks - SPEECH_START_BLOCKS;
            segment->speech_begin = first;
            segment->begin = first > SPEECH_PREROLL_BLOCKS ? first - SPEECH_PREROLL_BLOCKS : 0;
            segment->run = 0;
            segment->state = SPEECH_ACTIVE;
        }
        else if (segment->waited == segment->wait_blocks)
            segment->state = SPEECH_NO_SPEECH;
        return segment->state;
    }

    segment->run = above_gate ? 0 : segment->run + 1;
    unsigned active = segment->blocks - segment->speech_begin;
    unsigned silence = active - segment->run >= SPEECH_LONG_AFTER_BLOCKS ?
        SPEECH_LONG_SILENCE_BLOCKS : segment->silence_blocks;
    if (segment->run >= silence || active >= segment->active_limit) {
        /* В отрезок входит только начало завершающей тишины. */
        unsigned discard = segment->run > segment->tail_blocks ? segment->run - segment->tail_blocks : 0;
        segment->end = segment->blocks - discard;
        segment->state = SPEECH_READY;
    }
    return segment->state;
}
