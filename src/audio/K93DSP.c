/*
 * K93DSP.c
 * K93ApplianceKit - Pure C99 DSP primitives using Apple Accelerate/vDSP NEON
 * under __APPLE__ and portable C99 Cooley-Tukey FFT on Linux x86_64 host
 * builds with identical mathematical scaling and outputs within epsilon.
 */

#ifndef __APPLE__
#define _POSIX_C_SOURCE 200809L
#endif

#include "audio/K93DSP.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#ifdef __APPLE__
#include <Accelerate/Accelerate.h>
#endif

#ifndef K93_DSP_PI
#define K93_DSP_PI 3.14159265358979323846
#endif

#define K93_DSP_MAX_FFT_SIZE 65536u

struct K93DSPFFTPlan {
    size_t n;
    unsigned int log2n;
#ifdef __APPLE__
    FFTSetup vdsp_setup;
#else
    float *twiddle_cos;
    float *twiddle_sin;
#endif
};

static int k93_is_power_of_two(size_t n, unsigned int *out_log2) {
    unsigned int k = 0u;
    size_t v = n;
    if (n < 2u || n > K93_DSP_MAX_FFT_SIZE || (n & (n - 1u)) != 0u) {
        return 0;
    }
    while (v > 1u) {
        v >>= 1u;
        k++;
    }
    if (out_log2) {
        *out_log2 = k;
    }
    return 1;
}

K93DSPFFTPlan *k93_dsp_fft_create(size_t n) {
    K93DSPFFTPlan *plan;
    unsigned int log2n = 0u;

    if (!k93_is_power_of_two(n, &log2n)) {
        return NULL;
    }

    plan = (K93DSPFFTPlan *)calloc(1, sizeof(K93DSPFFTPlan));
    if (!plan) {
        return NULL;
    }
    plan->n = n;
    plan->log2n = log2n;

#ifdef __APPLE__
    plan->vdsp_setup = vDSP_create_fftsetup((vDSP_Length)log2n, kFFTRadix2);
    if (!plan->vdsp_setup) {
        free(plan);
        return NULL;
    }
#else
    {
        size_t half = n / 2u;
        size_t i;
        plan->twiddle_cos = (float *)malloc(half * sizeof(float));
        plan->twiddle_sin = (float *)malloc(half * sizeof(float));
        if (!plan->twiddle_cos || !plan->twiddle_sin) {
            free(plan->twiddle_cos);
            free(plan->twiddle_sin);
            free(plan);
            return NULL;
        }
        for (i = 0u; i < half; ++i) {
            double angle = -2.0 * K93_DSP_PI * (double)i / (double)n;
            plan->twiddle_cos[i] = (float)cos(angle);
            plan->twiddle_sin[i] = (float)sin(angle);
        }
    }
#endif

    return plan;
}

void k93_dsp_fft_destroy(K93DSPFFTPlan *plan) {
    if (!plan) {
        return;
    }
#ifdef __APPLE__
    if (plan->vdsp_setup) {
        vDSP_destroy_fftsetup(plan->vdsp_setup);
    }
#else
    free(plan->twiddle_cos);
    free(plan->twiddle_sin);
#endif
    free(plan);
}

size_t k93_dsp_fft_size(const K93DSPFFTPlan *plan) {
    return plan ? plan->n : 0u;
}

int k93_dsp_fft_forward(K93DSPFFTPlan *plan,
                        const float *in_real,
                        const float *in_imag,
                        float *out_real,
                        float *out_imag) {
    size_t n;

    if (!plan || !in_real || !out_real || !out_imag) {
        return -1;
    }
    n = plan->n;

    if (out_real != in_real) {
        memcpy(out_real, in_real, n * sizeof(float));
    }
    if (in_imag != NULL) {
        if (out_imag != in_imag) {
            memcpy(out_imag, in_imag, n * sizeof(float));
        }
    } else {
        memset(out_imag, 0, n * sizeof(float));
    }

#ifdef __APPLE__
    {
        DSPSplitComplex split;
        split.realp = out_real;
        split.imagp = out_imag;
        vDSP_fft_zip(plan->vdsp_setup,
                     &split,
                     1,
                     (vDSP_Length)plan->log2n,
                     kFFTDirection_Forward);
    }
#else
    /* Iterative radix-2 Cooley-Tukey DIT FFT (identical unscaled forward DFT) */
    {
        size_t i;
        size_t j = 0u;
        size_t len;

        /* Bit-reversal permutation */
        for (i = 1u; i < n; ++i) {
            size_t bit = n >> 1u;
            for (; (j & bit) != 0u; bit >>= 1u) {
                j ^= bit;
            }
            j ^= bit;
            if (i < j) {
                float tr = out_real[i];
                float ti = out_imag[i];
                out_real[i] = out_real[j];
                out_imag[i] = out_imag[j];
                out_real[j] = tr;
                out_imag[j] = ti;
            }
        }

        /* Butterfly stages */
        for (len = 2u; len <= n; len <<= 1u) {
            size_t half = len >> 1u;
            size_t step = n / len;
            for (i = 0u; i < n; i += len) {
                size_t k;
                for (k = 0u; k < half; ++k) {
                    size_t tw_idx = k * step;
                    float wr = plan->twiddle_cos[tw_idx];
                    float wi = plan->twiddle_sin[tw_idx];
                    size_t u = i + k;
                    size_t v = u + half;
                    float vr = out_real[v];
                    float vi = out_imag[v];
                    float tr = vr * wr - vi * wi;
                    float ti = vr * wi + vi * wr;
                    float ur = out_real[u];
                    float ui = out_imag[u];
                    out_real[u] = ur + tr;
                    out_imag[u] = ui + ti;
                    out_real[v] = ur - tr;
                    out_imag[v] = ui - ti;
                }
            }
        }
    }
#endif

    return 0;
}

int k93_dsp_fft_forward_oneshot(size_t n,
                                const float *in_real,
                                const float *in_imag,
                                float *out_real,
                                float *out_imag) {
    K93DSPFFTPlan *plan = k93_dsp_fft_create(n);
    int rc;
    if (!plan) {
        return -1;
    }
    rc = k93_dsp_fft_forward(plan, in_real, in_imag, out_real, out_imag);
    k93_dsp_fft_destroy(plan);
    return rc;
}

void k93_dsp_hann_fill(float *window, size_t n) {
    size_t i;
    if (!window || n == 0u) {
        return;
    }
    if (n == 1u) {
        window[0] = 1.0f;
        return;
    }
#ifdef __APPLE__
    vDSP_hann_window(window, (vDSP_Length)n, 0);
#else
    for (i = 0u; i < n; ++i) {
        double angle = 2.0 * K93_DSP_PI * (double)i / (double)n;
        window[i] = (float)(0.5 * (1.0 - cos(angle)));
    }
#endif
    (void)i;
}

void k93_dsp_hann_window(float *samples, size_t n) {
    size_t i;
    if (!samples || n == 0u) {
        return;
    }
    if (n == 1u) {
        return;
    }
#ifdef __APPLE__
    if (n <= 4096u) {
        float win_stack[4096];
        vDSP_hann_window(win_stack, (vDSP_Length)n, 0);
        vDSP_vmul(samples, 1, win_stack, 1, samples, 1, (vDSP_Length)n);
        return;
    } else if (n <= SIZE_MAX / sizeof(float)) {
        float *win = (float *)malloc(n * sizeof(float));
        if (win) {
            vDSP_hann_window(win, (vDSP_Length)n, 0);
            vDSP_vmul(samples, 1, win, 1, samples, 1, (vDSP_Length)n);
            free(win);
            return;
        }
    }
#endif
    for (i = 0u; i < n; ++i) {
        double angle = 2.0 * K93_DSP_PI * (double)i / (double)n;
        samples[i] *= (float)(0.5 * (1.0 - cos(angle)));
    }
}

void k93_dsp_power_spectrum_db(const float *fft_real,
                               const float *fft_imag,
                               size_t n,
                               float *out_db,
                               size_t out_bins,
                               float floor_db) {
    size_t k;
    float inv_n;

    if (!fft_real || !fft_imag || !out_db || n == 0u || out_bins == 0u) {
        return;
    }
    if (out_bins > n) {
        out_bins = n;
    }
    inv_n = 1.0f / (float)n;

#ifdef __APPLE__
    {
        DSPSplitComplex split;
        split.realp = (float *)fft_real;
        split.imagp = (float *)fft_imag;
        vDSP_zvabs(&split, 1, out_db, 1, (vDSP_Length)out_bins);
        for (k = 0u; k < out_bins; ++k) {
            float mag = out_db[k] * inv_n;
            float db = (mag > 1.0e-12f) ? (20.0f * log10f(mag)) : floor_db;
            out_db[k] = (db < floor_db) ? floor_db : db;
        }
    }
#else
    for (k = 0u; k < out_bins; ++k) {
        float re = fft_real[k];
        float im = fft_imag[k];
        float mag = sqrtf(re * re + im * im) * inv_n;
        float db = (mag > 1.0e-12f) ? (20.0f * log10f(mag)) : floor_db;
        out_db[k] = (db < floor_db) ? floor_db : db;
    }
#endif
}

size_t k93_dsp_resample_linear(const float *in,
                               size_t in_frames,
                               double in_rate,
                               float *out,
                               size_t out_cap_frames,
                               double out_rate,
                               int channels) {
    size_t out_frames;
    double step;
    size_t f;
    int c;

    if (!in || !out || in_frames == 0u || out_cap_frames == 0u ||
        !isfinite(in_rate) || !isfinite(out_rate) ||
        in_rate <= 0.0 || out_rate <= 0.0 || channels <= 0) {
        return 0u;
    }
    if (in_frames > SIZE_MAX / (size_t)channels ||
        out_cap_frames > SIZE_MAX / (size_t)channels) {
        return 0u;
    }

    {
        double expected = ((double)in_frames * out_rate) / in_rate;
        if (!isfinite(expected)) {
            return 0u;
        }
        if (expected < 1.0) {
            out_frames = 1u;
        } else if (expected >= (double)out_cap_frames) {
            out_frames = out_cap_frames;
        } else {
            out_frames = (size_t)expected;
        }
    }

    step = in_rate / out_rate;
    if (!isfinite(step) || step < 0.0) {
        return 0u;
    }
    for (f = 0u; f < out_frames; ++f) {
        double src_pos = (double)f * step;
        size_t idx0;
        size_t idx1;
        float frac;

        if (!isfinite(src_pos) || src_pos < 0.0) {
            idx0 = 0u;
            idx1 = 0u;
            frac = 0.0f;
        } else if (src_pos >= (double)(in_frames - 1u)) {
            idx0 = in_frames - 1u;
            idx1 = idx0;
            frac = 0.0f;
        } else {
            idx0 = (size_t)src_pos;
            idx1 = idx0 + 1u;
            frac = (float)(src_pos - (double)idx0);
        }

        for (c = 0; c < channels; ++c) {
            float s0 = in[idx0 * (size_t)channels + (size_t)c];
            float s1 = in[idx1 * (size_t)channels + (size_t)c];
            out[f * (size_t)channels + (size_t)c] = s0 + (s1 - s0) * frac;
        }
    }

    return out_frames;
}

void k93_dsp_iq_u8_to_float(const uint8_t *iq_u8,
                            size_t pairs,
                            float *out_i,
                            float *out_q) {
    size_t k;
    const float inv = 1.0f / 127.5f;
    if (!iq_u8 || !out_i || !out_q) {
        return;
    }
    for (k = 0u; k < pairs; ++k) {
        out_i[k] = ((float)iq_u8[2u * k]      - 127.5f) * inv;
        out_q[k] = ((float)iq_u8[2u * k + 1u] - 127.5f) * inv;
    }
}

void k93_dsp_iq_s16_to_float(const int16_t *iq_s16,
                             size_t pairs,
                             float *out_i,
                             float *out_q) {
    size_t k;
    const float inv = 1.0f / 32768.0f;
    if (!iq_s16 || !out_i || !out_q) {
        return;
    }
    for (k = 0u; k < pairs; ++k) {
        out_i[k] = (float)iq_s16[2u * k]      * inv;
        out_q[k] = (float)iq_s16[2u * k + 1u] * inv;
    }
}

void k93_dsp_pcm_s16_to_float(const int16_t *in_s16,
                              size_t sample_count,
                              float *out_f) {
    size_t i;
    const float inv = 1.0f / 32768.0f;
    if (!in_s16 || !out_f || sample_count == 0u) {
        return;
    }
#ifdef __APPLE__
    vDSP_vflt16(in_s16, 1, out_f, 1, (vDSP_Length)sample_count);
    vDSP_vsmul(out_f, 1, &inv, out_f, 1, (vDSP_Length)sample_count);
    (void)i;
#else
    for (i = 0u; i < sample_count; ++i) {
        out_f[i] = (float)in_s16[i] * inv;
    }
#endif
}

void k93_dsp_pcm_float_to_s16(const float *in_f,
                              size_t sample_count,
                              int16_t *out_s16) {
    size_t i;
    if (!in_f || !out_s16 || sample_count == 0u) {
        return;
    }
    for (i = 0u; i < sample_count; ++i) {
        float v = in_f[i];
        if (isnan(v)) v = 0.0f;
        if (v > 1.0f) v = 1.0f;
        if (v < -1.0f) v = -1.0f;
        {
            float scaled = v * 32767.0f;
            int32_t rounded = (scaled >= 0.0f) ? (int32_t)(scaled + 0.5f)
                                               : (int32_t)(scaled - 0.5f);
            if (rounded > 32767) rounded = 32767;
            if (rounded < -32768) rounded = -32768;
            out_s16[i] = (int16_t)rounded;
        }
    }
}
