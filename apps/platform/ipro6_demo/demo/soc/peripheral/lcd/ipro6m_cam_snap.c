/**
 * @file ipro6m_cam_snap.c
 * @brief `cam5640 snap`: OV5640 -> DVP2 -> RAM -> LCD on the IPRO6M EVK V1.0 (camera bring-up, stage 2).
 *
 * Sensor setup follows components/sensor/ov5640.c (esp32-camera tables, MIT): the same power-on table and
 * 720p binned window / line timing, but the ISP scaler takes the 1280x720 down to 320x180 and the PLL runs at
 * multiplier 10 (pixel rate 12 MHz, DVP PCLK 24 MHz, ~8.6 fps) - gentle on the DVP pads behind the TMUX1574.
 * One YUYV frame (115 200 bytes) is captured through hal_cam (DVP_AS -> DVP2AXI), every data bit is checked
 * for activity (a stuck DVP line shows as a bit that never toggles), then the frame is shown at y 30 on the LCD.
 *
 * Copyright (c) 2026 IntelPro team
 * SPDX-License-Identifier: Apache-2.0
 */

#include "lcd.h"

#if defined(LCD_DBI_ILI9341)

#include <stdio.h>
#include <string.h>
#include "FreeRTOS.h"
#include "task.h"
#include "drv_glb.h"
#include "hal_cam.h"
#include "drv_clock.h"
#include "drv_mm_misc.h"
#include "ipro6m_cam.h"

#define SNAP_W        320
#define SNAP_H        180
#define SNAP_Y0       30                      /* LCD row of the first picture line */
#define OV_HTS        1892
#define OV_VTS        740
#define OV_PLL_MULT   10
#define OV_PCLK_PER_MULT 2400000u            /* DVP PCLK = 24 MHz / 2 * mult * 2 / 5 / 2 */
#define REG_DLY       0xFFFF
#define REG_END       0x0000

static const uint8_t dvp_pins[11] = { 0, 1, 3, 10, 11, 12, 13, 14, 15, 16, 17 }; /* VS HS D0 D1 D2 D3 PCLK D4 D5 D6 D7 */

/* components/sensor/ov5640.c ov5640_default_regs (esp32-camera sensor_default_regs), LENC table left at power-on */
static const uint16_t ov_default[][2] = {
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
static const uint16_t ov_mode[][2] = {
    {0x501f, 0x00}, {0x4300, 0x30},                                       /* YUV422, YUYV */
    {0x3800, 0x00}, {0x3801, 0x00}, {0x3802, 0x00}, {0x3803, 0xfa},       /* window x 0, y 250 */
    {0x3804, 0x0a}, {0x3805, 0x3f}, {0x3806, 0x06}, {0x3807, 0xa9},       /* .. x 2623, y 1705 */
    {0x3808, SNAP_W >> 8}, {0x3809, SNAP_W & 0xff}, {0x380a, SNAP_H >> 8}, {0x380b, SNAP_H & 0xff},
    {0x380c, OV_HTS >> 8}, {0x380d, OV_HTS & 0xff}, {0x380e, OV_VTS >> 8}, {0x380f, OV_VTS & 0xff},
    {0x3810, 0x00}, {0x3811, 0x10}, {0x3812, 0x00}, {0x3813, 0x04},       /* ISP offset 16 / 4 */
    {0x3820, 0x01}, {0x3821, 0x01}, {0x4514, 0xaa}, {0x4520, 0x0b},       /* 2x binning */
    {0x3814, 0x31}, {0x3815, 0x31}, {0x3618, 0x00}, {0x3612, 0x29}, {0x3708, 0x64}, {0x3709, 0x52},
    {0x3039, 0x00}, {0x3034, 0x1a}, {0x3035, 0x11}, {0x3036, OV_PLL_MULT}, {0x3037, 0x02},
    {0x3108, 0x16}, {0x3824, 0x01}, {0x460c, 0x22}, {0x3103, 0x13},
    {REG_END, 0x00},
};

static volatile uint32_t s_ev[CAM_HAL_INT_ALL];
static volatile uint32_t s_size;
static volatile uint32_t s_t2, s_tn; /* tick of frame 2 and of the latest frame */
static void (*volatile s_frame_hook)(void); /* called from the CAM ISR on every complete frame (UVC) */

static void cam_cb(cam_out_frame_info_t info)
{
    if (info.event < CAM_HAL_INT_ALL) {
        s_ev[info.event]++;
    }
    if (info.event == CAM_HAL_INT_NORMAL) {
        s_size = info.out_size;
        s_tn = xTaskGetTickCountFromISR();
        if (s_ev[CAM_HAL_INT_NORMAL] == 2) {
            s_t2 = s_tn;
        }
        if (s_frame_hook != NULL) {
            s_frame_hook();
        }
    }
}

static int ov_table(const uint16_t (*t)[2])
{
    for (uint32_t i = 0; t[i][0] != REG_END; i++) {
        if (t[i][0] == REG_DLY) {
            vTaskDelay(pdMS_TO_TICKS(t[i][1]));
        } else if (ipro6m_sccb_wr16(t[i][0], (uint8_t)t[i][1]) != 0) {
            printf("[snap] SCCB write 0x%04x failed\r\n", t[i][0]);
            return -1;
        }
    }
    return 0;
}

static int ov_setup(const ipro6m_snap_opt_t *o)
{
    uint8_t isp = 0;
    int rc = 0;

    (void)ipro6m_sccb_wr16(0x3103, 0x11);
    (void)ipro6m_sccb_wr16(0x3008, 0x82);
    vTaskDelay(pdMS_TO_TICKS(100));
    if (ov_table(ov_default) != 0 || ov_table(ov_mode) != 0 || ipro6m_sccb_rd16(0x5001, &isp) != 0) {
        return -1;
    }
    rc |= ipro6m_sccb_wr16(0x5001, (uint8_t)(isp | 0x20)); /* ISP scaler on */
    rc |= ipro6m_sccb_wr16(0x3036, o->mult);                 /* PLL multiplier -> pixel rate */
    rc |= ipro6m_sccb_wr16(0x3824, o->pclk_div);             /* DVP PCLK divider (pclk manual, 0x460C[1]) */
    rc |= ipro6m_sccb_wr16(0x4740, o->pol);                  /* [5] PCLK, [1] HREF, [0] VSYNC polarity */
    rc |= ipro6m_sccb_wr16(0x503d, o->bars ? 0x80 : 0x00);   /* colour-bar test pattern */
    return rc ? -1 : 0;
}

static void dvp_pads(void)
{
    for (uint32_t i = 0; i < sizeof(dvp_pins); i++) {
        GLB_GPIO_Cfg_Type cfg = {
            .gpioPin = dvp_pins[i], .gpioFun = GPIO_FUN_CAM, .gpioMode = GPIO_MODE_AF, .pullType = GPIO_PULL_NONE,
            .drive = 0, .smtCtrl = 1, .outputMode = 0,
        };
        GLB_GPIO_Init(&cfg);
    }
    GLB_PER_Clock_UnGate(GLB_AHB_CLOCK_CAM | GLB_AHB_CLOCK_MM_MISC);
}

static void capture_cfg(cam_hal_cfg_t *cfg, uint8_t *buf, const ipro6m_snap_opt_t *o)
{
    memset(cfg, 0, sizeof(*cfg));
    cfg->cam_src = CAM_HAL_SRC_DVP_AS;
    cfg->in_size.width = SNAP_W;
    cfg->in_size.height = SNAP_H;
    cfg->src_cfg.dvp_input.hsync = o->hal_hlow ? CAM_HAL_DVP_ACTIVE_LOW : CAM_HAL_DVP_ACTIVE_HIGH;
    cfg->src_cfg.dvp_input.vsync = o->hal_vlow ? CAM_HAL_DVP_ACTIVE_LOW : CAM_HAL_DVP_ACTIVE_HIGH;
    cfg->src_cfg.dvp_input.order = CAM_HAL_DATA_BYTE_LOWER;
    cfg->src_cfg.dvp_input.pclk = OV_PCLK_PER_MULT * o->mult / o->pclk_div;
    cfg->src_cfg.dvp_input.totalHPixels = OV_HTS;
    cfg->output_cfg.format = CAM_HAL_OUT_FMT_YUYV;
    cfg->output_cfg.pp_num = 1;
    cfg->output_cfg.addr[0] = (uint32_t)buf;
    cfg->output_cfg.fr_ctrl.src_fps = 30;
    cfg->output_cfg.fr_ctrl.dst_fps = 30;
    cfg->output_cfg.out_crop.width = SNAP_W;
    cfg->output_cfg.out_crop.height = SNAP_H;
    cfg->out_callback = cam_cb;
}

/* hal_cam.c sizes the DVP_AS FIFO threshold and the timing-generator line length from the cam
 * clock. It used to read MCU_BCLK, which is 0 on IPRO6 (division by zero, TG line 946 cam clocks ->
 * HSYNC count errors and garbage); it now reads MCU_PBCLK. This re-program is still needed for the
 * tg_pct line-length override in the scaled modes. Same formulas as hal_cam.c (YUYV: 2 PCLK per pixel). */
static void dvp_as_fix(uint32_t cam_hz, uint32_t pclk_hz, uint32_t pix_hz, uint16_t tg_pct)
{
    const uint32_t in_px_hz = pclk_hz >> 1; /* YUYV: one pixel per 2 PCLK on the DVP */
    MM_MISC_DVP_AS_Cfg as = { .fifoThreshold = (uint16_t)((uint64_t)SNAP_W * (cam_hz - in_px_hz) / cam_hz + 10) };
    MM_MISC_DVP_AS_TG_Cfg tg = {
        .totalHPixels = (uint16_t)((uint64_t)OV_HTS * cam_hz / pix_hz * tg_pct / 100 + (OV_HTS >> 1)),
        .actStartPixel = 0, .actPixelWidth = SNAP_W, .actStartLine = 0, .actLineHeight = SNAP_H,
    };

    MM_MISC_Set_DVP_AS_TG_State(DISABLE);
    MM_MISC_Set_DVP_AS_TG_Cfg(&tg);
    MM_MISC_Set_DVP_AS_TG_State(ENABLE);
    MM_MISC_DVP_AS_Set_Cfg(&as);
    printf("[snap] DVP_AS fix: cam clk %lu Hz, FIFO threshold %u, TG line %u cam clocks (%u%% of a sensor line)\r\n",
           (unsigned long)cam_hz, as.fifoThreshold, tg.totalHPixels, tg_pct);
}

static int capture(uint8_t *buf, const ipro6m_snap_opt_t *o)
{
    cam_hal_cfg_t cfg;

    capture_cfg(&cfg, buf, o);
    memset((void *)s_ev, 0, sizeof(s_ev));
    s_size = 0;
    s_t2 = s_tn = 0;
    cam_init(&cfg);
    if (o->cam_mhz) {
        dvp_as_fix((uint32_t)o->cam_mhz * 1000000u, OV_PCLK_PER_MULT * o->mult / o->pclk_div, OV_PCLK_PER_MULT / 2 * o->mult, o->tg_pct);
    }
    cam_start();
    for (int t = 0; t < 80 && s_ev[CAM_HAL_INT_NORMAL] < 40; t++) { /* 40 frames (AEC settles, fps measured) or 8 s */
        vTaskDelay(pdMS_TO_TICKS(100));
        if (s_ev[CAM_HAL_INT_NORMAL] == 1) {
            (void)ipro6m_sccb_wr16(0x3618, 0x04); /* ov5640_streaming(): power-on values once frames flow */
            (void)ipro6m_sccb_wr16(0x3612, 0x4b);
        }
    }
    cam_deinit();
    if (s_ev[CAM_HAL_INT_NORMAL] > 3 && s_tn > s_t2) {
        uint32_t ms = (uint32_t)((s_tn - s_t2) * portTICK_PERIOD_MS);
        printf("[snap] measured %lu.%lu fps (%lu frames in %lu ms)\r\n", (unsigned long)((s_ev[CAM_HAL_INT_NORMAL] - 2) * 1000u / ms),
               (unsigned long)((s_ev[CAM_HAL_INT_NORMAL] - 2) * 10000u / ms % 10), (unsigned long)(s_ev[CAM_HAL_INT_NORMAL] - 2),
               (unsigned long)ms);
    }
    printf("[snap] frames %lu, FIFO overwrite %lu, VSYNC cnt err %lu, HSYNC cnt err %lu, last frame %lu bytes (expect %u)\r\n",
           (unsigned long)s_ev[CAM_HAL_INT_NORMAL], (unsigned long)s_ev[CAM_HAL_INT_FIFO_OVERWRITE],
           (unsigned long)s_ev[CAM_HAL_INT_VSYNC_CNT_ERROR], (unsigned long)s_ev[CAM_HAL_INT_HSYNC_CNT_ERROR],
           (unsigned long)s_size, SNAP_W * SNAP_H * 2);
    return s_ev[CAM_HAL_INT_NORMAL] ? 0 : -1;
}

static void check_lines(const uint8_t *buf, uint32_t n)
{
    uint8_t any1 = 0, all1 = 0xFF;
    uint32_t ysum = 0;

    for (uint32_t i = 0; i < n; i++) {
        any1 |= buf[i];
        all1 &= buf[i];
        if ((i & 1) == 0) {
            ysum += buf[i];
        }
    }
    printf("[snap] mean Y %lu; data bits seen 1: 0x%02x, always 1: 0x%02x ->", (unsigned long)(ysum / (n / 2)), any1, all1);
    for (int b = 0; b < 8; b++) {
        int stuck = !((any1 >> b) & 1) || ((all1 >> b) & 1);
        printf(" D%d %s", b, stuck ? "STUCK" : "ok");
    }
    printf("\r\n");
}

/* Y and U/V at the 8 bar centres of rows 20 / 90 / 160: colour bars give W Y C G M R B K, Y falling left to right */
static void profile(const uint8_t *buf)
{
    static const uint16_t rows[3] = { 20, 90, 160 };

    for (int r = 0; r < 3; r++) {
        const uint8_t *line = buf + (uint32_t)rows[r] * SNAP_W * 2;
        int falls = 0, prev = 256;
        printf("[snap] row %3u Y:", rows[r]);
        for (int b = 0; b < 8; b++) {
            const uint8_t *px = line + (uint32_t)(b * 40 + 20) * 2;
            printf(" %3u", px[0]);
            falls += (px[0] < prev);
            prev = px[0];
        }
        printf("  U/V(bar0,4):");
        for (int b = 0; b < 8; b += 4) {
            const uint8_t *px = line + (uint32_t)(b * 40 + 20) * 2;
            printf(" %u/%u", px[1], px[3]);
        }
        printf("  falling steps %d/8\r\n", falls);
    }
}

static void coverage(const uint8_t *buf)
{
    int lit = 0, runs = 0, prev = 0;

    for (uint32_t row = 0; row < SNAP_H; row++) {
        const uint8_t *px = buf + row * SNAP_W * 2 + 20 * 2;
        int on = px[0] > 64;
        lit += on;
        runs += (on && !prev);
        prev = on;
    }
    printf("[snap] rows with picture at x=20: %d/%d in %d run(s)%s\r\n", lit, SNAP_H, runs,
           lit == SNAP_H ? " -> every line filled" : "");
}

static inline uint8_t clamp8(int v)
{
    return (uint8_t)(v < 0 ? 0 : (v > 255 ? 255 : v));
}

static void show(const uint8_t *yuyv)
{
    static uint32_t line[SNAP_W];

    for (uint16_t row = 0; row < SNAP_H; row++) {
        const uint8_t *p = yuyv + (uint32_t)row * SNAP_W * 2;
        for (uint16_t x = 0; x < SNAP_W; x += 2, p += 4) {
            int u = p[1] - 128, v = p[3] - 128;
            for (int k = 0; k < 2; k++) {
                int y = p[k * 2];
                line[x + k] = LCD_COLOR_RGB(clamp8(y + ((359 * v) >> 8)), clamp8(y - ((88 * u + 183 * v) >> 8)),
                                            clamp8(y + ((454 * u) >> 8)));
            }
        }
        lcd_draw_picture_blocking(0, SNAP_Y0 + row, SNAP_W - 1, SNAP_Y0 + row, line);
    }
}

static int snap_prepare(const ipro6m_snap_opt_t *o)
{
    uint8_t id_h = 0, id_l = 0;

    lcd_init();                  /* resets the camera too (shared GPIO9): do it first */
    ili9341_dbi_backlight(1);
    lcd_clear(LCD_COLOR_RGB(0, 0, 0));
    ipro6m_cam_bus_up(0);
    if (ipro6m_sccb_rd16(0x300A, &id_h) != 0 || ipro6m_sccb_rd16(0x300B, &id_l) != 0 || id_h != 0x56 || id_l != 0x40) {
        printf("[snap] OV5640 not found (SW_CAM on CAM?)\r\n");
        return -1;
    }
    dvp_pads();
    if (ov_setup(o) != 0) {
        return -1;
    }
    printf("[snap] OV5640 YUYV %dx%d, PLL x%u, pclk div %u -> DVP PCLK %lu Hz, 0x4740=0x%02x, bars %u, hal hs/vs %s/%s; cam clk %lu Hz; heap %lu\r\n",
           SNAP_W, SNAP_H, o->mult, o->pclk_div, (unsigned long)(OV_PCLK_PER_MULT * o->mult / o->pclk_div), o->pol, o->bars,
           o->hal_hlow ? "low" : "high", o->hal_vlow ? "low" : "high",
           (unsigned long)Clock_System_Clock_Get(DRV_SYSTEM_CLOCK_MCU_BCLK), (unsigned long)xPortGetFreeHeapSize());
    printf("[snap] clock query: root %lu cpu %lu bclk %lu pbclk %lu xclk %lu Hz\r\n",
           (unsigned long)Clock_System_Clock_Get(DRV_SYSTEM_CLOCK_MCU_ROOT_CLK),
           (unsigned long)Clock_System_Clock_Get(DRV_SYSTEM_CLOCK_MCU_CLK),
           (unsigned long)Clock_System_Clock_Get(DRV_SYSTEM_CLOCK_MCU_BCLK),
           (unsigned long)Clock_System_Clock_Get(DRV_SYSTEM_CLOCK_MCU_PBCLK),
           (unsigned long)Clock_System_Clock_Get(DRV_SYSTEM_CLOCK_XCLK));
    return 0;
}

int ipro6m_cam_snap(const ipro6m_snap_opt_t *o)
{
    const uint32_t bytes = SNAP_W * SNAP_H * 2;

    if (snap_prepare(o) != 0) {
        return -1;
    }
    uint8_t *buf = pvPortMalloc(bytes);
    if (buf == NULL) {
        printf("[snap] no memory for %lu bytes\r\n", (unsigned long)bytes);
        return -1;
    }
    memset(buf, 0, bytes);
    L1C_DCACHE_CLEAN_RANGE((unsigned long)buf, bytes);
    int rc = capture(buf, o);
    if (rc == 0) {
        L1C_DCACHE_INVALID_RANGE((unsigned long)buf, bytes);
        check_lines(buf, bytes);
        profile(buf);
        coverage(buf);
        show(buf);
        printf("[snap] picture drawn at LCD rows %d..%d\r\n", SNAP_Y0, SNAP_Y0 + SNAP_H - 1);
    }
    vPortFree(buf);
    return rc;
}

/* ---- continuous capture into one buffer, for the UVC stream (ipro6m_uvc.c) ---- */

int ipro6m_cam_stream_start(const ipro6m_snap_opt_t *o, uint8_t *buf, void (*frame_hook)(void))
{
    cam_hal_cfg_t cfg;
    uint8_t id_h = 0, id_l = 0;

    ipro6m_cam_bus_up(0);
    if (ipro6m_sccb_rd16(0x300A, &id_h) != 0 || ipro6m_sccb_rd16(0x300B, &id_l) != 0 || id_h != 0x56 || id_l != 0x40) {
        printf("[cam] OV5640 not found (SW_CAM on CAM?)\r\n");
        return -1;
    }
    dvp_pads();
    if (ov_setup(o) != 0) {
        return -1;
    }
    capture_cfg(&cfg, buf, o);
    memset((void *)s_ev, 0, sizeof(s_ev));
    s_frame_hook = frame_hook;
    cam_init(&cfg);
    if (o->cam_mhz) {
        dvp_as_fix((uint32_t)o->cam_mhz * 1000000u, OV_PCLK_PER_MULT * o->mult / o->pclk_div, OV_PCLK_PER_MULT / 2 * o->mult, o->tg_pct);
    }
    cam_start();
    return 0;
}

void ipro6m_cam_after_first_frame(void)
{
    (void)ipro6m_sccb_wr16(0x3618, 0x04); /* ov5640_streaming(): power-on values once frames flow */
    (void)ipro6m_sccb_wr16(0x3612, 0x4b);
}

void ipro6m_cam_stats(uint32_t *frames, uint32_t *errors)
{
    *frames = s_ev[CAM_HAL_INT_NORMAL];
    *errors = s_ev[CAM_HAL_INT_FIFO_OVERWRITE] + s_ev[CAM_HAL_INT_VSYNC_CNT_ERROR] + s_ev[CAM_HAL_INT_HSYNC_CNT_ERROR];
}

#endif /* LCD_DBI_ILI9341 */
