#include "speech_direction_probe.h"

#ifdef PETBOX_AUDIO_DIAG
#include <math.h>
#include <string.h>

#include "dl_rfft.h"
#include "esp_heap_caps.h"

enum {
    DIRECTION_WINDOW = 512,       // Размер окна FFT, отсчётов
    DIRECTION_CHANNELS = 3,       // Первый микрофон, второй микрофон, опора
    DIRECTION_MIC_LEAD = 37,      // Измеренное упреждение микрофона, отсчётов
    DIRECTION_MAX_DELAY = 128,    // Предельная внесённая задержка, отсчётов
    DIRECTION_BANDS = 3,          // Полосы частот в медиане
    DIRECTION_FIRST_BIN = 12,     // Первая полоса с 375 Гц, индекс FFT
    DIRECTION_END_BIN = 122,      // Первая частота не ниже 3800 Гц, индекс FFT
    DIRECTION_MEDIAN = 9,         // Размер окна медианы, кадров
    DIRECTION_VOTES = 5,          // Размер окна голосования, кадров
    DIRECTION_LEARN = 13600,      // Конец быстрой подстройки, отсчётов от сброса
    DIRECTION_READY = 14400,      // Начало детекции, отсчётов от сброса
};

typedef struct {
    float first_real;    // Действительная часть корреляции первого микрофона с опорой
    float first_imag;    // Мнимая часть корреляции первого микрофона с опорой
    float second_real;   // Действительная часть корреляции второго микрофона с опорой
    float second_imag;   // Мнимая часть корреляции второго микрофона с опорой
    float second_power;  // Средняя мощность второго микрофона
    float ref_power;     // Средняя мощность опоры
} DirectionBin_t;

typedef struct {
    DirectionBin_t bins[DIRECTION_END_BIN - DIRECTION_FIRST_BIN]; // Индекс относительно первой полосы
    int16_t window[DIRECTION_CHANNELS][DIRECTION_WINDOW]; // Индексы канала и отсчёта в кольце FFT
    int16_t delay[DIRECTION_CHANNELS][DIRECTION_MAX_DELAY - DIRECTION_MIC_LEAD]; // Индексы канала и задержки
    float recent[DIRECTION_MEDIAN]; // Индекс кадра в кольце оценок
    unsigned observed;              // Отсчётов от сброса до конца начального интервала
    unsigned until_fft;             // Отсчётов до конца следующего окна FFT
    unsigned next_sample;           // Индекс записи в кольцо FFT
    unsigned delay_length;          // Длина выравнивающей задержки, отсчётов
    unsigned delay_next;            // Индекс записи в кольцо выравнивания
    unsigned recent_next;           // Индекс записи в кольцо оценок
    unsigned recent_count;          // Число заполненных ячеек кольца медианы
    unsigned votes;                 // Последние пять признаков превышения порога, по битам
    bool delay_mics;                // Выравнивание задерживает микрофоны
} DirectionStream_t;

struct SpeechDirectionProbe {
    dl_fft_f32_t *fft; // Таблицы FFT
    _Alignas(16) float spectrum[DIRECTION_CHANNELS][DIRECTION_WINDOW]; // Канал и упакованный компонент FFT
    float hann[DIRECTION_WINDOW]; // Вес Ханна по индексу отсчёта, делённый на сумму окна
    DirectionStream_t stream;     // Состояние наблюдений с последнего сброса
};

SpeechDirectionProbe_t *SpeechDirectionProbe_Create(void)
{
    const uint32_t caps = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
    SpeechDirectionProbe_t *probe = heap_caps_aligned_calloc(16, 1, sizeof(*probe), caps);
    if (!probe)
        return NULL;
    probe->fft = dl_rfft_f32_init(DIRECTION_WINDOW, caps);
    if (!probe->fft) {
        heap_caps_free(probe);
        return NULL;
    }

    /* Нормировка спектра соответствует периодическому окну Ханна в SciPy. */
    for (unsigned i = 0; i < DIRECTION_WINDOW; ++i)
        probe->hann[i] = (1.0f - cosf(6.28318530718f * i / DIRECTION_WINDOW)) / DIRECTION_WINDOW;
    SpeechDirectionProbe_Reset(probe, 0);
    return probe;
}

void SpeechDirectionProbe_Destroy(SpeechDirectionProbe_t *probe)
{
    if (!probe)
        return;
    dl_rfft_f32_deinit(probe->fft);
    heap_caps_free(probe);
}

void SpeechDirectionProbe_Reset(SpeechDirectionProbe_t *probe, unsigned mic_delay)
{
    if (!probe)
        return;
    if (mic_delay > DIRECTION_MAX_DELAY)
        mic_delay = DIRECTION_MAX_DELAY;
    DirectionStream_t *stream = &probe->stream;
    memset(stream, 0, sizeof(*stream));
    stream->until_fft = DIRECTION_WINDOW;
    stream->delay_mics = mic_delay < DIRECTION_MIC_LEAD;
    stream->delay_length = stream->delay_mics ? DIRECTION_MIC_LEAD - mic_delay : mic_delay - DIRECTION_MIC_LEAD;
}

/* Доля общей составляющей, которая остаётся после проекции эха. */
static float BandScore(SpeechDirectionProbe_t *probe, unsigned first, unsigned end, float alpha)
{
    float cross_sum = 0.0f;
    float power_sum = 0.0f;
    for (unsigned bin = first; bin < end; ++bin) {
        const unsigned k = 2 * bin;
        const float xr = probe->spectrum[0][k], xi = probe->spectrum[0][k + 1];
        const float yr = probe->spectrum[1][k], yi = probe->spectrum[1][k + 1];
        const float rr = probe->spectrum[2][k], ri = probe->spectrum[2][k + 1];
        if (!isfinite(xr + xi + yr + yi + rr + ri))
            return NAN;
        DirectionBin_t *corr = &probe->stream.bins[bin - DIRECTION_FIRST_BIN];
        const float second_cross = corr->second_real * corr->second_real + corr->second_imag * corr->second_imag;
        const float coherence = second_cross / fmaxf(0.05f, corr->second_power * corr->ref_power);
        const float y_power = yr * yr + yi * yi;
        if (coherence > 0.45f) {
            const float scale = 1.0f / fmaxf(0.05f, second_cross);
            const float hr = (corr->first_real * corr->second_real + corr->first_imag * corr->second_imag) * scale;
            const float hi = (corr->first_imag * corr->second_real - corr->first_real * corr->second_imag) * scale;
            const float dr = 1.0f - hr;
            const float di = -hi;
            const float d_power = dr * dr + di * di;
            /* При малом различии каналов проекция внешнего сигнала ненадёжна. */
            if (d_power > 0.16f) {
                const float residual_real = xr - (hr * yr - hi * yi);
                const float residual_imag = xi - (hr * yi + hi * yr);
                const float inv_d = 1.0f / d_power;
                const float qr = (residual_real * dr + residual_imag * di) * inv_d;
                const float qi = (residual_imag * dr - residual_real * di) * inv_d;
                cross_sum += qr * yr + qi * yi;
                power_sum += y_power + 16.0f;
            }
        }

        /* Корреляции текущего кадра используют модель только на следующих шагах. */
        const float r_power = rr * rr + ri * ri;
        if (r_power >= 1.0f) {
            corr->first_real += alpha * (xr * rr + xi * ri - corr->first_real);
            corr->first_imag += alpha * (xi * rr - xr * ri - corr->first_imag);
            corr->second_real += alpha * (yr * rr + yi * ri - corr->second_real);
            corr->second_imag += alpha * (yi * rr - yr * ri - corr->second_imag);
            corr->second_power += alpha * (y_power - corr->second_power);
            corr->ref_power += alpha * (r_power - corr->ref_power);
        }
    }
    return cross_sum / fmaxf(1.0f, power_sum);
}

/* Для первых кадров медиана использует только фактически рассчитанные оценки. */
static float Median(float *values, unsigned count)
{
    for (unsigned i = 1; i < count; ++i) {
        float current = values[i];
        unsigned j = i;
        while (j > 0 && values[j - 1] > current) {
            values[j] = values[j - 1];
            --j;
        }
        values[j] = current;
    }
    return 0.5f * (values[(count - 1) / 2] + values[count / 2]);
}

static bool Evaluate(SpeechDirectionProbe_t *probe)
{
    DirectionStream_t *stream = &probe->stream;
    for (unsigned channel = 0; channel < DIRECTION_CHANNELS; ++channel) {
        for (unsigned i = 0; i < DIRECTION_WINDOW; ++i) {
            const unsigned index = (stream->next_sample + i) % DIRECTION_WINDOW;
            probe->spectrum[channel][i] = stream->window[channel][index] * probe->hann[i];
        }
        if (dl_rfft_f32_run(probe->fft, probe->spectrum[channel]) != ESP_OK) {
            stream->votes = 0;
            return false;
        }
    }

    const float alpha = stream->observed <= DIRECTION_LEARN ? 0.06f : 0.012f;
    /* Границы 375, 1000, 2000, 3800 Гц при шаге FFT 31,25 Гц. */
    float bands[DIRECTION_BANDS] = {
        BandScore(probe, DIRECTION_FIRST_BIN, 32, alpha),
        BandScore(probe, 32, 64, alpha),
        BandScore(probe, 64, DIRECTION_END_BIN, alpha),
    };
    for (unsigned i = 0; i < DIRECTION_BANDS; ++i) {
        if (!isfinite(bands[i])) {
            memset(stream->bins, 0, sizeof(stream->bins));
            stream->recent_count = stream->recent_next = stream->votes = 0;
            return false;
        }
    }
    stream->recent[stream->recent_next] = Median(bands, DIRECTION_BANDS);
    stream->recent_next = (stream->recent_next + 1) % DIRECTION_MEDIAN;
    if (stream->recent_count < DIRECTION_MEDIAN)
        ++stream->recent_count;
    float ordered[DIRECTION_MEDIAN];
    memcpy(ordered, stream->recent, stream->recent_count * sizeof(*ordered));
    bool hit = Median(ordered, stream->recent_count) >= 0.020f && stream->observed > DIRECTION_READY;
    stream->votes = ((stream->votes << 1) | hit) & ((1u << DIRECTION_VOTES) - 1u);
    return __builtin_popcount(stream->votes) >= 3;
}

bool SpeechDirectionProbe_Feed(SpeechDirectionProbe_t *probe,
    const int16_t mic_first[SPEECH_DIRECTION_PROBE_SAMPLES],
    const int16_t mic_second[SPEECH_DIRECTION_PROBE_SAMPLES],
    const int16_t reference[SPEECH_DIRECTION_PROBE_SAMPLES])
{
    if (!probe)
        return false;
    DirectionStream_t *stream = &probe->stream;
    bool detected = false;
    for (unsigned i = 0; i < SPEECH_DIRECTION_PROBE_SAMPLES; ++i) {
        int16_t samples[DIRECTION_CHANNELS] = {mic_first[i], mic_second[i], reference[i]};
        /* При разнице задержек сдвигается только более ранняя сторона. */
        if (stream->delay_length) {
            const unsigned first = stream->delay_mics ? 0 : 2;
            const unsigned end = stream->delay_mics ? 2 : DIRECTION_CHANNELS;
            for (unsigned channel = first; channel < end; ++channel) {
                int16_t *old = &stream->delay[channel][stream->delay_next];
                int16_t next = samples[channel];
                samples[channel] = *old;
                *old = next;
            }
            if (++stream->delay_next == stream->delay_length)
                stream->delay_next = 0;
        }

        for (unsigned channel = 0; channel < DIRECTION_CHANNELS; ++channel)
            stream->window[channel][stream->next_sample] = samples[channel];
        stream->next_sample = (stream->next_sample + 1) % DIRECTION_WINDOW;
        if (stream->observed <= DIRECTION_READY)
            ++stream->observed;
        if (--stream->until_fft == 0) {
            detected = Evaluate(probe);
            stream->until_fft = SPEECH_DIRECTION_PROBE_SAMPLES;
        }
    }
    return detected;
}
#endif
