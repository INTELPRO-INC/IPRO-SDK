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
 * @file evk_jpeg.c
 * @brief JPEG encode from YUYV and band-by-band decode to the LCD. See evk_jpeg.h.
 */

#include "evk_jpeg.h"

#include <string.h>

#include <FreeRTOS.h>
#include <semphr.h>
#include <task.h>

#include "drv_glb.h"
#include "hal_mjdec.h"
#include "hal_mjpeg.h"
#include "platform_common.h"

#include "evk_gfx.h"
#include "ili9341.h"

#define BAND_ROWS       8u     /* 4:2:2: one MCU row is 8 lines */
#define HDR_MAX         1024u
#define ENC_TIMEOUT_MS  200u
#define DEC_TIMEOUT_MS  100u

static SemaphoreHandle_t s_lock;  /* one job at a time on the shared encoder / decoder block */
static SemaphoreHandle_t s_irq;   /* interrupt -> task */
static volatile uint32_t s_enc_event;
static volatile uint32_t s_bands;
static volatile bool s_dec_done;
static evk_jpeg_stats_t s_stats;

static inline uint32_t cycles(void)
{
    uint32_t c;
    __asm__ volatile("csrr %0, mcycle" : "=r"(c));
    return c;
}

void evk_jpeg_get_stats(evk_jpeg_stats_t *out)
{
    if (out != NULL) {
        *out = s_stats;
    }
}

static uint8_t s_hdr[HDR_MAX] __attribute__((aligned(32)));
/* decoder output: Y (w x 8) then interleaved U,V (w x 8) */
static uint8_t s_band[EVK_JPEG_MAX_W * BAND_ROWS * 2u] __attribute__((aligned(32)));
/* two RGB565 bands: one goes to the panel by DMA while the next is converted */
static uint16_t s_rgb[2][EVK_JPEG_MAX_W * BAND_ROWS] __attribute__((aligned(32)));

static int setup(void)
{
    /* The MJPEG block sits behind the MM_MISC gate (CGEN_CFG0 bit 24); the part has no gate of its own for
     * it. GLB_PER_Clock_Gate_All() closes MM_MISC at boot and again on every PDS wake, and only the camera
     * bring-up opened it: a board that decodes without a camera read every MJPEG register as stale data and
     * timed out on every frame. Opened on every call, so a wake in between cannot leave it shut. */
    GLB_PER_Clock_UnGate(GLB_AHB_CLOCK_MM_MISC);
    if (s_lock == NULL) {
        s_lock = xSemaphoreCreateMutex();
        s_irq = xSemaphoreCreateBinary();
    }
    return (s_lock != NULL && s_irq != NULL) ? 0 : -1;
}

static void enc_cb(uint32_t event)
{
    BaseType_t woken = pdFALSE;

    if (event == MJENC_HAL_INT_NORMAL || event >= MJENC_HAL_INT_ERR_CAM_OVERWRITE) {
        s_enc_event = event;
        xSemaphoreGiveFromISR(s_irq, &woken);
        portYIELD_FROM_ISR(woken);
    }
}

static int dec_cb(void *usrdata, mjdec_frame_desc_t *desc)
{
    BaseType_t woken = pdFALSE;

    (void)usrdata;
    if (desc->ucIntType == MJDEC_HAL_INT_NORMAL) {
        s_dec_done = true;
    } else {
        s_bands++;
    }
    xSemaphoreGiveFromISR(s_irq, &woken);
    portYIELD_FROM_ISR(woken);
    return 0;
}

int evk_jpeg_encode(const uint8_t *yuyv, uint16_t w, uint16_t h, uint8_t quality, uint8_t *out, uint32_t cap,
                    uint32_t *len)
{
    struct mjpeg_hal_cfg_t cfg;
    uint32_t addr = 0, l1 = 0, a2 = 0, l2 = 0, hlen;
    int rc = EVK_JPEG_OK;

    if (yuyv == NULL || out == NULL || len == NULL || w == 0 || h == 0 || (w % 16u) != 0 || (h % 8u) != 0 ||
        ((uintptr_t)out & 31u) != 0 || cap < 2048u || quality == 0 || quality > 100) {
        return EVK_JPEG_ERR_PARAM;
    }
    if (setup() != 0) {
        return EVK_JPEG_ERR_HW;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    memset(&cfg, 0, sizeof(cfg));
    cfg.format = MJPEG_HAL_FORMAT_YUV422_YUYV;
    cfg.quality = quality;
    cfg.rows = h;
    cfg.resolution_x = w;
    cfg.resolution_y = h;
    cfg.input_bufaddr0 = (uint32_t)(uintptr_t)yuyv;
    cfg.input_bufaddr1 = cfg.input_bufaddr0 + (uint32_t)w * h; /* UV plane: unused for packed YUYV */
    cfg.output_bufaddr = (uint32_t)(uintptr_t)out;
    cfg.output_bufsize = cap & ~127u;
    cfg.output_swap_mode_en = 0;
    cfg.hw_mode_swen_en = 1;
    cfg.callback = enc_cb;
    (void)xSemaphoreTake(s_irq, 0);
    if (mjpeg_init(&cfg) != 0) {
        xSemaphoreGive(s_lock);
        return EVK_JPEG_ERR_HW;
    }
    hlen = mjpeg_headerCreate(YUV_MODE_422, quality, w, h, s_hdr);
    mjpeg_fill_header_tail(s_hdr, hlen);
    L1C_DCACHE_CLEAN_INVALID_RANGE((unsigned long)out, cap); /* no dirty line may land on the output later */
    mjpeg_set_mode(1, 1, 1);                                  /* software, one frame */
    mjpeg_start(1);
    if (xSemaphoreTake(s_irq, pdMS_TO_TICKS(ENC_TIMEOUT_MS)) != pdTRUE) {
        rc = EVK_JPEG_ERR_TIMEOUT;
    } else if (s_enc_event != MJENC_HAL_INT_NORMAL) {
        rc = s_enc_event == MJENC_HAL_INT_ERR_MEM_OVERWRITE ? EVK_JPEG_ERR_SPACE : EVK_JPEG_ERR_HW;
    } else if (mjpeg_get_one_frame(&addr, &l1, &a2, &l2) != 0) {
        rc = EVK_JPEG_ERR_HW;
    } else {
        if (l2 != 0) {
            rc = EVK_JPEG_ERR_SPACE; /* wrapped round the end of the buffer */
        } else {
            L1C_DCACHE_INVALID_RANGE((unsigned long)out, cap);
            if (addr != (uint32_t)(uintptr_t)out) {
                memmove(out, (const void *)(uintptr_t)addr, l1);
            }
            *len = l1;
        }
        mjpeg_drop_one_frame();
    }
    mjpeg_stop();
    mjpeg_deinit();
    xSemaphoreGive(s_lock);
    return rc;
}

/* Wait until the decoder has delivered more than @p have bands (or finished). */
static int wait_band(uint32_t have)
{
    while (s_bands <= have) {
        if (s_dec_done) {
            return EVK_JPEG_ERR_HW; /* finished with fewer bands than the picture has */
        }
        if (xSemaphoreTake(s_irq, pdMS_TO_TICKS(DEC_TIMEOUT_MS)) != pdTRUE) {
            return EVK_JPEG_ERR_TIMEOUT;
        }
    }
    return EVK_JPEG_OK;
}

int evk_jpeg_show(const uint8_t *jpeg, uint32_t len, uint16_t w, uint16_t h, uint16_t x, uint16_t y, bool vflip)
{
    mjdec_config_t cfg;
    const uint32_t ysz = (uint32_t)w * BAND_ROWS;
    const uint32_t bands = h / BAND_ROWS;
    int rc = EVK_JPEG_OK;

    if (jpeg == NULL || len < 4u || w == 0 || w > EVK_JPEG_MAX_W || (w % 16u) != 0 || h == 0 ||
        (h % BAND_ROWS) != 0 || ((uintptr_t)jpeg & 31u) != 0 || x + w > ili9341_width() ||
        y + h > ili9341_height()) {
        return EVK_JPEG_ERR_PARAM;
    }
    if (setup() != 0) {
        return EVK_JPEG_ERR_HW;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    memset(&cfg, 0, sizeof(cfg));
    cfg.width = w;
    cfg.height = h;
    cfg.input_buf_addr = (uint8_t *)(uintptr_t)jpeg;
    cfg.output_buf_addr_yy = s_band;
    cfg.output_buf_addr_uv = s_band + ysz;
    cfg.yuv_mode = MJDEC_HAL_FORMAT_YUV422_SP;
    cfg.is_skip_header = 1;   /* the header evk_jpeg_encode() writes has the fixed 4:2:2 length */
    cfg.out_u_order_even = 1; /* U on even bytes, V on odd */
    cfg.out_kick_mode_en = 1;
    cfg.out_kick_mode_sel = 1; /* one block line (8 rows) per kick */
    L1C_DCACHE_CLEAN_RANGE((unsigned long)jpeg, len);
    L1C_DCACHE_CLEAN_INVALID_RANGE((unsigned long)s_band, sizeof(s_band));
    s_bands = 0;
    s_dec_done = false;
    (void)xSemaphoreTake(s_irq, 0);
    if (mjdec_init(&cfg) < 0) {
        xSemaphoreGive(s_lock);
        return EVK_JPEG_ERR_HW;
    }
    mjdec_set_callback(dec_cb, NULL);

    ili9341_bus_lock();
    if (vflip) {
        ili9341_blit_start_vflip(x, y, (uint16_t)(x + w - 1u), (uint16_t)(y + h - 1u));
    } else {
        ili9341_blit_start(x, y, (uint16_t)(x + w - 1u), (uint16_t)(y + h - 1u));
    }
    memset(&s_stats, 0, sizeof(s_stats));
    mjdec_start_decoder(cfg.input_buf_addr); /* decodes the first band */
    for (uint32_t b = 0; b < bands; b++) {
        uint32_t c0 = cycles(), c1, c2;
        rc = wait_band(b);
        if (rc != EVK_JPEG_OK) {
            break;
        }
        c1 = cycles();
        uint16_t *rgb = s_rgb[b & 1u]; /* the other buffer may still be on its way to the panel */
        L1C_DCACHE_INVALID_RANGE((unsigned long)s_band, ysz * 2u);
        for (uint32_t r = 0; r < BAND_ROWS; r++) {
            evk_gfx_nv16_row(s_band + r * w, s_band + ysz + r * w, rgb + r * w, w);
        }
        if (b + 1u < bands) {
            mjdec_kick(); /* the hardware decodes the next band meanwhile */
        }
        c2 = cycles();
        ili9341_blit_push_run_async(rgb, ysz); /* waits for the previous band, then returns at once */
        s_stats.wait += c1 - c0;
        s_stats.convert += c2 - c1;
        s_stats.push += cycles() - c2;
        s_stats.bands++;
    }
    ili9341_blit_end(); /* waits for the last band */
    ili9341_bus_unlock();

    while (rc == EVK_JPEG_OK && !s_dec_done) {
        if (xSemaphoreTake(s_irq, pdMS_TO_TICKS(DEC_TIMEOUT_MS)) != pdTRUE) {
            rc = EVK_JPEG_ERR_TIMEOUT;
        }
    }
    mjdec_disable();
    mjdec_deinit();
    xSemaphoreGive(s_lock);
    return rc;
}
