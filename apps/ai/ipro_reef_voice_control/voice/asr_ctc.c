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
 * @file asr_ctc.c
 * @brief CTC prefix beam search + syllable n-gram. See asr_ctc.h.
 *
 * SLM1 blob, little endian:
 *   0   "SLM1", u16 order, u16 vocab, f32 discount, u32 n_ctx[3], u32 n_ent
 *   32  per order n = 0..order-1: n_ctx[n] contexts of 16 bytes, sorted by key:
 *         u32 key (the n context ids, 10 bits each, oldest first), u32 total,
 *         u32 first entry, u32 entries
 *   ..  entries, 8 bytes, sorted by word within a context: u16 word, u16 0, u32 count
 */

#include <math.h>
#include <string.h>

#include "asr_ctc.h"

#define NEG      (-1e30f)
#define HDR      32u
#define CTX_SZ   16u
#define ENT_SZ   8u

static uint32_t rd32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static uint16_t rd16(const uint8_t *p)
{
    return (uint16_t)(p[0] | p[1] << 8);
}

int asr_lm_open(asr_lm_t *lm, const void *blob, size_t len)
{
    const uint8_t *b = blob;
    if (len < HDR || memcmp(b, "SLM1", 4) != 0) {
        return -1;
    }
    lm->blob = b;
    lm->order = rd16(b + 4);
    lm->vocab = rd16(b + 6);
    uint32_t d = rd32(b + 8);
    memcpy(&lm->discount, &d, sizeof d);
    if (lm->order < 1 || lm->order > 3) {
        return -1;
    }
    size_t at = HDR;
    for (int n = 0; n < 3; n++) {
        lm->n_ctx[n] = rd32(b + 12 + 4 * n);
        lm->ctx[n] = b + at;
        at += (size_t)lm->n_ctx[n] * CTX_SZ;
    }
    lm->n_ent = rd32(b + 24);
    lm->ent = b + at;
    return at + (size_t)lm->n_ent * ENT_SZ <= len ? 0 : -1;
}

static const uint8_t *find_ctx(const asr_lm_t *lm, int n, uint32_t key)
{
    uint32_t lo = 0, hi = lm->n_ctx[n];
    while (lo < hi) {
        const uint32_t mid = (lo + hi) / 2;
        const uint32_t k = rd32(lm->ctx[n] + (size_t)mid * CTX_SZ);
        if (k == key) {
            return lm->ctx[n] + (size_t)mid * CTX_SZ;
        }
        if (k < key) {
            lo = mid + 1;
        } else {
            hi = mid;
        }
    }
    return NULL;
}

static uint32_t count_of(const asr_lm_t *lm, const uint8_t *c, uint16_t w)
{
    uint32_t lo = rd32(c + 8), hi = lo + rd32(c + 12);
    while (lo < hi) {
        const uint32_t mid = (lo + hi) / 2;
        const uint16_t x = rd16(lm->ent + (size_t)mid * ENT_SZ);
        if (x == w) {
            return rd32(lm->ent + (size_t)mid * ENT_SZ + 4);
        }
        if (x < w) {
            lo = mid + 1;
        } else {
            hi = mid;
        }
    }
    return 0;
}

/* SylLm._p(ctx, w) for ctx = c[0..n) */
static float prob(const asr_lm_t *lm, const uint16_t *c, int n, uint16_t w)
{
    const float lower = n ? prob(lm, c + 1, n - 1, w) : 1.0f / (float)(lm->vocab + 1u);
    uint32_t key = 0;
    for (int i = 0; i < n; i++) {
        key = key << 10 | c[i];
    }
    const uint8_t *ctx = find_ctx(lm, n, key);
    if (!ctx) {
        return lower;
    }
    const float tot = (float)rd32(ctx + 4), d = lm->discount;
    const float cnt = (float)count_of(lm, ctx, w);
    return fmaxf(cnt - d, 0.0f) / tot + d * (float)rd32(ctx + 12) / tot * lower;
}

float asr_lm_logp(const asr_lm_t *lm, const uint16_t *hist, int n, uint16_t w)
{
    const int k = lm->order - 1;
    uint16_t c[2];
    for (int i = 0; i < k; i++) {               /* the last k, BOS-padded in front */
        const int j = n - k + i;
        c[i] = j >= 0 ? hist[j] : (uint16_t)(lm->vocab + 1u);
    }
    return logf(prob(lm, c, k, w));
}

/* ------------------------------------------------------------------ beam */

typedef struct {
    float    pb, pnb, extra;
    uint32_t hash;
    uint16_t len;
    uint16_t syl[ASR_MAX_SYL];
} hyp_t;

static float lae(float a, float b)
{
    if (a < b) {
        const float t = a;
        a = b;
        b = t;
    }
    return b <= NEG ? a : a + log1pf(expf(b - a));
}

static uint32_t hash_of(const uint16_t *s, int n)
{
    uint32_t h = 2166136261u;
    for (int i = 0; i < n; i++) {
        h = (h ^ s[i]) * 16777619u;
    }
    return h;
}

/* Merge (prefix, pb, pnb, extra) into next[0..*n) as SylLm's beam does. */
static void add(hyp_t *next, int *n, int cap, const uint16_t *syl, int len, uint32_t hash, float pb, float pnb,
                float extra)
{
    for (int i = 0; i < *n; i++) {
        hyp_t *h = &next[i];
        if (h->hash == hash && h->len == len && memcmp(h->syl, syl, (size_t)len * sizeof *syl) == 0) {
            h->pb = lae(h->pb, pb);
            h->pnb = lae(h->pnb, pnb);
            h->extra = extra;
            return;
        }
    }
    if (*n >= cap) {
        return;
    }
    hyp_t *h = &next[(*n)++];
    h->pb = pb;
    h->pnb = pnb;
    h->extra = extra;
    h->hash = hash;
    h->len = (uint16_t)len;
    memcpy(h->syl, syl, (size_t)len * sizeof *syl);
}

static float score_of(const hyp_t *h)
{
    return lae(h->pb, h->pnb) + h->extra;
}

int asr_beam(const float *log_probs, int steps, int classes, const asr_lm_t *lm, const asr_beam_cfg_t *cfg,
             uint16_t *out, int max_out)
{
    static hyp_t beams[ASR_BEAM_MAX], next[ASR_BEAM_MAX * (ASR_TOP_MAX + 2)];
    const int width = cfg->width < ASR_BEAM_MAX ? cfg->width : ASR_BEAM_MAX;
    const int top = cfg->top < ASR_TOP_MAX ? cfg->top : ASR_TOP_MAX;
    const int cap = ASR_BEAM_MAX * (ASR_TOP_MAX + 2);
    int nb = 1;
    uint16_t grown[ASR_MAX_SYL];
    memset(&beams[0], 0, sizeof beams[0]);
    beams[0].pb = 0.0f;
    beams[0].pnb = NEG;
    beams[0].hash = hash_of(NULL, 0);

    for (int t = 0; t < steps; t++) {
        const float *row = log_probs + (size_t)t * classes;
        int order[ASR_TOP_MAX];
        int no = 0;
        for (int i = 0; i < classes; i++) {     /* the `top` largest, descending (stable) */
            int at = no;
            while (at > 0 && row[order[at - 1]] < row[i]) {
                at--;
            }
            if (at >= top) {
                continue;
            }
            if (no < top) {
                no++;
            }
            memmove(&order[at + 1], &order[at], (size_t)(no - 1 - at) * sizeof order[0]);
            order[at] = i;
        }
        if (cfg->prune > 0.0f) {                /* drop symbols far below the step's best */
            while (no > 1 && row[order[no - 1]] < row[order[0]] - cfg->prune) {
                no--;
            }
        }
        int nn = 0;
        for (int bi = 0; bi < nb; bi++) {
            const hyp_t *h = &beams[bi];
            const float both = lae(h->pb, h->pnb);
            add(next, &nn, cap, h->syl, h->len, h->hash, both + row[0], NEG, h->extra);
            if (h->len) {
                add(next, &nn, cap, h->syl, h->len, h->hash, NEG, h->pnb + row[1 + h->syl[h->len - 1]], h->extra);
            }
            if (h->len >= ASR_MAX_SYL) {
                continue;
            }
            for (int k = 0; k < no; k++) {
                const int i = order[k];
                if (i == 0) {
                    continue;
                }
                const uint16_t w = (uint16_t)(i - 1);
                const float ac = ((h->len && h->syl[h->len - 1] == w) ? h->pb : both) + row[i];
                if (ac <= NEG) {
                    continue;
                }
                memcpy(grown, h->syl, (size_t)h->len * sizeof *grown);
                grown[h->len] = w;
                const float bonus = h->extra + cfg->beta + (lm ? cfg->alpha * asr_lm_logp(lm, h->syl, h->len, w) : 0.0f);
                add(next, &nn, cap, grown, h->len + 1, hash_of(grown, h->len + 1), NEG, ac, bonus);
            }
        }
        /* keep the `width` best (stable: first seen wins a tie, as Python's sorted) */
        nb = 0;
        for (int i = 0; i < nn; i++) {
            const float s = score_of(&next[i]);
            int at = nb;
            while (at > 0 && score_of(&beams[at - 1]) < s) {
                at--;
            }
            if (at >= width) {
                continue;
            }
            if (nb < width) {
                nb++;
            }
            memmove(&beams[at + 1], &beams[at], (size_t)(nb - 1 - at) * sizeof beams[0]);
            beams[at] = next[i];
        }
    }
    int best = 0;
    float best_s = NEG * 2;
    for (int i = 0; i < nb; i++) {
        const float s = score_of(&beams[i]) + (lm ? cfg->alpha * asr_lm_logp(lm, beams[i].syl, beams[i].len, lm->vocab) : 0.0f);
        if (s > best_s) {
            best_s = s;
            best = i;
        }
    }
    const int n = beams[best].len < max_out ? beams[best].len : max_out;
    memcpy(out, beams[best].syl, (size_t)n * sizeof *out);
    return n;
}
