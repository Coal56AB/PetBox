// Streaming log-mel frontend - C port of phoneme_engine/features.py.
// Frame t is centered at sample t*HOP (torchaudio center=True), so the
// stream carries WIN/2 = 200 samples (12.5 ms) of lookahead latency.
#include "pww_frontend.h"

#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#ifdef ESP_PLATFORM
#include "esp_heap_caps.h"
#endif

#include "frontend_data.h"

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

// ---- 512-point iterative radix-2 complex FFT (input real) -------------
#define NFFT PWW_FE_NFFT

static float *fft_re, *fft_im;
static float *tw_cos, *tw_sin;

static void fft_init(void) {
    for (int i = 0; i < NFFT / 2; i++) {
        tw_cos[i] = cosf(-2.0f * (float)M_PI * i / NFFT);
        tw_sin[i] = sinf(-2.0f * (float)M_PI * i / NFFT);
    }
}

static void fft512(void) {
    // bit-reversal permutation
    for (int i = 1, j = 0; i < NFFT; i++) {
        int bit = NFFT >> 1;
        for (; j & bit; bit >>= 1) j ^= bit;
        j ^= bit;
        if (i < j) {
            float tr = fft_re[i]; fft_re[i] = fft_re[j]; fft_re[j] = tr;
            float ti = fft_im[i]; fft_im[i] = fft_im[j]; fft_im[j] = ti;
        }
    }
    for (int len = 2; len <= NFFT; len <<= 1) {
        int half = len >> 1, step = NFFT / len;
        for (int i = 0; i < NFFT; i += len) {
            for (int k = 0; k < half; k++) {
                float wr = tw_cos[k * step], wi = tw_sin[k * step];
                int a = i + k, b = i + k + half;
                float xr = fft_re[b] * wr - fft_im[b] * wi;
                float xi = fft_re[b] * wi + fft_im[b] * wr;
                fft_re[b] = fft_re[a] - xr;
                fft_im[b] = fft_im[a] - xi;
                fft_re[a] += xr;
                fft_im[a] += xi;
            }
        }
    }
}

// ---- streaming state ---------------------------------------------------
// ring of raw samples; enough for one centered window plus slack
#define SBUF (PWW_FE_WIN + 4 * PWW_FE_HOP)

struct pww_frontend {
    float samples[SBUF];
    int n_samples;        // total pushed
    int64_t next_frame;   // next frame index to emit
    float ema[PWW_FE_NMELS];
    int ema_init;
};

typedef struct {
    struct pww_frontend frontend;
    struct pww_frontend start;
    uint8_t first_band[PWW_FE_NFREQS], end_band[PWW_FE_NFREQS];
    float re[NFFT], im[NFFT], cosines[NFFT / 2], sines[NFFT / 2];
} pww_workspace_t;

static pww_workspace_t *workspace;

bool pww_frontend_init(void) {
    if (workspace) return true;
#ifdef ESP_PLATFORM
    workspace = heap_caps_calloc(1, sizeof(*workspace), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
#else
    workspace = calloc(1, sizeof(*workspace));
#endif
    if (!workspace) return false;
    fft_re = workspace->re;
    fft_im = workspace->im;
    tw_cos = workspace->cosines;
    tw_sin = workspace->sines;
    fft_init();
    for (unsigned bin = 0; bin < PWW_FE_NFREQS; ++bin) {
        workspace->first_band[bin] = PWW_FE_NMELS;
        for (unsigned band = 0; band < PWW_FE_NMELS; ++band) {
            if (PWW_FE_MELFB[(size_t)band * PWW_FE_NFREQS + bin] != 0.f) {
                if (workspace->first_band[bin] == PWW_FE_NMELS)
                    workspace->first_band[bin] = band;
                workspace->end_band[bin] = band + 1;
            }
        }
    }
    return true;
}

void pww_frontend_reset(void) {
    workspace->frontend = workspace->start;
}

void pww_frontend_save_start(void) {
    workspace->start = workspace->frontend;
}

// Push samples; calls emit(mel_frame) for every completed 10 ms frame.
void pww_frontend_push(const float *x, int n,
                       void (*emit)(const float *mel, void *user),
                       void *user) {
    struct pww_frontend *fe = &workspace->frontend;
    for (int i = 0; i < n; i++) {
        fe->samples[fe->n_samples % SBUF] = x[i];
        fe->n_samples++;
        // frame f is ready when its centered window [f*HOP-200, f*HOP+200)
        // is fully available
        long long center = fe->next_frame * PWW_FE_HOP;
        while (center + PWW_FE_WIN / 2 <= fe->n_samples) {
            float mel[PWW_FE_NMELS];
            long long start = center - PWW_FE_WIN / 2;
            memset(fft_re, 0, sizeof(workspace->re));
            memset(fft_im, 0, sizeof(workspace->im));
            int off = (NFFT - PWW_FE_WIN) / 2;   // window centered in FFT
            for (int w = 0; w < PWW_FE_WIN; w++) {
                long long s = start + w;
                // reflect padding at the stream start (center=True)
                if (s < 0) s = -s;
                float v = (s < fe->n_samples)
                              ? fe->samples[s % SBUF] : 0.f;
                fft_re[off + w] = v * PWW_FE_HANN[w];
            }
            fft512();
            for (int m = 0; m < PWW_FE_NMELS; m++) mel[m] = 0.f;
            for (int b = 0; b < PWW_FE_NFREQS; b++) {
                float p = fft_re[b] * fft_re[b] + fft_im[b] * fft_im[b];
                const float *fbrow = PWW_FE_MELFB + b;
                for (unsigned m = workspace->first_band[b]; m < workspace->end_band[b]; ++m)
                    mel[m] += p * fbrow[(size_t)m * PWW_FE_NFREQS];
            }
            for (int m = 0; m < PWW_FE_NMELS; m++) {
                float lm = logf(mel[m] + 1e-6f);
                // causal EMA mean subtraction (features.py lfilter)
                float e = fe->ema_init
                              ? (1.f - PWW_FE_EMA_ALPHA) * fe->ema[m]
                                    + PWW_FE_EMA_ALPHA * lm
                              : PWW_FE_EMA_ALPHA * lm;
                fe->ema[m] = e;
                mel[m] = lm - e;
            }
            fe->ema_init = 1;
            emit(mel, user);
            fe->next_frame++;
            center = fe->next_frame * PWW_FE_HOP;
        }
    }
}
