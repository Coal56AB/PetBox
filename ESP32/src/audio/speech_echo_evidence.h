#pragma once

#ifdef PETBOX_AUDIO_DIAG
#include <stdbool.h>
#include <stdint.h>

enum {
    SPEECH_ECHO_EVIDENCE_SAMPLES = 160, // Отсчётов PCM16 на канал, 10 мс
    SPEECH_ECHO_EVIDENCE_MAX_LAG = 9,   // Максимальный сдвиг опоры, шагов по 20 мс
};

typedef struct SpeechEchoEvidence SpeechEchoEvidence_t;

/* Одним экземпляром владеет задача DSP. */
SpeechEchoEvidence_t *SpeechEchoEvidence_Create(void);
void SpeechEchoEvidence_Destroy(SpeechEchoEvidence_t *evidence);
void SpeechEchoEvidence_Reset(SpeechEchoEvidence_t *evidence);

/* Номера блоков DSP начинаются с единицы. Пропущенный блок начинает новое наблюдение. */
void SpeechEchoEvidence_Push(SpeechEchoEvidence_t *evidence, unsigned seq,
    const int16_t clean[SPEECH_ECHO_EVIDENCE_SAMPLES],
    const int16_t reference[SPEECH_ECHO_EVIDENCE_SAMPLES]);

/* Границы фразы включены. Положительный lag сравнивает с более поздней опорой.
 * Функция выдаёт медиану корреляций при наличии 25 полных пар спектральных окон. */
bool SpeechEchoEvidence_ScoreLag(const SpeechEchoEvidence_t *evidence,
    unsigned first, unsigned last, int lag, float *score);
#endif
