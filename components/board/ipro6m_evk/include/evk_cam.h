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
 * @file evk_cam.h
 * @brief OV5640 on the IPRO6M EVK: DVP2 -> one 320x180 frame buffer (YUYV or RGB565), 30 fps.
 *
 * The sensor runs its 720p binned window through the ISP scaler down to 320x180 (16:9) at PLL x35,
 * DVP PCLK divider 4: DVP PCLK 21 MHz, 30 fps (the setting the UVC bring-up measured).
 * Settings and the DVP_AS timing fix come from the IPRO6M bring-up (ipro/ipro_sdk!16).
 *
 * One frame buffer (115 200 bytes from the heap; IPRO6M has no PSRAM): the callback fires from the
 * camera ISR when a frame is complete (`evk cam timing`: row 0 of the next frame lands ~1 ms later,
 * then one row every 0.18 ms), and the sensor keeps writing the next frame into the same buffer, so
 * read it top-down and finish within about a frame. On a 320x240 panel the image sits at y 30
 * (evk_cam_get_geometry()). For the LCD use RGB565 and ili9341_blit_push_run(): 12 ms a frame.
 *
 * Call evk_begin() (LCD init) first: the LCD and the camera share the reset line.
 * SW_CAM must be on CAM (camera LDOs on, TMUX1574 switched to J_CAM).
 */
#ifndef EVK_CAM_DRV_H
#define EVK_CAM_DRV_H

#include <stdbool.h>
#include <stdint.h>

#define EVK_CAM_OK          0
#define EVK_CAM_ERR_PARAM  -1
#define EVK_CAM_ERR_NODEV  -2   /* no OV5640 answered on SCCB (SW_CAM off?) */
#define EVK_CAM_ERR_NOMEM  -3   /* frame buffer allocation failed */
#define EVK_CAM_ERR_STATE  -4   /* wrong state for this call */
#define EVK_CAM_ERR_IO     -5   /* SCCB write failed during setup */

#define EVK_CAM_W           320
#define EVK_CAM_H           180
#define EVK_CAM_FRAME_BYTES (EVK_CAM_W * EVK_CAM_H * 2)

typedef struct {
    uint16_t panel_w, panel_h;  /* 320 x 240 */
    uint16_t img_w, img_h;      /* 320 x 180 */
    uint16_t ox, oy;            /* top-left of the image on the panel (0, 30) */
} evk_cam_geometry_t;

typedef struct {
    uint32_t frames0;    /* complete frames */
    uint32_t fifo_err;   /* CAM_HAL_INT_FIFO_OVERWRITE */
    uint32_t vsync_err;  /* CAM_HAL_INT_VSYNC_CNT_ERROR */
    uint32_t hsync_err;  /* CAM_HAL_INT_HSYNC_CNT_ERROR */
} evk_cam_stats_t;

/** New frame. ISR context: note the address and wake a task. */
typedef void (*evk_cam_frame_cb_t)(uint32_t yuyv_addr, void *arg);

/** XCLK 24 MHz on, PWDN low, SCCB up, read the chip ID (0x5640). Safe to repeat. */
int  evk_cam_probe(void);
/** Allocate the frame buffer, set the sensor up and start streaming. Waits for the first frame
 *  (up to 1 s) to finish the sensor's streaming setup. */
int  evk_cam_start(void);
void evk_cam_stop(void);
bool evk_cam_is_running(void);

void evk_cam_set_frame_cb(evk_cam_frame_cb_t cb, void *arg);
/** The frame buffer while running (NULL otherwise). */
const uint8_t *evk_cam_frame(void);
void evk_cam_get_geometry(evk_cam_geometry_t *out);
void evk_cam_get_stats(evk_cam_stats_t *out);

/** Frame buffer pixel format. YUYV (default) suits USB / JPEG; RGB565 is the panel's own format, so
 *  a frame goes to the LCD by DMA with no conversion (ili9341_blit_push_run()). Same size, 2 bytes a
 *  pixel; RGB565 words are in wire order (the 16-bit value as the panel takes it). Now if running. */
typedef enum {
    EVK_CAM_FMT_YUYV = 0,
    EVK_CAM_FMT_RGB565,
} evk_cam_format_t;
int  evk_cam_set_format(evk_cam_format_t fmt);
evk_cam_format_t evk_cam_get_format(void);

/** OV5640 colour bars instead of the picture: now if running, else from the next evk_cam_start(). */
int  evk_cam_set_test_pattern(bool bars);

/** Picture orientation. The module sits upside down on the EVK V1.0, so the default is a vertical
 *  flip. Both flips are done by the reader, not the sensor (the OV5640's own flip bits shift the
 *  colours in this binned mode). On the LCD, read the buffer top-down and draw it with
 *  ili9341_blit_start_vflip() (reading bottom-up races the sensor writing the next frame and tears);
 *  evk_cam_row() gives picture order for consumers that copy a finished frame. Pass the mirror flag
 *  to evk_gfx_yuyv_row(). */
#define EVK_CAM_DEFAULT_VFLIP  true
#define EVK_CAM_DEFAULT_MIRROR false
void evk_cam_set_flip(bool vflip, bool mirror);
void evk_cam_get_flip(bool *vflip, bool *mirror);
/** Row @p y (0 = top of the picture) of @p frame, with the vertical flip applied. */
const uint8_t *evk_cam_row(const uint8_t *frame, uint16_t y);

int  evk_cam_sccb_read(uint16_t reg, uint8_t *val);
int  evk_cam_sccb_write(uint16_t reg, uint8_t val);

#endif /* EVK_CAM_DRV_H */
