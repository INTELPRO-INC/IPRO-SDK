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
 * @file asr_fbank.h
 * @brief Log-mel features for the wake-word and acoustic models, frame by frame.
 *
 * 16 kHz, 25 ms Hann window, 10 ms hop, 512-point FFT, 40 HTK-mel bands
 * 20-7600 Hz, pre-emphasis 0.97, natural log of the band power, then the same
 * one-byte rounding the training features had (U8_MIN -16, step 0.1). Portable
 * C (float), no allocation.
 */
#ifndef ASR_FBANK_H
#define ASR_FBANK_H

#include <stdint.h>

#define ASR_RATE      16000
#define ASR_WIN       400
#define ASR_HOP       160
#define ASR_NFFT      512
#define ASR_MELS      40
#define ASR_U8_MIN    (-16.0f)
#define ASR_U8_STEP   0.1f

typedef struct {
    float   prev;                   /* last input sample, for the pre-emphasis */
    int     started;
    float   ring[ASR_WIN];          /* pre-emphasised samples of the frame being filled */
    int     fill;                   /* samples in ring */
} asr_fbank_t;

/* Build the window, FFT and mel tables (once) and reset the stream. */
void asr_fbank_init(asr_fbank_t *f);

/* Feed 16 kHz samples (float, full scale 1.0). Each completed frame's 40 bytes
 * (fbank.to_u8 of the log-mel) go to out[n * ASR_MELS]; returns the frames
 * written, at most max_frames. */
int asr_fbank_push(asr_fbank_t *f, const float *x, int n, uint8_t *out, int max_frames);

/* fbank.from_u8 */
static inline float asr_fbank_value(uint8_t b)
{
    return (float)b * ASR_U8_STEP + ASR_U8_MIN;
}

#endif /* ASR_FBANK_H */
