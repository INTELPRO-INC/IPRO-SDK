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
 * @file evk_cam.c
 * @brief OV5640 -> DVP2 -> one YUYV frame buffer. See evk_cam.h.
 *
 * Ported from apps/platform/ipro6_demo/demo/soc/peripheral/lcd/ipro6m_cam_test.c and ipro6m_cam_snap.c
 * (ipro/ipro_sdk!16): the same sensor tables (components/sensor/ov5640.c, from esp32-camera, MIT),
 * the same DVP2 pads and the same DVP_AS timing fix, with the bring-up defaults that worked on the
 * board: PLL x10, 0x4740 = 0x21, cam clock 80 MHz, TG line 400 %, PCLK divider 1.
 */

#include "evk_cam.h"

#include <stdio.h>
#include <string.h>

#include <FreeRTOS.h>
#include <task.h>

#include "drv_clock.h"
#include "drv_glb.h"
#include "drv_mm_misc.h"
#include "hal_cam.h"
#include "hal_i2c.h"
#include "platform_common.h"

#include "evk_port.h"

#define OV_HTS            1892
#define OV_VTS            740
#define OV_PLL_MULT       35        /* with OV_PCLK_DIV 4: DVP PCLK 21 MHz, 30 fps (the UVC setting) */
#define OV_PCLK_PER_MULT  2400000u  /* DVP PCLK = 24 MHz / 2 * mult * 2 / 5 / 2 */
#define OV_POLARITY       0x21      /* 0x4740: [5] PCLK, [1] HREF, [0] VSYNC */
#define OV_PCLK_DIV       4         /* 0x3824 */
#define CAM_CLK_HZ        80000000u
#define TG_PCT            400       /* 720 -> 180 lines: one output line per 4 sensor lines */
#define REG_DLY           0xFFFF
#define OV_FMT_YUYV       0x30      /* 0x4300 FORMAT CONTROL: YUV422, YUYV */
#define OV_FMT_RGB565     0x6F      /* 0x4300: RGB565, low byte first, so a buffer word is the RGB565 value
                                       * (0x61 sends the high byte first: bars came out byte-swapped) */
#define REG_END           0x0000

static const uint8_t k_dvp_pins[11] = { 0, 1, 3, 10, 11, 12, 13, 14, 15, 16, 17 }; /* VS HS D0 D1-D3 PCLK D4-D7 */

/* components/sensor/ov5640.c ov5640_default_regs (esp32-camera sensor_default_regs), LENC table left at power-on */
static const uint16_t k_ov_default[][2] = {
    {0x3008, 0x82}, {REG_DLY, 10}, {0x3008, 0x42}, {0x3103, 0x13}, {0x3017, 0xff}, {0x3018, 0xff},
    {0x302c, 0xc3}, {0x4740, 0x21}, {0x4713, 0x02}, {0x5001, 0x83}, {0x3000, 0x20}, {REG_DLY, 10},
    {0x3002, 0x1c}, {0x3004, 0xff}, {0x3006, 0xc3}, {0x5000, 0xa7}, {0x5001, 0xa3}, {0x5003, 0x08},
    {0x370c, 0x02}, {0x3634, 0x40},
    {0x3a02, 0x03}, {0x3a03, 0xd8}, {0x3a08, 0x01}, {0x3a09, 0x27}, {0x3a0a, 0x00}, {0x3a0b, 0xf6},
    {0x3a0d, 0x04}, {0x3a0e, 0x03}, {0x3a0f, 0x30}, {0x3a10, 0x28}, {0x3a11, 0x60}, {0x3a13, 0x43},
    {0x3a14, 0x03}, {0x3a15, 0xd8}, {0x3a18, 0x00}, {0x3a19, 0xf8}, {0x3a1b, 0x30}, {0x3a1e, 0x26},
    {0x3a1f, 0x14}, {0x3600, 0x08}, {0x3601, 0x33},
    {0x3c01, 0xa4}, {0x3c04, 0x28}, {0x3c05, 0x98}, {0x3c06, 0x00}, {0x3c07, 0x08}, {0x3c08, 0x00},
    {0x3c09, 0x1c}, {0x3c0a, 0x9c}, {0x3c0b, 0x40}, {0x460c, 0x22}, {0x4001, 0x02}, {0x4004, 0x02},
    {0x5180, 0xff}, {0x5181, 0xf2}, {0x5182, 0x00}, {0x5183, 0x14}, {0x5184, 0x25}, {0x5185, 0x24},
    {0x5186, 0x09}, {0x5187, 0x09}, {0x5188, 0x09}, {0x5189, 0x75}, {0x518a, 0x54}, {0x518b, 0xe0},
    {0x518c, 0xb2}, {0x518d, 0x42}, {0x518e, 0x3d}, {0x518f, 0x56}, {0x5190, 0x46}, {0x5191, 0xf8},
    {0x5192, 0x04}, {0x5193, 0x70}, {0x5194, 0xf0}, {0x5195, 0xf0}, {0x5196, 0x03}, {0x5197, 0x01},
    {0x5198, 0x04}, {0x5199, 0x12}, {0x519a, 0x04}, {0x519b, 0x00}, {0x519c, 0x06}, {0x519d, 0x82},
    {0x519e, 0x38},
    {0x5381, 0x1e}, {0x5382, 0x5b}, {0x5383, 0x08}, {0x5384, 0x0a}, {0x5385, 0x7e}, {0x5386, 0x88},
    {0x5387, 0x7c}, {0x5388, 0x6c}, {0x5389, 0x10}, {0x538a, 0x01}, {0x538b, 0x98},
    {0x5300, 0x10}, {0x5301, 0x10}, {0x5302, 0x28}, {0x5303, 0x19}, {0x5304, 0x10}, {0x5305, 0x10},
    {0x5306, 0x08}, {0x5307, 0x16}, {0x5308, 0x40}, {0x5309, 0x10}, {0x530a, 0x10}, {0x530b, 0x04},
    {0x530c, 0x06},
    {0x5480, 0x01}, {0x5481, 0x00}, {0x5482, 0x1e}, {0x5483, 0x3b}, {0x5484, 0x58}, {0x5485, 0x66},
    {0x5486, 0x71}, {0x5487, 0x7d}, {0x5488, 0x83}, {0x5489, 0x8f}, {0x548a, 0x98}, {0x548b, 0xa6},
    {0x548c, 0xb8}, {0x548d, 0xca}, {0x548e, 0xd7}, {0x548f, 0xe3}, {0x5490, 0x1d},
    {0x5580, 0x06}, {0x5583, 0x40}, {0x5584, 0x10}, {0x5586, 0x20}, {0x5587, 0x00}, {0x5588, 0x00},
    {0x5589, 0x10}, {0x558a, 0x00}, {0x558b, 0xf8}, {0x501d, 0x40},
    {0x3008, 0x02}, {0x3c00, 0x00}, {REG_DLY, 300}, {REG_END, 0x00},
};

/* YUYV, 720p binned window and timing (ov5640_set_720p), scaled to 320x180, PLL multiplier 10 */
static const uint16_t k_ov_mode[][2] = {
    {0x501f, 0x00}, {0x4300, 0x30},                                       /* YUV422, YUYV */
    {0x3800, 0x00}, {0x3801, 0x00}, {0x3802, 0x00}, {0x3803, 0xfa},       /* window x 0, y 250 */
    {0x3804, 0x0a}, {0x3805, 0x3f}, {0x3806, 0x06}, {0x3807, 0xa9},       /* .. x 2623, y 1705 */
    {0x3808, EVK_CAM_W >> 8}, {0x3809, EVK_CAM_W & 0xff}, {0x380a, EVK_CAM_H >> 8}, {0x380b, EVK_CAM_H & 0xff},
    {0x380c, OV_HTS >> 8}, {0x380d, OV_HTS & 0xff}, {0x380e, OV_VTS >> 8}, {0x380f, OV_VTS & 0xff},
    {0x3810, 0x00}, {0x3811, 0x10}, {0x3812, 0x00}, {0x3813, 0x04},       /* ISP offset 16 / 4 */
    {0x3820, 0x01}, {0x3821, 0x01}, {0x4514, 0xaa}, {0x4520, 0x0b},       /* 2x binning */
    {0x3814, 0x31}, {0x3815, 0x31}, {0x3618, 0x00}, {0x3612, 0x29}, {0x3708, 0x64}, {0x3709, 0x52},
    {0x3039, 0x00}, {0x3034, 0x1a}, {0x3035, 0x11}, {0x3036, OV_PLL_MULT}, {0x3037, 0x02},
    {0x3108, 0x16}, {0x3824, 0x01}, {0x460c, 0x22}, {0x3103, 0x13},
    {REG_END, 0x00},
};

static volatile uint32_t s_ev[CAM_HAL_INT_ALL];
static uint8_t *s_buf;     /* 32-byte aligned frame buffer inside s_buf_raw */
static void *s_buf_raw;
static bool s_running;
static bool s_bars;      /* colour bars wanted: re-applied after the sensor reset in start */
static bool s_vflip = EVK_CAM_DEFAULT_VFLIP;
static bool s_mirror = EVK_CAM_DEFAULT_MIRROR;
static evk_cam_format_t s_fmt = EVK_CAM_FMT_YUYV;
static evk_cam_frame_cb_t volatile s_cb;
static void *volatile s_cb_arg;

static void cam_isr(cam_out_frame_info_t info)
{
    if (info.event < CAM_HAL_INT_ALL) {
        s_ev[info.event]++;
    }
    if (info.event == CAM_HAL_INT_NORMAL && s_cb != NULL) {
        s_cb((uint32_t)(uintptr_t)s_buf, s_cb_arg);
    }
}

static int sccb_xfer(uint16_t reg, uint8_t *val, uint16_t rw)
{
    i2c_msg_t msg = {
        .slaveaddr = EVK_CAM_SCCB_ADDR,
        .subaddr = (uint32_t)((reg >> 8) | ((reg & 0xFFu) << 8)), /* high byte first on the wire */
        .flags = SUB_ADDR_2BYTE | rw,
        .len = 1,
        .buf = val,
    };

    return i2c_transfer(I2C0_INDEX, &msg, 1);
}

int evk_cam_sccb_read(uint16_t reg, uint8_t *val)
{
    return sccb_xfer(reg, val, I2C_RD);
}

int evk_cam_sccb_write(uint16_t reg, uint8_t val)
{
    return sccb_xfer(reg, &val, I2C_WR);
}

static void bus_up(void)
{
    GLB_Set_CAM_CLK(ENABLE, GLB_CAM_CLK_WIFIPLL_96M, 3); /* 96 / (3 + 1) = 24 MHz */
    GLB_Set_Chip_Clock_Out0_Sel(GLB_CHIP_CLK_OUT_0_CAM_REF_CLK);
    evk_pad_func(EVK_CAM_XCLK_PIN, GPIO_FUN_CLOCK_OUT, GPIO_MODE_AF, GPIO_PULL_NONE);
    evk_pad_out(EVK_CAM_PWDN_PIN, 0);
    vTaskDelay(pdMS_TO_TICKS(5));
    evk_pad_out(EVK_LCD_RST_PIN, 1); /* shared reset released (evk_begin() already pulsed it) */
    vTaskDelay(pdMS_TO_TICKS(30));
    GLB_PER_Clock_UnGate(GLB_AHB_CLOCK_I2C);
    evk_pad_func(EVK_CAM_SCL_PIN, GPIO_FUN_I2C0, GPIO_MODE_AF, GPIO_PULL_UP);
    evk_pad_func(EVK_CAM_SDA_PIN, GPIO_FUN_I2C0, GPIO_MODE_AF, GPIO_PULL_UP);
    i2c_init(I2C0_INDEX);
}

int evk_cam_probe(void)
{
    uint8_t hi = 0, lo = 0;

    bus_up();
    if (evk_cam_sccb_read(0x300A, &hi) != 0 || evk_cam_sccb_read(0x300B, &lo) != 0 || hi != 0x56 || lo != 0x40) {
        return EVK_CAM_ERR_NODEV;
    }
    return EVK_CAM_OK;
}

static int ov_table(const uint16_t (*t)[2])
{
    for (uint32_t i = 0; t[i][0] != REG_END; i++) {
        if (t[i][0] == REG_DLY) {
            vTaskDelay(pdMS_TO_TICKS(t[i][1]));
        } else if (evk_cam_sccb_write(t[i][0], (uint8_t)t[i][1]) != 0) {
            return -1;
        }
    }
    return 0;
}

/* 0x4300 output format and 0x501F ISP format mux (0 = YUV, 1 = RGB) */
static int ov_format_write(void)
{
    bool rgb = s_fmt == EVK_CAM_FMT_RGB565;

    return (evk_cam_sccb_write(0x4300, rgb ? OV_FMT_RGB565 : OV_FMT_YUYV) != 0 ||
            evk_cam_sccb_write(0x501f, rgb ? 0x01 : 0x00) != 0) ? -1 : 0;
}

static int ov_setup(void)
{
    uint8_t isp = 0;
    int rc = 0;

    (void)evk_cam_sccb_write(0x3103, 0x11);
    (void)evk_cam_sccb_write(0x3008, 0x82);
    vTaskDelay(pdMS_TO_TICKS(100));
    if (ov_table(k_ov_default) != 0 || ov_table(k_ov_mode) != 0 || evk_cam_sccb_read(0x5001, &isp) != 0) {
        return -1;
    }
    rc |= evk_cam_sccb_write(0x5001, (uint8_t)(isp | 0x20)); /* ISP scaler on */
    rc |= evk_cam_sccb_write(0x3036, OV_PLL_MULT);
    rc |= evk_cam_sccb_write(0x3824, OV_PCLK_DIV);
    rc |= evk_cam_sccb_write(0x4740, OV_POLARITY);
    rc |= evk_cam_sccb_write(0x503d, s_bars ? 0x80 : 0x00);
    rc |= ov_format_write();
    return rc ? -1 : 0;
}

static void dvp_pads(void)
{
    for (uint32_t i = 0; i < sizeof(k_dvp_pins); i++) {
        evk_pad_func(k_dvp_pins[i], GPIO_FUN_CAM, GPIO_MODE_AF, GPIO_PULL_NONE);
    }
    GLB_PER_Clock_UnGate(GLB_AHB_CLOCK_CAM | GLB_AHB_CLOCK_MM_MISC);
}

/* hal_cam sizes the DVP_AS FIFO threshold and the timing-generator line from the cam clock; the
 * scaled 320x180 mode needs the TG line stretched to TG_PCT % of a sensor line (bring-up notes). */
static void dvp_as_fix(void)
{
    const uint32_t pclk_hz = OV_PCLK_PER_MULT * OV_PLL_MULT / OV_PCLK_DIV;
    const uint32_t pix_hz = OV_PCLK_PER_MULT / 2 * OV_PLL_MULT;
    const uint32_t in_px_hz = pclk_hz >> 1; /* YUYV: one pixel per 2 PCLK */
    MM_MISC_DVP_AS_Cfg as = {
        .fifoThreshold = (uint16_t)((uint64_t)EVK_CAM_W * (CAM_CLK_HZ - in_px_hz) / CAM_CLK_HZ + 10),
    };
    MM_MISC_DVP_AS_TG_Cfg tg = {
        .totalHPixels = (uint16_t)((uint64_t)OV_HTS * CAM_CLK_HZ / pix_hz * TG_PCT / 100 + (OV_HTS >> 1)),
        .actStartPixel = 0, .actPixelWidth = EVK_CAM_W, .actStartLine = 0, .actLineHeight = EVK_CAM_H,
    };

    MM_MISC_Set_DVP_AS_TG_State(DISABLE);
    MM_MISC_Set_DVP_AS_TG_Cfg(&tg);
    MM_MISC_Set_DVP_AS_TG_State(ENABLE);
    MM_MISC_DVP_AS_Set_Cfg(&as);
}

int evk_cam_start(void)
{
    cam_hal_cfg_t cfg;

    if (s_running) {
        return EVK_CAM_ERR_STATE;
    }
    if (evk_cam_probe() != EVK_CAM_OK) {
        return EVK_CAM_ERR_NODEV;
    }
    if (s_buf == NULL) {
        /* cache-line aligned at both ends: invalidating the buffer must not drop a neighbour's dirty
         * line (the heap block header sits right in front of a plain pvPortMalloc() block) */
        s_buf_raw = pvPortMalloc(EVK_CAM_FRAME_BYTES + 64u);
        if (s_buf_raw == NULL) {
            return EVK_CAM_ERR_NOMEM;
        }
        s_buf = (uint8_t *)(((uintptr_t)s_buf_raw + 31u) & ~(uintptr_t)31u);
    }
    memset(s_buf, 0, EVK_CAM_FRAME_BYTES);
    L1C_DCACHE_CLEAN_RANGE((unsigned long)s_buf, EVK_CAM_FRAME_BYTES);
    dvp_pads();
    if (ov_setup() != 0) {
        return EVK_CAM_ERR_IO;
    }

    memset(&cfg, 0, sizeof(cfg));
    cfg.cam_src = CAM_HAL_SRC_DVP_AS;
    cfg.in_size.width = EVK_CAM_W;
    cfg.in_size.height = EVK_CAM_H;
    cfg.src_cfg.dvp_input.hsync = CAM_HAL_DVP_ACTIVE_HIGH;
    cfg.src_cfg.dvp_input.vsync = CAM_HAL_DVP_ACTIVE_HIGH;
    cfg.src_cfg.dvp_input.order = CAM_HAL_DATA_BYTE_LOWER;
    cfg.src_cfg.dvp_input.pclk = OV_PCLK_PER_MULT * OV_PLL_MULT / OV_PCLK_DIV;
    cfg.src_cfg.dvp_input.totalHPixels = OV_HTS;
    cfg.output_cfg.format = CAM_HAL_OUT_FMT_YUYV;
    cfg.output_cfg.pp_num = 1;
    cfg.output_cfg.addr[0] = (uint32_t)(uintptr_t)s_buf;
    cfg.output_cfg.fr_ctrl.src_fps = 30;
    cfg.output_cfg.fr_ctrl.dst_fps = 30;
    cfg.output_cfg.out_crop.width = EVK_CAM_W;
    cfg.output_cfg.out_crop.height = EVK_CAM_H;
    cfg.out_callback = cam_isr;

    memset((void *)s_ev, 0, sizeof(s_ev));
    cam_init(&cfg);
    dvp_as_fix();
    cam_start();
    s_running = true;

    /* ov5640_streaming(): the power-on values of 0x3618 / 0x3612 once frames flow */
    for (int t = 0; t < 100 && s_ev[CAM_HAL_INT_NORMAL] == 0; t++) {
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    (void)evk_cam_sccb_write(0x3618, 0x04);
    (void)evk_cam_sccb_write(0x3612, 0x4b);
    return s_ev[CAM_HAL_INT_NORMAL] ? EVK_CAM_OK : EVK_CAM_ERR_NODEV;
}

void evk_cam_stop(void)
{
    if (!s_running) {
        return;
    }
    cam_deinit();
    s_running = false;
    (void)evk_cam_sccb_write(0x3008, 0x42); /* sensor software power-down */
    vPortFree(s_buf_raw);
    s_buf_raw = NULL;
    s_buf = NULL;
}

bool evk_cam_is_running(void)
{
    return s_running;
}

void evk_cam_set_frame_cb(evk_cam_frame_cb_t cb, void *arg)
{
    s_cb_arg = arg;
    s_cb = cb;
}

const uint8_t *evk_cam_frame(void)
{
    return s_running ? s_buf : NULL;
}

void evk_cam_get_geometry(evk_cam_geometry_t *out)
{
    out->panel_w = 320;
    out->panel_h = 240;
    out->img_w = EVK_CAM_W;
    out->img_h = EVK_CAM_H;
    out->ox = 0;
    out->oy = (240 - EVK_CAM_H) / 2;
}

void evk_cam_get_stats(evk_cam_stats_t *out)
{
    out->frames0 = s_ev[CAM_HAL_INT_NORMAL];
    out->fifo_err = s_ev[CAM_HAL_INT_FIFO_OVERWRITE];
    out->vsync_err = s_ev[CAM_HAL_INT_VSYNC_CNT_ERROR];
    out->hsync_err = s_ev[CAM_HAL_INT_HSYNC_CNT_ERROR];
}

int evk_cam_set_format(evk_cam_format_t fmt)
{
    if (fmt != EVK_CAM_FMT_YUYV && fmt != EVK_CAM_FMT_RGB565) {
        return EVK_CAM_ERR_PARAM;
    }
    s_fmt = fmt;
    if (!s_running) {
        return EVK_CAM_OK; /* applied by the next evk_cam_start() */
    }
    return ov_format_write() == 0 ? EVK_CAM_OK : EVK_CAM_ERR_IO;
}

evk_cam_format_t evk_cam_get_format(void)
{
    return s_fmt;
}

void evk_cam_set_flip(bool vflip, bool mirror)
{
    s_vflip = vflip;
    s_mirror = mirror;
}

const uint8_t *evk_cam_row(const uint8_t *frame, uint16_t y)
{
    uint32_t row = s_vflip ? (uint32_t)(EVK_CAM_H - 1u - y) : y;

    return frame + row * EVK_CAM_W * 2u;
}

void evk_cam_get_flip(bool *vflip, bool *mirror)
{
    if (vflip != NULL) {
        *vflip = s_vflip;
    }
    if (mirror != NULL) {
        *mirror = s_mirror;
    }
}

int evk_cam_set_test_pattern(bool bars)
{
    s_bars = bars;
    if (!s_running) {
        return EVK_CAM_OK; /* applied by the next evk_cam_start() */
    }
    return evk_cam_sccb_write(0x503d, bars ? 0x80 : 0x00) == 0 ? EVK_CAM_OK : EVK_CAM_ERR_IO;
}
