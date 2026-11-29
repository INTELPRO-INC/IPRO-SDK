/**
 * @file ipro6m_cam_test.c
 * @brief `cam5640` shell command: IPRO6M EVK V1.0 camera bring-up.
 *
 *   cam5640 id [reset]   XCLK 24 MHz on GPIO8, PWDN (GPIO20) low, optional RESET pulse (GPIO9, also resets
 *                        the LCD), I2C0 on GPIO18 SCL / GPIO19 SDA, bus scan, OV5640 chip ID (0x300A/0x300B)
 *   cam5640 snap [mult] [0x4740] [bars] [hs_low] [vs_low]
 *                        LCD init, OV5640 320x180 YUYV, one DVP2 frame, data-line check, bar profile, picture
 *
 * SW_CAM must be on CAM: it powers the camera LDOs and switches the four TMUX1574 to J_CAM.
 * Lives in lcd/ so it builds with the IPRO6M EVK LCD test set (CONFIG_DEMO_LCD_ILI9341_DBI).
 *
 * Copyright (c) 2026 IntelPro team
 * SPDX-License-Identifier: Apache-2.0
 */

#include "lcd.h"

#if defined(LCD_DBI_ILI9341)

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "shell.h"
#include "FreeRTOS.h"
#include "task.h"
#include "drv_glb.h"
#include "hal_i2c.h"
#include "ipro6m_cam.h"

#define CAM_XCLK_PIN   8
#define CAM_RST_PIN    9  /* LCD_CAM_RST, shared with the LCD */
#define CAM_SCL_PIN    18
#define CAM_SDA_PIN    19
#define CAM_PWDN_PIN   20 /* high = power down, 10k pull-up to CAM_2V8 */
#define CFG_ADDR(p)    (GLB_BASE + 0x8C4 + 4 * (uint32_t)(p))
#define CFG_O          (1u << 24)

static void pad_cfg(uint8_t pin, uint8_t fun, uint8_t mode, uint8_t pull)
{
    GLB_GPIO_Cfg_Type cfg = {
        .gpioPin = pin, .gpioFun = fun, .gpioMode = mode, .pullType = pull,
        .drive = 0, .smtCtrl = 1, .outputMode = 0,
    };
    GLB_GPIO_Init(&cfg);
}

static void pad_out(uint8_t pin, int level)
{
    pad_cfg(pin, GPIO_FUN_GPIO, GPIO_MODE_OUTPUT, GPIO_PULL_NONE);
    uint32_t v = readl(CFG_ADDR(pin));
    writel(level ? (v | CFG_O) : (v & ~CFG_O), CFG_ADDR(pin));
}

static void cam_xclk_on(void)
{
    GLB_Set_CAM_CLK(ENABLE, GLB_CAM_CLK_WIFIPLL_96M, 3); /* 96 / (3 + 1) = 24 MHz */
    GLB_Set_Chip_Clock_Out0_Sel(GLB_CHIP_CLK_OUT_0_CAM_REF_CLK);
    pad_cfg(CAM_XCLK_PIN, GPIO_FUN_CLOCK_OUT, GPIO_MODE_AF, GPIO_PULL_NONE);
    printf("[cam] XCLK GPIO%d cfg 0x%08lx (cam_ref_clk 96M/4)\r\n", CAM_XCLK_PIN, (unsigned long)readl(CFG_ADDR(CAM_XCLK_PIN)));
}

static void cam_i2c_on(void)
{
    GLB_PER_Clock_UnGate(GLB_AHB_CLOCK_I2C);
    pad_cfg(CAM_SCL_PIN, GPIO_FUN_I2C0, GPIO_MODE_AF, GPIO_PULL_UP);
    pad_cfg(CAM_SDA_PIN, GPIO_FUN_I2C0, GPIO_MODE_AF, GPIO_PULL_UP);
    i2c_init(I2C0_INDEX);
    printf("[cam] I2C0 SCL GPIO%d cfg 0x%08lx, SDA GPIO%d cfg 0x%08lx\r\n", CAM_SCL_PIN,
           (unsigned long)readl(CFG_ADDR(CAM_SCL_PIN)), CAM_SDA_PIN, (unsigned long)readl(CFG_ADDR(CAM_SDA_PIN)));
}

void ipro6m_cam_bus_up(int do_reset)
{
    cam_xclk_on();
    pad_out(CAM_PWDN_PIN, 0);
    vTaskDelay(pdMS_TO_TICKS(5));
    if (do_reset) {
        pad_out(CAM_RST_PIN, 0);
        vTaskDelay(pdMS_TO_TICKS(5));
        printf("[cam] RESET pulsed (the LCD is reset too)\r\n");
    }
    pad_out(CAM_RST_PIN, 1);
    vTaskDelay(pdMS_TO_TICKS(30));
    printf("[cam] PWDN GPIO%d cfg 0x%08lx, RESET GPIO%d cfg 0x%08lx\r\n", CAM_PWDN_PIN,
           (unsigned long)readl(CFG_ADDR(CAM_PWDN_PIN)), CAM_RST_PIN, (unsigned long)readl(CFG_ADDR(CAM_RST_PIN)));
    cam_i2c_on();
}

static int sccb_xfer(uint16_t reg, uint8_t *val, uint16_t rw)
{
    i2c_msg_t msg = {
        .slaveaddr = IPRO6M_OV5640_ADDR,
        .subaddr = (uint32_t)((reg >> 8) | ((reg & 0xFFu) << 8)), /* high byte first on the wire */
        .flags = SUB_ADDR_2BYTE | rw,
        .len = 1,
        .buf = val,
    };
    return i2c_transfer(I2C0_INDEX, &msg, 1);
}

int ipro6m_sccb_rd16(uint16_t reg, uint8_t *val)
{
    return sccb_xfer(reg, val, I2C_RD);
}

int ipro6m_sccb_wr16(uint16_t reg, uint8_t val)
{
    return sccb_xfer(reg, &val, I2C_WR);
}

static void i2c_scan(void)
{
    char line[96];
    int n = 0;

    line[0] = '\0';
    for (uint8_t a = 0x08; a < 0x78; a++) {
        uint8_t v;
        i2c_msg_t msg = { .slaveaddr = a, .subaddr = 0, .flags = SUB_ADDR_1BYTE | I2C_RD, .len = 1, .buf = &v };
        if (i2c_transfer(I2C0_INDEX, &msg, 1) == 0 && n < 16) {
            snprintf(line + strlen(line), sizeof(line) - strlen(line), " 0x%02x", a);
            n++;
        }
    }
    printf("[cam] I2C0 scan: %d device(s):%s\r\n", n, n ? line : " none");
}

static void cam_id(int do_reset)
{
    uint8_t hi = 0, lo = 0;

    ipro6m_cam_bus_up(do_reset);
    i2c_scan();
    int rh = ipro6m_sccb_rd16(0x300A, &hi);
    int rl = ipro6m_sccb_rd16(0x300B, &lo);
    printf("[cam] OV5640 @0x%02x chip ID 0x%02x%02x (rd %d/%d) -> %s\r\n", IPRO6M_OV5640_ADDR, hi, lo, rh, rl,
           (rh == 0 && rl == 0 && hi == 0x56 && lo == 0x40) ? "OK" : "NOT FOUND");
}

static int cmd_cam5640(int argc, char **argv)
{
    if (argc >= 2 && strcmp(argv[1], "id") == 0) {
        cam_id(argc > 2 && strcmp(argv[2], "reset") == 0);
    } else if (argc >= 2 && strcmp(argv[1], "snap") == 0) {
        ipro6m_snap_opt_t o = {
            .mult = argc > 2 ? (uint8_t)strtoul(argv[2], NULL, 0) : 10,
            .pol = argc > 3 ? (uint8_t)strtoul(argv[3], NULL, 0) : 0x21,
            .bars = argc > 4 ? (uint8_t)strtoul(argv[4], NULL, 0) : 0,
            .hal_hlow = argc > 5 ? (uint8_t)strtoul(argv[5], NULL, 0) : 0,
            .hal_vlow = argc > 6 ? (uint8_t)strtoul(argv[6], NULL, 0) : 0,
            .cam_mhz = argc > 7 ? (uint8_t)strtoul(argv[7], NULL, 0) : 80,
            .tg_pct = argc > 8 ? (uint16_t)strtoul(argv[8], NULL, 0) : 400, /* 720 -> 180 lines: one output line per 4 */
            .pclk_div = argc > 9 ? (uint8_t)strtoul(argv[9], NULL, 0) : 1,
        };
        if (o.pclk_div == 0) {
            o.pclk_div = 1;
        }
        ipro6m_cam_snap(&o);
    } else {
        printf("usage: cam5640 id [reset] | cam5640 snap [mult 10] [0x4740 0x21] [bars 0] [hs_low 0] [vs_low 0] [cam_mhz 80] [tg_pct 400] [pclk_div 1]\r\n");
    }
    return 0;
}

SHELL_CMD_EXPORT_ALIAS(cmd_cam5640, cam5640, IPRO6M EVK camera bring-up: cam5640 id [reset] | snap [mult pol bars hs_low vs_low]);

#endif /* LCD_DBI_ILI9341 */
