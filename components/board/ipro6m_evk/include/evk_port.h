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
 * @file evk_port.h
 * @brief IPRO6M EVK V1.0 wiring: every pad the board library drives.
 *
 * From the V1.0 netlist (IPRO6M_EVK design.py) and the bring-up in apps/platform/ipro6_demo
 * (ipro/ipro_sdk!16). V1.0 has no IO expander, USB hub, touch controller in use or SD card: the
 * USB-host circuitry and the TCA9554 were removed in schematic V0.4.
 *
 *   LCD  2.8" ILI9341 240x320 on J_LCD14, DBI type C 4-wire: SCL 4, CS 5, SDA 6, DC 7;
 *        backlight GPIO24 (high = on), reset GPIO9 (shared with the camera)
 *   CAM  OV5640 on J_CAM, DVP2: VSYNC 0, HSYNC 1, D0 3, D1-D3 10-12, PCLK 13, D4-D7 14-17;
 *        XCLK GPIO8 (cam_ref_clk 96 MHz / 4), PWDN GPIO20 (high = power down), SCCB on I2C0 18/19.
 *        SW_CAM must be on CAM: it powers the camera LDOs and switches the TMUX1574 to J_CAM.
 *   KEYS SW1 BOOT GPIO2 (pressed = high, 20 k pull-down), SW3 USER GPIO21 (pressed = low, 10 k pull-up);
 *        SW2 is CHIP_EN (reset), not readable
 *   LED  LED2 blue on GPIO27 (high = on); it is also the ROM boot-log TX, so it flickers at reset
 */
#ifndef EVK_PORT_H
#define EVK_PORT_H

#include <stdint.h>

#define EVK_LCD_SCL_PIN   4
#define EVK_LCD_CS_PIN    5
#define EVK_LCD_SDA_PIN   6
#define EVK_LCD_DC_PIN    7
#define EVK_LCD_RST_PIN   9   /* LCD_CAM_RST: resetting the panel resets the camera too */
#define EVK_LCD_BL_PIN    24

#define EVK_CAM_XCLK_PIN  8
#define EVK_CAM_PWDN_PIN  20
#define EVK_CAM_SCL_PIN   18
#define EVK_CAM_SDA_PIN   19
#define EVK_CAM_SCCB_ADDR 0x3C

#define EVK_KEY_BOOT_PIN  2   /* pressed = high */
#define EVK_KEY_USER_PIN  21  /* pressed = low */
#define EVK_LED_PIN       27  /* high = on */

/* Pad helpers (evk.c). They program the GLB pad registers directly: GLB_GPIO_Write() refuses pads
 * that the eFuse package field (device_info) says are not bonded out, and an IPRO6M whose eFuse
 * still reads QFN40 would silently lose the LCD reset, the backlight and the camera control lines
 * (tracker/ipro6#75). evk_info_read() reports that case. */
void evk_pad_out(uint8_t pin, int level);
void evk_pad_in(uint8_t pin, int pull_up, int pull_down);
int  evk_pad_read(uint8_t pin);
/** Raw GLB pad config word (IE bit 0, PU 4, PD 5, OE 6, FUNC_SEL 8..12, O 24, I 28), for diagnostics. */
uint32_t evk_pad_cfg(uint8_t pin);
void evk_pad_cfg_set(uint8_t pin, uint32_t cfg);
#define EVK_PAD_COUNT 35 /* GPIO0..34 */
void evk_pad_func(uint8_t pin, uint8_t func, uint8_t mode, uint8_t pull);

#endif /* EVK_PORT_H */
