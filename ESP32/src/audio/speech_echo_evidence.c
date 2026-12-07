#include "speech_echo_evidence.h"

#ifdef PETBOX_AUDIO_DIAG
#include <math.h>
#include <string.h>

#include "dl_rfft.h"
#include "esp_heap_caps.h"

enum {
    EVIDENCE_FFT_SAMPLES = 512, // Размер спектрального окна, отсчётов
    EVIDENCE_WINDOW_BLOCKS = 4, // Блоков по 160 отсчётов, содержащих полное окно
    EVIDENCE_HOP_BLOCKS = 2,    // Шаг спектрального окна, блоков
    EVIDENCE_BANDS = 8,         // Полос спектра от 156 до 3469 Гц
    EVIDENCE_ROWS = 224,        // Длина истории полосовых энергий, окон по 20 мс
    EVIDENCE_MIN_PAIRS = 25,    // Минимум пар окон для оценки корреляции
};

typedef struct {
    float clean[EVIDENCE_BANDS];     // Логарифмическая энергия речи, по полосам
    float reference[EVIDENCE_BANDS]; // Логарифмическая энергия опоры, по полосам
} EvidenceRow_t;

struct SpeechEchoEvidence {
    dl_fft_f32_t *fft; // Таблицы прямого преобразования
    _Alignas(16) float scratch[EVIDENCE_FFT_SAMPLES]; // Отсчёты и компоненты спектра FFT
    uint16_t half_window[EVIDENCE_FFT_SAMPLES / 2]; // Первая половина симметричного Ханна, Q15
    int16_t clean[EVIDENCE_WINDOW_BLOCKS][SPEECH_ECHO_EVIDENCE_SAMPLES]; // Кольцо блоков речи, PCM16
    int16_t reference[EVIDENCE_WINDOW_BLOCKS][SPEECH_ECHO_EVIDENCE_SAMPLES]; // Кольцо блоков опоры, PCM16
    EvidenceRow_t rows[EVIDENCE_ROWS]; // Кольцо окон по порядку времени
    unsigned start; // Номер первого блока непрерывного наблюдения
    unsigned last;  // Номер последнего принятого блока
};

// Границы полос по номерам бинов FFT, верхняя граница не входит в полосу.
static const unsigned boundaries[EVIDENCE_BANDS + 1] = {5, 9, 14, 20, 28, 39, 53, 76, 111};

SpeechEchoEvidence_t *SpeechEchoEvidence_Create(void)
{
    const unsigned caps = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
    SpeechEchoEvidence_t *evidence = heap_caps_aligned_calloc(16, 1, sizeof(*evidence), caps);
    if (!evidence)
        return NULL;
    evidence->fft = dl_rfft_f32_init(EVIDENCE_FFT_SAMPLES, caps);
    if (!evidence->fft) {
        heap_caps_free(evidence);
        return NULL;
    }

    for (unsigned index = 0; index < EVIDENCE_FFT_SAMPLES / 2; ++index) {
        float phase = 6.28318530718f * index / (EVIDENCE_FFT_SAMPLES - 1);
        evidence->half_window[index] = (uint16_t)roundf(32768.0f * (0.5f - 0.5f * cosf(phase)));
    }
    return evidence;
}

void SpeechEchoEvidence_Destroy(SpeechEchoEvidence_t *evidence)
{
    if (!evidence)
        return;
    dl_rfft_f32_deinit(evidence->fft);
    heap_caps_free(evidence);
}

void SpeechEchoEvidence_Reset(SpeechEchoEvidence_t *evidence)
{
    if (evidence)
        evidence->start = evidence->last = 0;
}

/* Окно начинается на границе блока. FFT хранит комплексный бин с позиции 2*bin. */
static bool Envelope(SpeechEchoEvidence_t *evidence,
    const int16_t pcm[EVIDENCE_WINDOW_BLOCKS][SPEECH_ECHO_EVIDENCE_SAMPLES],
    unsigned first, float bands[EVIDENCE_BANDS])
{
    for (unsigned index = 0; index < EVIDENCE_FFT_SAMPLES; ++index) {
        unsigned block = (first + index / SPEECH_ECHO_EVIDENCE_SAMPLES) % EVIDENCE_WINDOW_BLOCKS;
        unsigned window = index < EVIDENCE_FFT_SAMPLES / 2 ? index : EVIDENCE_FFT_SAMPLES - 1 - index;
        int sample = pcm[block][index % SPEECH_ECHO_EVIDENCE_SAMPLES];
        evidence->scratch[index] = sample * evidence->half_window[window] * (1.0f / 32768.0f);
    }
    if (dl_rfft_f32_run(evidence->fft, evidence->scratch) != ESP_OK)
        return false;

    for (unsigned band = 0; band < EVIDENCE_BANDS; ++band) {
        unsigned from = boundaries[band];
        unsigned to = boundaries[band + 1];
        float power = 0.0f;
        for (unsigned bin = from; bin < to; ++bin) {
            float real = evidence->scratch[2 * bin];
            float imag = evidence->scratch[2 * bin + 1];
            power += real * real + imag * imag;
        }
        bands[band] = logf(fmaxf(power / (to - from), 1000.0f));
    }
    return true;
}

void SpeechEchoEvidence_Push(SpeechEchoEvidence_t *evidence, unsigned seq,
    const int16_t clean[SPEECH_ECHO_EVIDENCE_SAMPLES],
    const int16_t reference[SPEECH_ECHO_EVIDENCE_SAMPLES])
{
    if (!evidence || !seq)
        return;
    if (!evidence->start || seq != evidence->last + 1)
        evidence->start = seq;
    evidence->last = seq;
    unsigned block = seq % EVIDENCE_WINDOW_BLOCKS;
    memcpy(evidence->clean[block], clean, sizeof(evidence->clean[block]));
    memcpy(evidence->reference[block], reference, sizeof(evidence->reference[block]));

    unsigned offset = seq - evidence->start;
    if (offset < EVIDENCE_WINDOW_BLOCKS - 1)
        return;
    offset -= EVIDENCE_WINDOW_BLOCKS - 1;
    if (offset % EVIDENCE_HOP_BLOCKS)
        return;
    unsigned first = seq - (EVIDENCE_WINDOW_BLOCKS - 1);
    EvidenceRow_t *row = &evidence->rows[(offset / EVIDENCE_HOP_BLOCKS) % EVIDENCE_ROWS];
    if (!Envelope(evidence, evidence->clean, first, row->clean) ||
        !Envelope(evidence, evidence->reference, first, row->reference))
        SpeechEchoEvidence_Reset(evidence);
}

typedef struct {
    float clean, reference;       // Суммы центрированных логарифмов энергии
    float clean2, reference2;     // Суммы квадратов логарифмов энергии
    float cross;                  // Сумма произведений пары логарифмов
} BandMoments_t;

/* Нулевой разброс означает отсутствие различимой огибающей в полосе. */
static float BandCorrelation(BandMoments_t moments, float inverse)
{
    float clean_var = moments.clean2 - moments.clean * moments.clean * inverse;
    float ref_var = moments.reference2 - moments.reference * moments.reference * inverse;
    if (clean_var <= 0.0f || ref_var <= 0.0f)
        return 0.0f;
    float dot = moments.cross - moments.clean * moments.reference * inverse;
    return fmaxf(-1.0f, fminf(1.0f, dot / sqrtf(clean_var * ref_var)));
}

bool SpeechEchoEvidence_ScoreLag(const SpeechEchoEvidence_t *evidence,
    unsigned first, unsigned last, int lag, float *score)
{
    if (!evidence || !evidence->start || !score ||
        lag < -SPEECH_ECHO_EVIDENCE_MAX_LAG || lag > SPEECH_ECHO_EVIDENCE_MAX_LAG ||
        first < evidence->start || last < first || last > evidence->last ||
        last - first < EVIDENCE_WINDOW_BLOCKS - 1)
        return false;
    unsigned begin = (first - evidence->start + EVIDENCE_HOP_BLOCKS - 1) / EVIDENCE_HOP_BLOCKS;
    unsigned end = (last - evidence->start - (EVIDENCE_WINDOW_BLOCKS - 1)) / EVIDENCE_HOP_BLOCKS;
    unsigned latest = (evidence->last - evidence->start - (EVIDENCE_WINDOW_BLOCKS - 1)) / EVIDENCE_HOP_BLOCKS;
    if (latest >= EVIDENCE_ROWS && begin <= latest - EVIDENCE_ROWS)
        return false;

    // У обеих дорожек окно целиком лежит внутри принятой фразы.
    unsigned shift = (unsigned)(lag < 0 ? -lag : lag);
    if (end < begin || end - begin + 1 < EVIDENCE_MIN_PAIRS + shift)
        return false;
    unsigned clean_row = begin + (lag < 0 ? shift : 0);
    unsigned ref_row = begin + (lag > 0 ? shift : 0);
    unsigned count = end - begin + 1 - shift;
    const EvidenceRow_t *base_clean = &evidence->rows[clean_row % EVIDENCE_ROWS];
    const EvidenceRow_t *base_ref = &evidence->rows[ref_row % EVIDENCE_ROWS];
    BandMoments_t moments[EVIDENCE_BANDS] = {0}; // Накопленные моменты по частотным полосам
    for (unsigned index = 0; index < count; ++index) {
        const EvidenceRow_t *clean = &evidence->rows[(clean_row + index) % EVIDENCE_ROWS];
        const EvidenceRow_t *ref = &evidence->rows[(ref_row + index) % EVIDENCE_ROWS];
        for (unsigned band = 0; band < EVIDENCE_BANDS; ++band) {
            // Сдвиг к первому окну уменьшает потери точности при вычитании средних.
            float x = clean->clean[band] - base_clean->clean[band];
            float y = ref->reference[band] - base_ref->reference[band];
            moments[band].clean += x;
            moments[band].reference += y;
            moments[band].clean2 += x * x;
            moments[band].reference2 += y * y;
            moments[band].cross += x * y;
        }
    }

    float ordered[EVIDENCE_BANDS]; // Коэффициенты полос по возрастанию
    for (unsigned band = 0; band < EVIDENCE_BANDS; ++band) {
        float correlation = BandCorrelation(moments[band], 1.0f / count);
        unsigned index = band;
        while (index && ordered[index - 1] > correlation) {
            ordered[index] = ordered[index - 1];
            --index;
        }
        ordered[index] = correlation;
    }
    *score = (ordered[EVIDENCE_BANDS / 2 - 1] + ordered[EVIDENCE_BANDS / 2]) * 0.5f;
    return true;
}
#endif
