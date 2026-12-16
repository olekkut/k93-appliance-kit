/*
 * K93DSP.h
 * K93ApplianceKit - Pure C99 DSP primitives (Radix-2 FFT, Hann window,
 * dBFS power spectrum, linear resampler, 8/16-bit I/Q converters).
 * Uses Apple Accelerate/vDSP NEON under __APPLE__ and portable C99
 * Cooley-Tukey FFT on Linux x86_64 host builds with matching scaling.
 */

#ifndef K93_DSP_H
#define K93_DSP_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct K93DSPFFTPlan K93DSPFFTPlan;

/*
 * Creates a reusable Radix-2 FFT plan for length n (must be power of 2,
 * 2 <= n <= 65536). Returns NULL on invalid n or OOM.
 */
K93DSPFFTPlan *k93_dsp_fft_create(size_t n);
void           k93_dsp_fft_destroy(K93DSPFFTPlan *plan);
size_t         k93_dsp_fft_size(const K93DSPFFTPlan *plan);

/*
 * Computes forward complex DFT of length n:
 *   X[k] = sum_{m=0}^{n-1} x[m] * exp(-j * 2*pi * k * m / n)
 * in_imag may be NULL for real-valued inputs.
 * out_real and out_imag may alias in_real / in_imag (in-place supported).
 * Returns 0 on success, -1 on invalid arguments.
 */
int k93_dsp_fft_forward(K93DSPFFTPlan *plan,
                        const float *in_real,
                        const float *in_imag,
                        float *out_real,
                        float *out_imag);

/* Convenience one-shot forward FFT (allocates and frees temporary plan). */
int k93_dsp_fft_forward_oneshot(size_t n,
                                const float *in_real,
                                const float *in_imag,
                                float *out_real,
                                float *out_imag);

/* Applies a periodic/symmetric Hann window in-place to samples[0..n-1]. */
void k93_dsp_hann_window(float *samples, size_t n);

/* Fills window[0..n-1] with Hann window coefficients in [0.0, 1.0]. */
void k93_dsp_hann_fill(float *window, size_t n);

/*
 * Computes dBFS magnitude spectrum from complex FFT bins:
 *   out_db[k] = max(floor_db, 20 * log10(sqrt(re[k]^2 + im[k]^2) / (float)n))
 * out_bins <= n (typically n/2 + 1 for real signals, or n for complex I/Q).
 */
void k93_dsp_power_spectrum_db(const float *fft_real,
                               const float *fft_imag,
                               size_t n,
                               float *out_db,
                               size_t out_bins,
                               float floor_db);

/*
 * Linear interleaved PCM resampler.
 * channels >= 1 (1 = mono, 2 = stereo).
 * Returns number of output frames written (<= out_cap_frames).
 */
size_t k93_dsp_resample_linear(const float *in,
                               size_t in_frames,
                               double in_rate,
                               float *out,
                               size_t out_cap_frames,
                               double out_rate,
                               int channels);

/*
 * Converts interleaved 8-bit unsigned I/Q pairs (e.g. RTL-SDR [I0,Q0,I1,Q1...])
 * to normalized float in [-1.0, +1.0]: (sample - 127.5f) / 127.5f.
 */
void k93_dsp_iq_u8_to_float(const uint8_t *iq_u8,
                            size_t pairs,
                            float *out_i,
                            float *out_q);

/*
 * Converts interleaved 16-bit signed I/Q pairs to normalized float in [-1.0, +1.0):
 * sample / 32768.0f.
 */
void k93_dsp_iq_s16_to_float(const int16_t *iq_s16,
                             size_t pairs,
                             float *out_i,
                             float *out_q);

/* PCM int16 <-> float conversion helpers */
void k93_dsp_pcm_s16_to_float(const int16_t *in_s16,
                              size_t sample_count,
                              float *out_f);
void k93_dsp_pcm_float_to_s16(const float *in_f,
                              size_t sample_count,
                              int16_t *out_s16);

#ifdef __cplusplus
}
#endif

#endif /* K93_DSP_H */
