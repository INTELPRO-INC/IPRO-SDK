/**
 * @file ipro6m_cam.h
 * @brief IPRO6M EVK V1.0 camera bring-up helpers (ipro6m_cam_test.c / ipro6m_cam_snap.c).
 *
 * Copyright (c) 2026 IntelPro team
 * SPDX-License-Identifier: Apache-2.0
 */
#ifndef IPRO6M_CAM_H
#define IPRO6M_CAM_H

#include <stdint.h>

#define IPRO6M_OV5640_ADDR 0x3C

/* XCLK 24 MHz on GPIO8, PWDN (GPIO20) low, RESET (GPIO9) high (pulsed first when do_reset), I2C0 on GPIO18/19 */
void ipro6m_cam_bus_up(int do_reset);
int ipro6m_sccb_rd16(uint16_t reg, uint8_t *val);
int ipro6m_sccb_wr16(uint16_t reg, uint8_t val);
typedef struct {
    uint8_t mult;     /* OV5640 PLL multiplier 0x3036: DVP PCLK = 2.4 MHz x mult (10 -> 24 MHz) */
    uint8_t pol;      /* OV5640 0x4740: [5] PCLK, [1] HREF, [0] VSYNC polarity (0x21 = Reef setting) */
    uint8_t bars;     /* 1: colour-bar test pattern */
    uint8_t hal_hlow; /* 1: tell the CAM block HSYNC is active low */
    uint8_t hal_vlow; /* 1: tell the CAM block VSYNC is active low */
    uint8_t cam_mhz;  /* CAM block clock (bus clock, MCU_PBCLK) in MHz for the DVP_AS fix; 0 = leave hal_cam values */
    uint8_t pclk_div; /* OV5640 0x3824 DVP PCLK divider (1 = PCLK 2 x pixel rate) */
    uint16_t tg_pct;  /* DVP_AS timing-generator line, % of one sensor line (scaled output: ~ VTS / out height) */
} ipro6m_snap_opt_t;

/* Configure the OV5640 for 320x180 YUYV, capture one frame over DVP2, check the data lines, show it on the LCD */
int ipro6m_cam_snap(const ipro6m_snap_opt_t *o);

/* Continuous capture of SNAP 320x180 YUYV frames into buf (115 200 bytes); frame_hook runs in the CAM ISR per frame */
int ipro6m_cam_stream_start(const ipro6m_snap_opt_t *o, uint8_t *buf, void (*frame_hook)(void));
void ipro6m_cam_after_first_frame(void);
void ipro6m_cam_stats(uint32_t *frames, uint32_t *errors);

#endif
