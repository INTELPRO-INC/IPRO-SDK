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

/*
 * TWT standby plan: blob hop length and wake budget for one PDS entry so
 * that the full FW wakes on the TBTT of the next TWT SP.
 *
 * Pure arithmetic on AP beacon indices (TSF / beacon interval); no
 * hardware access, so the host unit test includes this file as is.
 */
#ifndef LP_TWT_PLAN_H
#define LP_TWT_PLAN_H

#include <stdint.h>

/* Longest blob hop in beacons: 60 x 102.4 ms keeps a hop below the
 * blob's 10 s anchor gate and is a multiple of DTIM periods 1..6, 10 */
#define LP_TWT_PLAN_HOP_MAX     60u
/* The blob arms a hop only if its TBTT is this far past now */
#define LP_TWT_PLAN_LEAD_US     25000u

struct lp_twt_plan_in {
    uint64_t anchor;        /* beacon index of the blob anchor */
    uint64_t now_tsf;       /* AP TSF now, us */
    uint64_t sp;            /* beacon index of the next SP TBTT */
    uint32_t bi_us;         /* beacon interval */
    uint32_t hop_max;       /* longest hop, 1..LP_TWT_PLAN_HOP_MAX */
};

struct lp_twt_plan_out {
    uint8_t dtim_num;       /* blob hop, beacons */
    uint16_t budget;        /* blob wakes before the full FW wakes */
    uint64_t wake;          /* beacon index of the planned full wake */
};

/* First hop target of the blob: anchor + k x hop, the first one whose
 * TBTT is LP_TWT_PLAN_LEAD_US past now */
static inline uint64_t lp_twt_plan_first(const struct lp_twt_plan_in *in, uint32_t hop)
{
    uint64_t min_idx = (in->now_tsf + LP_TWT_PLAN_LEAD_US + in->bi_us - 1u) / in->bi_us;
    uint64_t k = 1u;

    if (min_idx > in->anchor + hop) {
        k = (min_idx - in->anchor + hop - 1u) / hop;
    }
    return in->anchor + k * hop;
}

/* 0 on success; -1 when the SP is not ahead of the anchor. The blob
 * steps whole hops from the anchor (no DTIM pull in TWT mode) and keeps
 * that grid across a missed beacon. */
static inline int lp_twt_plan(const struct lp_twt_plan_in *in, struct lp_twt_plan_out *out)
{
    uint64_t first, pos;
    uint32_t hop;
    uint16_t n;

    if (in->bi_us == 0u || in->sp <= in->anchor || in->hop_max == 0u ||
        in->hop_max > LP_TWT_PLAN_HOP_MAX) {
        return -1;
    }
    /* Longest hop whose grid lands on the SP TBTT, at least hop_max / 2
     * for a grid of several hops: one PDS entry, the blob wakes the full
     * FW on the SP */
    for (hop = in->hop_max; hop >= 1u; hop--) {
        first = lp_twt_plan_first(in, hop);
        if (((in->sp - in->anchor) % hop) == 0u && first <= in->sp &&
            (first == in->sp || hop * 2u >= in->hop_max)) {
            out->dtim_num = (uint8_t)hop;
            out->budget = (uint16_t)((in->sp - first) / hop + 1u);
            out->wake = in->sp;
            return 0;
        }
    }
    /* Else the longest hop whose first target is not past the SP; the
     * full FW wakes at the last target within one hop of the SP and
     * replans (first rule) */
    for (hop = in->hop_max; hop > 1u; hop--) {
        if (lp_twt_plan_first(in, hop) <= in->sp) {
            break;
        }
    }
    pos = lp_twt_plan_first(in, hop);
    n = 1u;
    while (in->sp - pos > hop && n < 0xFFFFu) {
        pos += hop;
        n++;
    }
    out->dtim_num = (uint8_t)hop;
    out->budget = n;
    out->wake = pos;
    return 0;
}

#endif
