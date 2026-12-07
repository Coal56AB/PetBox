#include "speech_echo_spectrum.h"

#ifdef PETBOX_AUDIO_DIAG
#include <math.h>
#include <string.h>

#include "dl_rfft.h"
#include "esp_heap_caps.h"

enum {
    SPECTRUM_BINS = SPEECH_ECHO_SPECTRUM_LATENCY + 1, // Частоты от DC до Найквиста
    SPECTRUM_WARM_FRAMES = 100,                       // Шаги начальной подстройки
};

typedef struct {
    float power;      // Средняя мощность опоры в полосе FFT
    float cross_real; // Действительная часть средней корреляции микрофона и опоры
    float cross_imag; // Мнимая часть средней корреляции микрофона и опоры
} SpectrumBin_t;

struct SpeechEchoSpectrum {
    dl_fft_f32_t *fft; // Таблицы прямого и обратного преобразования
    _Alignas(16) float mic_fft[SPEECH_ECHO_SPECTRUM_SAMPLES]; // Отсчёт или компонент спектра микрофона
    _Alignas(16) float ref_fft[SPEECH_ECHO_SPECTRUM_SAMPLES]; // Отсчёт или компонент спектра опоры
    float window[SPEECH_ECHO_SPECTRUM_SAMPLES];    // Вес Ханна по индексу отсчёта
    float synthesis[SPEECH_ECHO_SPECTRUM_SAMPLES]; // Вес синтеза с учётом перекрытия
    int16_t mic_previous[SPEECH_ECHO_SPECTRUM_LATENCY]; // Отсчёт прошлой половины микрофона
    int16_t ref_previous[SPEECH_ECHO_SPECTRUM_LATENCY]; // Отсчёт прошлой половины опоры
    float overlap[SPEECH_ECHO_SPECTRUM_LATENCY]; // Индекс отсчёта в хвосте синтеза
    SpectrumBin_t bins[SPECTRUM_BINS]; // Индекс полосы FFT от DC до Найквиста
    unsigned warm_frames; // Число обработанных шагов до конца начальной подстройки
};

SpeechEchoSpectrum_t *SpeechEchoSpectrum_Create(void)
{
    const uint32_t caps = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
    SpeechEchoSpectrum_t *filter = heap_caps_aligned_calloc(16, 1, sizeof(*filter), caps);
    if (!filter)
        return NULL;
    filter->fft = dl_rfft_f32_init(SPEECH_ECHO_SPECTRUM_SAMPLES, caps);
    if (!filter->fft) {
        heap_caps_free(filter);
        return NULL;
    }

    /* Периодическое окно Ханна. Сумма квадратов двух соседних окон задаёт масштаб синтеза. */
    const unsigned half = SPEECH_ECHO_SPECTRUM_LATENCY;
    for (unsigned i = 0; i < SPEECH_ECHO_SPECTRUM_SAMPLES; ++i)
        filter->window[i] = 0.5f - 0.5f * cosf(6.28318530718f * i / SPEECH_ECHO_SPECTRUM_SAMPLES);
    for (unsigned i = 0; i < half; ++i) {
        float first = filter->window[i];
        float second = filter->window[i + half];
        float scale = 1.0f / (first * first + second * second);
        filter->synthesis[i] = first * scale;
        filter->synthesis[i + half] = second * scale;
    }
    return filter;
}

void SpeechEchoSpectrum_Destroy(SpeechEchoSpectrum_t *filter)
{
    if (!filter)
        return;
    dl_rfft_f32_deinit(filter->fft);
    heap_caps_free(filter);
}

void SpeechEchoSpectrum_Reset(SpeechEchoSpectrum_t *filter)
{
    if (!filter)
        return;
    memset(filter->mic_previous, 0, sizeof(filter->mic_previous));
    memset(filter->ref_previous, 0, sizeof(filter->ref_previous));
    memset(filter->overlap, 0, sizeof(filter->overlap));
    memset(filter->bins, 0, sizeof(filter->bins));
    filter->warm_frames = 0;
}

/* Оценка предыдущих кадров вычитается перед обновлением корреляций. */
static void SubtractEcho(SpeechEchoSpectrum_t *filter)
{
    const float alpha = filter->warm_frames < SPECTRUM_WARM_FRAMES ? 0.045f : 0.012f;
    /* В прототипе STFT делится на сумму окна. ESP-DL FFT сохраняет исходный масштаб. */
    const float power_floor = 0.01f * SPEECH_ECHO_SPECTRUM_LATENCY * SPEECH_ECHO_SPECTRUM_LATENCY;
    for (unsigned bin = 0; bin < SPECTRUM_BINS; ++bin) {
        /* SDK хранит действительные DC и Найквист в первых двух позициях. */
        bool complex_bin = bin != 0 && bin != SPECTRUM_BINS - 1;
        unsigned index = bin == SPECTRUM_BINS - 1 ? 1 : 2 * bin;
        float mr = filter->mic_fft[index];
        float rr = filter->ref_fft[index];
        float mi = complex_bin ? filter->mic_fft[index + 1] : 0.0f;
        float ri = complex_bin ? filter->ref_fft[index + 1] : 0.0f;
        SpectrumBin_t *estimate = &filter->bins[bin];
        float inv_power = 1.0f / fmaxf(estimate->power, power_floor);
        filter->mic_fft[index] = mr - (estimate->cross_real * rr - estimate->cross_imag * ri) * inv_power;
        if (complex_bin)
            filter->mic_fft[index + 1] = mi - (estimate->cross_real * ri + estimate->cross_imag * rr) * inv_power;

        estimate->power += alpha * (rr * rr + ri * ri - estimate->power);
        estimate->cross_real += alpha * (mr * rr + mi * ri - estimate->cross_real);
        estimate->cross_imag += alpha * (mi * rr - mr * ri - estimate->cross_imag);
    }
}

/* Один шаг принимает правую половину окна и выдаёт левую с хвостом прошлого шага. */
static bool ProcessHalf(SpeechEchoSpectrum_t *filter,
    const int16_t *mic, const int16_t *reference, int16_t *clean)
{
    const unsigned half = SPEECH_ECHO_SPECTRUM_LATENCY;
    for (unsigned i = 0; i < half; ++i) {
        filter->mic_fft[i] = filter->mic_previous[i] * filter->window[i];
        filter->ref_fft[i] = filter->ref_previous[i] * filter->window[i];
        filter->mic_previous[i] = mic[i];
        filter->ref_previous[i] = reference[i];
        filter->mic_fft[i + half] = mic[i] * filter->window[i + half];
        filter->ref_fft[i + half] = reference[i] * filter->window[i + half];
    }
    if (dl_rfft_f32_run(filter->fft, filter->mic_fft) != ESP_OK ||
        dl_rfft_f32_run(filter->fft, filter->ref_fft) != ESP_OK)
        return false;
    SubtractEcho(filter);
    if (dl_irfft_f32_run(filter->fft, filter->mic_fft) != ESP_OK)
        return false;

    for (unsigned i = 0; i < half; ++i) {
        float sample = 8.0f * (filter->overlap[i] + filter->mic_fft[i] * filter->synthesis[i]);
        filter->overlap[i] = filter->mic_fft[i + half] * filter->synthesis[i + half];
        if (!isfinite(sample) || !isfinite(filter->overlap[i]))
            return false;
        if (filter->warm_frames == 0)
            clean[i] = 0;
        else
            clean[i] = (int16_t)roundf(fmaxf(INT16_MIN, fminf(INT16_MAX, sample)));
    }
    if (filter->warm_frames < SPECTRUM_WARM_FRAMES)
        ++filter->warm_frames;
    return true;
}

bool SpeechEchoSpectrum_Process(SpeechEchoSpectrum_t *filter,
    const int16_t mic[SPEECH_ECHO_SPECTRUM_SAMPLES],
    const int16_t reference[SPEECH_ECHO_SPECTRUM_SAMPLES],
    int16_t clean[SPEECH_ECHO_SPECTRUM_SAMPLES])
{
    const unsigned half = SPEECH_ECHO_SPECTRUM_LATENCY;
    if (filter && ProcessHalf(filter, mic, reference, clean) &&
        ProcessHalf(filter, mic + half, reference + half, clean + half))
        return true;
    memset(clean, 0, SPEECH_ECHO_SPECTRUM_SAMPLES * sizeof(*clean));
    SpeechEchoSpectrum_Reset(filter);
    return false;
}
#endif
