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
 * @file link_pair.c
 * @brief The stored pairing's record format. No RTOS, no flash: built and tested on the host as well
 *        (test_host/). See link_pair.h.
 *
 *   0  'I' 'L' 'P'   magic
 *   3  version (1)
 *   4  role (1 camera, 2 receiver)
 *   5  the camera's channel, 1..13
 *   6  the peer's address
 */

#include "link_pair.h"

#include <string.h>

#define REC_VERSION 1u

static const uint8_t s_magic[3] = { 'I', 'L', 'P' };

static bool peer_ok(const uint8_t mac[6])
{
    static const uint8_t zero[6] = { 0 };

    /* a group address cannot be a peer, and an erased or zeroed one is no address */
    return (mac[0] & 1u) == 0u && memcmp(mac, zero, 6) != 0;
}

static bool pair_ok(link_pair_role_t role, uint8_t channel, const uint8_t peer[6])
{
    return (role == LINK_PAIR_CAMERA || role == LINK_PAIR_RECEIVER) && channel >= 1u && channel <= 13u &&
           peer_ok(peer);
}

size_t link_pair_encode(const link_pair_t *p, uint8_t out[LINK_PAIR_REC_LEN])
{
    if (p == NULL || out == NULL || !pair_ok(p->role, p->channel, p->peer)) {
        return 0;
    }
    memcpy(out, s_magic, sizeof(s_magic));
    out[3] = REC_VERSION;
    out[4] = (uint8_t)p->role;
    out[5] = p->channel;
    memcpy(&out[6], p->peer, 6);
    return LINK_PAIR_REC_LEN;
}

bool link_pair_decode(const uint8_t *rec, size_t len, link_pair_t *p)
{
    if (rec == NULL || p == NULL || len != LINK_PAIR_REC_LEN || memcmp(rec, s_magic, sizeof(s_magic)) != 0 ||
        rec[3] != REC_VERSION || !pair_ok((link_pair_role_t)rec[4], rec[5], &rec[6])) {
        return false;
    }
    p->role = (link_pair_role_t)rec[4];
    p->channel = rec[5];
    memcpy(p->peer, &rec[6], 6);
    return true;
}

bool link_pair_equal(const link_pair_t *a, const link_pair_t *b)
{
    return a->role == b->role && a->channel == b->channel && memcmp(a->peer, b->peer, 6) == 0;
}

const char *link_pair_role_name(link_pair_role_t role)
{
    return role == LINK_PAIR_CAMERA ? "camera" : (role == LINK_PAIR_RECEIVER ? "receiver" : "?");
}
