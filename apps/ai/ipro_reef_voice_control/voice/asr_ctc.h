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
 * @file asr_ctc.h
 * @brief CTC prefix beam search with a syllable n-gram language model.
 *
 * The language model is the "SLM1" blob of the training kit (commands_lm.slz, unpacked): the
 * counts of an interpolated absolute-discount n-gram, from which logp() is
 * computed. Portable C (float), no allocation beyond the caller's context.
 */
#ifndef ASR_CTC_H
#define ASR_CTC_H

#include <stddef.h>
#include <stdint.h>

#define ASR_MAX_SYL     48      /* syllables in one hypothesis */
#define ASR_BEAM_MAX    16
#define ASR_TOP_MAX     16

typedef struct {
    const uint8_t *blob;
    uint16_t       vocab;       /* syllables; EOS = vocab, BOS = vocab + 1 */
    uint16_t       order;
    float          discount;
    const uint8_t *ctx[3];      /* per order n: sorted contexts, 16 bytes each */
    uint32_t       n_ctx[3];
    const uint8_t *ent;         /* (u16 word, u16 pad, u32 count) entries */
    uint32_t       n_ent;
} asr_lm_t;

/* 0 = the blob is an SLM1 model of `classes - 1` syllables. */
int asr_lm_open(asr_lm_t *lm, const void *blob, size_t len);

/* ln P(w | the last order-1 syllables of hist[0..n)), w a syllable id or EOS. */
float asr_lm_logp(const asr_lm_t *lm, const uint16_t *hist, int n, uint16_t w);

typedef struct {
    int   width, top;           /* beam width, symbols tried per step */
    float alpha, beta;          /* LM weight, bonus per syllable */
    float prune;                /* > 0: try only symbols within prune (ln) of the step's best */
} asr_beam_cfg_t;

/* Best syllable sequence for log_probs [steps][classes] (column 0 = blank, column
 * 1 + s = syllable s). lm may be NULL (alpha unused). Returns the syllables written
 * to out (at most max_out), or -1. */
int asr_beam(const float *log_probs, int steps, int classes, const asr_lm_t *lm,
             const asr_beam_cfg_t *cfg, uint16_t *out, int max_out);

#endif /* ASR_CTC_H */
