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
 * xz_unpack.c - see xz_unpack.h. xz-embedded in single-call mode writes straight into the
 * output (no dictionary buffer); its own allocations come from a 30 KB state block.
 */
#include "xz_unpack.h"

#include <FreeRTOS.h>

#include "xz.h"

#define STATE_BYTES (30u * 1024u)

uint8_t *xz_unpack(const uint8_t *in, size_t in_size, size_t out_size)
{
    uint8_t *out = pvPortMalloc(out_size), *state = pvPortMalloc(STATE_BYTES);
    if (!out || !state) {
        vPortFree(out);
        vPortFree(state);
        return NULL;
    }
    simple_malloc_init(state, STATE_BYTES);
    xz_crc32_init();
    struct xz_dec *dec = xz_dec_init(XZ_SINGLE, 0);
    struct xz_buf b = {.in = in, .in_pos = 0, .in_size = in_size, .out = out, .out_pos = 0, .out_size = out_size};
    const enum xz_ret rc = dec ? xz_dec_run(dec, &b) : XZ_MEM_ERROR;
    xz_dec_end(dec);
    vPortFree(state);
    if (rc != XZ_STREAM_END || b.out_pos != out_size) {
        vPortFree(out);
        return NULL;
    }
    return out;
}
