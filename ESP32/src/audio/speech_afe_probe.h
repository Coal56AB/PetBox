#pragma once

#ifdef PETBOX_AUDIO_DIAG
#include "speech_interrupt.h"

typedef struct SpeechAfeProbe SpeechAfeProbe_t;
typedef void (*SpeechAfeProbeOutput_t)(void *context,
    const int16_t clean[SPEECH_INTERRUPT_SAMPLES], unsigned sequence);

/* Одной пробой владеет задача DSP. В режиме denoise используется mic_first и опора. */
SpeechAfeProbe_t *SpeechAfeProbe_Create(bool full_duplex, bool aggressive, bool denoise);
void SpeechAfeProbe_Destroy(SpeechAfeProbe_t *probe);

/* Сбрасывает очереди и сборку блоков. Адаптация AFE сохраняется. */
bool SpeechAfeProbe_Reset(SpeechAfeProbe_t *probe);

/* Выдаёт готовые блоки с исходными номерами по порядку. Буфер действует до
 * возврата из обработчика. После ошибки требуется сброс пробы и потребителя. */
bool SpeechAfeProbe_Feed(SpeechAfeProbe_t *probe,
    const int16_t mic_first[SPEECH_INTERRUPT_SAMPLES],
    const int16_t mic_second[SPEECH_INTERRUPT_SAMPLES],
    const int16_t reference[SPEECH_INTERRUPT_SAMPLES], unsigned sequence,
    SpeechAfeProbeOutput_t output, void *context);
#endif
