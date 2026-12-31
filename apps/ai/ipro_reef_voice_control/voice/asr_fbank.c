/*
 * Copyright (c) 2026 IntelPro Technology Co., Ltd.
 * All rights reserved.
 *
 * This software and associated documentation files (the "Software") are
 * proprietary and confidential to IntelPro Technology Co., Ltd..
 *
 * Access to and use of this Software is limited exclusively to authorized 
 * customers and partners of IntelPro Technology Co., Ltd. who have entered into a 
 * valid license or non-disclosure agreement.
 *
 * Unauthorized copying, modification, distribution, or reverse engineering 
 * of this Software, via any medium, is strictly prohibited without 
 * prior written permission from IntelPro Technology Co., Ltd..
 *
 * SPDX-License-Identifier: Proprietary
 */

/**
 * @file asr_fbank.c
 * @brief Log-mel features as the models were trained on, one 10 ms frame at a time. See asr_fbank.h.
 *
 * The mel filters are built as fbank.mel_filterbank() builds them (edges in
 * double, weights clipped at 0) and kept sparse: each band's first bin and its
 * weights. The FFT is an in-place radix-2 of the 512-point real frame as a
 * complex array.
 */

#include <math.h>
#include <string.h>

#include "asr_fbank.h"

#define PREEMPH   0.97f
#define F_MIN     20.0
#define F_MAX     7600.0
#define N_BINS    (ASR_NFFT / 2 + 1)
#define MAX_BAND  64                     /* bins in the widest band (about 40 at 7.6 kHz) */

static float s_win[ASR_WIN];
static float s_cos[ASR_NFFT / 2], s_sin[ASR_NFFT / 2];
static uint16_t s_rev[ASR_NFFT];
static uint16_t s_band_lo[ASR_MELS], s_band_n[ASR_MELS];
static float s_band_w[ASR_MELS][MAX_BAND];
static int s_ready;

static double hz_to_mel(double f)
{
    return 2595.0 * log10(1.0 + f / 700.0);
}

static double mel_to_hz(double m)
{
    return 700.0 * (pow(10.0, m / 2595.0) - 1.0);
}

static void tables(void)
{
    const double pi = 3.14159265358979323846;
    for (int i = 0; i < ASR_WIN; i++) {         /* np.hanning(WIN + 1)[:-1] */
        s_win[i] = (float)(0.5 - 0.5 * cos(2.0 * pi * i / ASR_WIN));
    }
    for (int i = 0; i < ASR_NFFT / 2; i++) {
        s_cos[i] = (float)cos(2.0 * pi * i / ASR_NFFT);
        s_sin[i] = (float)-sin(2.0 * pi * i / ASR_NFFT);
    }
    for (int i = 0, bits = 9; i < ASR_NFFT; i++) {
        int r = 0;
        for (int b = 0; b < bits; b++) {
            r |= ((i >> b) & 1) << (bits - 1 - b);
        }
        s_rev[i] = (uint16_t)r;
    }
    double edge[ASR_MELS + 2];
    const double lo = hz_to_mel(F_MIN), hi = hz_to_mel(F_MAX);
    for (int i = 0; i < ASR_MELS + 2; i++) {    /* np.linspace */
        edge[i] = mel_to_hz(lo + (hi - lo) * i / (ASR_MELS + 1));
    }
    for (int m = 0; m < ASR_MELS; m++) {
        int first = -1, n = 0;
        for (int k = 0; k < N_BINS; k++) {
            const double fk = (double)k * ASR_RATE / ASR_NFFT;
            const double w = fmin((fk - edge[m]) / (edge[m + 1] - edge[m]),
                                  (edge[m + 2] - fk) / (edge[m + 2] - edge[m + 1]));
            if (w > 0.0) {
                if (first < 0) {
                    first = k;
                }
                if (n < MAX_BAND) {
                    s_band_w[m][n++] = (float)w;
                }
            } else if (first >= 0) {
                break;
            }
        }
        s_band_lo[m] = (uint16_t)(first < 0 ? 0 : first);
        s_band_n[m] = (uint16_t)n;
    }
    s_ready = 1;
}

void asr_fbank_init(asr_fbank_t *f)
{
    if (!s_ready) {
        tables();
    }
    memset(f, 0, sizeof *f);
}

/* In-place complex FFT of re/im, ASR_NFFT points. */
static void fft(float *re, float *im)
{
    for (int i = 0; i < ASR_NFFT; i++) {
        const int j = s_rev[i];
        if (j > i) {
            float t = re[i];
            re[i] = re[j];
            re[j] = t;
            t = im[i];
            im[i] = im[j];
            im[j] = t;
        }
    }
    for (int len = 2; len <= ASR_NFFT; len <<= 1) {
        const int half = len >> 1, step = ASR_NFFT / len;
        for (int s = 0; s < ASR_NFFT; s += len) {
            for (int k = 0; k < half; k++) {
                const float wr = s_cos[k * step], wi = s_sin[k * step];
                const int a = s + k, b = a + half;
                const float tr = re[b] * wr - im[b] * wi, ti = re[b] * wi + im[b] * wr;
                re[b] = re[a] - tr;
                im[b] = im[a] - ti;
                re[a] += tr;
                im[a] += ti;
            }
        }
    }
}

static void frame(const float *ring, uint8_t *out)
{
    static float re[ASR_NFFT], im[ASR_NFFT];
    float power[N_BINS];
    for (int i = 0; i < ASR_NFFT; i++) {
        re[i] = i < ASR_WIN ? ring[i] * s_win[i] : 0.0f;
        im[i] = 0.0f;
    }
    fft(re, im);
    for (int k = 0; k < N_BINS; k++) {
        power[k] = re[k] * re[k] + im[k] * im[k];
    }
    for (int m = 0; m < ASR_MELS; m++) {
        float e = 0.0f;
        for (int i = 0; i < s_band_n[m]; i++) {
            e += power[s_band_lo[m] + i] * s_band_w[m][i];
        }
        const float lg = logf(e > 1e-10f ? e : 1e-10f);
        const float q = rintf((lg - ASR_U8_MIN) / ASR_U8_STEP);
        out[m] = (uint8_t)(q < 0.0f ? 0.0f : q > 255.0f ? 255.0f : q);
    }
}

int asr_fbank_push(asr_fbank_t *f, const float *x, int n, uint8_t *out, int max_frames)
{
    int frames = 0;
    for (int i = 0; i < n; i++) {
        const float y = f->started ? x[i] - PREEMPH * f->prev : x[i];   /* np.append(x[0], x[1:] - a x[:-1]) */
        f->prev = x[i];
        f->started = 1;
        f->ring[f->fill++] = y;
        if (f->fill == ASR_WIN) {
            if (frames < max_frames) {
                frame(f->ring, out + (size_t)frames * ASR_MELS);
                frames++;
            }
            memmove(f->ring, f->ring + ASR_HOP, (ASR_WIN - ASR_HOP) * sizeof(float));
            f->fill = ASR_WIN - ASR_HOP;
        }
    }
    return frames;
}
