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
 * @file evk_jpeg.h
 * @brief JPEG with the IPRO6 MJPEG block (CONFIG_IPRO6M_EVK_JPEG): encode a YUYV frame, and decode a
 *        JPEG band by band straight to the LCD, with no buffer for the decoded picture.
 *
 * Decoding uses the decoder's block-line kick mode: the hardware writes one 8-row band (4:2:2) and
 * waits; the band is turned into RGB565, the hardware is kicked for the next band, and the finished
 * band goes to the panel by DMA while the next one is decoded and converted. RAM needed: 15 KB of
 * static band buffers for a 320-pixel width, plus whatever the JPEG itself takes.
 *
 * Limits: 4:2:2 only (what the encoder makes from YUYV), width a multiple of 16 up to
 * EVK_JPEG_MAX_W, height a multiple of 8. Buffers handed to the hardware must be in RAM, not flash,
 * and 32-byte aligned. The encoder and the decoder are one hardware block: calls are serialised,
 * and each call sets the block up and releases it.
 */
#ifndef EVK_JPEG_H
#define EVK_JPEG_H

#include <stdbool.h>
#include <stdint.h>

#define EVK_JPEG_OK           0
#define EVK_JPEG_ERR_PARAM    -1
#define EVK_JPEG_ERR_HW       -2
#define EVK_JPEG_ERR_TIMEOUT  -3
#define EVK_JPEG_ERR_SPACE    -4   /* output buffer too small for this picture */

#define EVK_JPEG_MAX_W        320

/** Where the last evk_jpeg_show() spent its time, in CPU cycles. */
typedef struct {
    uint32_t wait;     /* waiting for the decoder to finish a band */
    uint32_t convert;  /* NV16 -> RGB565 */
    uint32_t push;     /* waiting for the previous band's DMA, then starting this one */
    uint32_t bands;
} evk_jpeg_stats_t;

/**
 * @brief Encode @p w x @p h YUYV pixels (rows packed, 2 bytes a pixel) into a baseline 4:2:2 JPEG.
 * @param quality 1..100.
 * @param out     32-byte aligned RAM; the JPEG (with its header) starts at @p out.
 * @param cap     Size of @p out.
 * @param len     Bytes written.
 */
int evk_jpeg_encode(const uint8_t *yuyv, uint16_t w, uint16_t h, uint8_t quality, uint8_t *out, uint32_t cap,
                    uint32_t *len);

/**
 * @brief Decode a 4:2:2 JPEG of @p w x @p h made by evk_jpeg_encode() (the decoder skips its fixed
 *        header) onto the panel at (@p x, @p y), band by band. @p vflip turns the picture upside down
 *        on the panel (for the EVK camera, whose module sits upside down).
 */
int evk_jpeg_show(const uint8_t *jpeg, uint32_t len, uint16_t w, uint16_t h, uint16_t x, uint16_t y, bool vflip);

void evk_jpeg_get_stats(evk_jpeg_stats_t *out);

#endif /* EVK_JPEG_H */
