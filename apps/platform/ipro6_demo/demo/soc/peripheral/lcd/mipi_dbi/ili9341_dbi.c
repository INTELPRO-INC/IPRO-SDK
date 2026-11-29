/**
 * @file ili9341_dbi.c
 * @brief ILI9341 (240x320) on the IPRO6 DBI Type C 4-wire interface. See ili9341_dbi.h.
 *
 * DBI / DMA handling follows ili9488_dbi.c (RGB666 pixels from an NRGB 888 FIFO, one DMA channel);
 * the init sequence is the one apps/ai/ipro_reef_voice_panel drives this module with, in 18-bit mode.
 * Pad cfg registers are addressed from GLB_BASE (0x30000000 on IPRO6).
 *
 * Copyright (c) 2026 IntelPro team
 * SPDX-License-Identifier: Apache-2.0
 */

#include "../lcd.h"
#include "platform_common.h"

#if defined(LCD_DBI_ILI9341)

#include "ili9341_dbi.h"
#include "hal_dma.h"
#include "hal_gpio.h"
#include "drv_dbi.h"
#include "drv_dma.h"
#include "drv_glb.h"

#define ILI9341_DBI_DMA_ID    DMA0_ID
#define ILI9341_DBI_DMA_INDEX DMA0_CH0_INDEX
#define GLB_GPIO_CFG_ADDR(p)  (GLB_BASE + 0x8C4 + 4 * (uint32_t)(p))
#define GLB_GPIO_CFG_OE       (1u << 6)
#define GLB_GPIO_CFG_O        (1u << 24) /* output level in normal (mode 0) output */

typedef void (*ili9341_dbi_callback)(void);
static volatile ili9341_dbi_callback ili9341_dbi_async_callback = NULL;
static volatile bool ili9341_dbi_sync_flush_flag = false;
static void ili9341_dbi_dma_flush_callback(void *arg, uint32_t event);

static dma_device_t g_dma_dev = {
    .id = ILI9341_DBI_DMA_ID,
    .ch = ILI9341_DBI_DMA_INDEX,
    .transfer_mode = DMA_LLI_ONCE_MODE,
    .direction = DMA_MEMORY_TO_PERIPH,
    .src_req = DMA_REQUEST_NONE,
    .dst_req = DMA_REQUEST_DBI_TX,
    .src_addr_inc = DMA_ADDR_INCREMENT_ENABLE,
    .dst_addr_inc = DMA_ADDR_INCREMENT_DISABLE,
    .src_burst_size = DMA_BURST_INCR1,
    .dst_burst_size = DMA_BURST_INCR1,
    .src_width = DMA_TRANSFER_WIDTH_32BIT,
    .dst_width = DMA_TRANSFER_WIDTH_32BIT,
    .lli_cfg = NULL,
    .callback = ili9341_dbi_dma_flush_callback,
};

static DBI_CFG_Type dbi_cfg;
static DBI_Period_CFG_Type period_hs;
static DBI_Period_CFG_Type period_ls;

static uint8_t s_hs_len = ILI9341_DBI_HS_LEN_DEFAULT;
static uint8_t s_ls_len = ILI9341_DBI_LS_LEN_DEFAULT;
static uint8_t s_madctl = ILI9341_DBI_MADCTL_DEFAULT;
static uint8_t s_cpha;
static uint8_t s_cpol;

/* apps/ai/ipro_reef_voice_panel/src/lcd_spi.c ILI9341_INIT, pixel format changed to 18 bits */
static const ili9341_dbi_init_cmd_t ili9341_dbi_init_cmds[] = {
    { 0x01, NULL, 0 },   /* software reset */
    { 0xFF, NULL, 10 },
    { 0x11, NULL, 0 },   /* sleep out */
    { 0xFF, NULL, 120 },
    { 0xCF, "\x00\xC1\x30", 3 },
    { 0xED, "\x64\x03\x12\x81", 4 },
    { 0xE8, "\x85\x00\x78", 3 },
    { 0xCB, "\x39\x2C\x00\x34\x02", 5 },
    { 0xF7, "\x20", 1 },
    { 0xEA, "\x00\x00", 2 },
    { 0xC0, "\x23", 1 },         /* power control 1 */
    { 0xC1, "\x10", 1 },         /* power control 2 */
    { 0xC5, "\x3E\x28", 2 },     /* VCOM control 1 */
    { 0xC7, "\x86", 1 },         /* VCOM control 2 */
    { 0x3A, "\x66", 1 },         /* 18 bits a pixel (RGB666 DBI path) */
    { 0xB1, "\x00\x18", 2 },     /* frame rate */
    { 0xB6, "\x08\x82\x27", 3 }, /* display function control */
    { 0xF2, "\x00", 1 },
    { 0x26, "\x01", 1 },         /* gamma curve 1 */
    { 0xE0, "\x0F\x31\x2B\x0C\x0E\x08\x4E\xF1\x37\x07\x10\x03\x0E\x09\x00", 15 },
    { 0xE1, "\x00\x0E\x14\x03\x11\x07\x31\xC1\x48\x08\x0F\x0C\x31\x36\x0F", 15 },
};

static void ili9341_dbi_dma_flush_callback(void *arg, uint32_t event)
{
    (void)arg;
    (void)event;
    if (ili9341_dbi_sync_flush_flag) {
        ili9341_dbi_sync_flush_flag = false;
        return;
    }
    while (lcd_draw_is_busy()) {
    }
    if (ili9341_dbi_async_callback != NULL) {
        ili9341_dbi_async_callback();
    }
}

void ili9341_dbi_async_callback_register(void (*callback)(void))
{
    ili9341_dbi_async_callback = callback;
}

void ili9341_dbi_config(uint8_t hs_len, uint8_t ls_len, uint8_t madctl)
{
    s_hs_len = hs_len;
    s_ls_len = ls_len;
    s_madctl = madctl;
}

void ili9341_dbi_config_clk(uint8_t cpha, uint8_t cpol)
{
    s_cpha = cpha ? 1 : 0;
    s_cpol = cpol ? 1 : 0;
}

/* Plain GPIO output with the level in the pad's own output bit. Not gpio_set_mode()/gpio_write():
 * GLB_GPIO_Write() refuses pins that GLB_GPIO_Pad_LeadOut_Sts() calls not bonded out, and it decides
 * the package from eFuse device_info (EF_WIFI_MAC_HIGH bits 22-23). Unburnt on this IPRO6M sample
 * (0x3000C018 = 0x00001301) it reads as QFN40, which has no GPIO4-9 / 18-19 / 23-26, so
 * gpio_write(9 or 24) silently does nothing (seen 2026-11-25 and 11-26). */
static void ili9341_dbi_pad_out(uint8_t pin, int level)
{
    GLB_GPIO_Cfg_Type cfg = {
        .gpioPin = pin, .gpioFun = GPIO_FUN_GPIO, .gpioMode = GPIO_MODE_OUTPUT, .pullType = GPIO_PULL_NONE,
        .drive = 0, .smtCtrl = 1, .outputMode = 0,
    };
    GLB_GPIO_Init(&cfg);
    uint32_t v = readl(GLB_GPIO_CFG_ADDR(pin));
    v = level ? (v | GLB_GPIO_CFG_O) : (v & ~GLB_GPIO_CFG_O);
    writel(v, GLB_GPIO_CFG_ADDR(pin));
}

void ili9341_dbi_backlight(int on)
{
    ili9341_dbi_pad_out(ILI9341_DBI_BL_PIN, on);
    printf("[ILI9341] backlight %s, GPIO%d cfg 0x%08lx\r\n", on ? "on" : "off", ILI9341_DBI_BL_PIN,
           (unsigned long)readl(GLB_GPIO_CFG_ADDR(ILI9341_DBI_BL_PIN)));
}

static void ili9341_dbi_init_gpio(void)
{
    static const uint8_t pins[4] = { ILI9341_DBI_SCL_PIN, ILI9341_DBI_CS_PIN, ILI9341_DBI_SDA_PIN, ILI9341_DBI_DC_PIN };
    GLB_GPIO_Cfg_Type cfg = {
        .gpioFun = GPIO_FUN_DBI_C, .gpioMode = GPIO_MODE_AF, .pullType = GPIO_PULL_NONE,
        .drive = 0, .smtCtrl = 1, .outputMode = 0,
    };

    for (uint32_t i = 0; i < sizeof(pins); i++) {
        cfg.gpioPin = pins[i];
        GLB_GPIO_Init(&cfg);
        uint32_t v = readl(GLB_GPIO_CFG_ADDR(pins[i]));
        if (!(v & GLB_GPIO_CFG_OE)) {
            writel(v | GLB_GPIO_CFG_OE, GLB_GPIO_CFG_ADDR(pins[i]));
        }
        printf("[ILI9341] GPIO%u cfg 0x%08lx\r\n", (unsigned)pins[i],
               (unsigned long)readl(GLB_GPIO_CFG_ADDR(pins[i])));
    }
}

static void ili9341_dbi_hw_reset(void)
{
    ili9341_dbi_pad_out(ILI9341_DBI_RST_PIN, 1);
    arch_delay_ms(5);
    ili9341_dbi_pad_out(ILI9341_DBI_RST_PIN, 0);
    arch_delay_ms(10);
    ili9341_dbi_pad_out(ILI9341_DBI_RST_PIN, 1);
    arch_delay_ms(150);
}

static void ili9341_dbi_set_periods(void)
{
    period_hs.startLen = s_hs_len;
    period_hs.dataPhase0Len = s_hs_len;
    period_hs.dataPhase1Len = s_hs_len;
    period_hs.intervalLen = s_hs_len;
    period_ls.startLen = s_ls_len;
    period_ls.dataPhase0Len = s_ls_len;
    period_ls.dataPhase1Len = s_ls_len;
    period_ls.intervalLen = s_ls_len;
}

static void ili9341_dbi_peripheral_init(void)
{
    ili9341_dbi_init_gpio();
    ili9341_dbi_set_periods();

    dbi_cfg.mode = DBI_TYPE_C_4_WIRE;
    dbi_cfg.continueEn = ENABLE;
    dbi_cfg.dummyEn = DISABLE;
    dbi_cfg.dummyCnt = 0;
    dbi_cfg.clkPhase = s_cpha;
    dbi_cfg.clkPolarity = s_cpol;
    dbi_cfg.period = period_ls; /* commands go out at the low speed */
    dbi_cfg.CSStretchMode = DBI_CS_STRETCHMODE_DISABLE;
    dbi_cfg.pixelFormat = DBI_PIXEL_RGB666;
    dbi_cfg.fifoFormat = DBI_FIFO_888_NRGB;

    DBI_Init(&dbi_cfg);
    DBI_SetTxFifoThreshold(3);

    dma_setConfig(&g_dma_dev);
    dma_init(g_dma_dev.id, g_dma_dev.ch);
    dma_ioctl(g_dma_dev.id, g_dma_dev.ch, DMA_CTRL_SET_INT, NULL);
}

static void ili9341_dbi_send_cmd(uint8_t cmd, const uint8_t *data, uint8_t len)
{
    DBI_SetPhaseState(ENABLE, DISABLE);
    DBI_SendCmdWithNormalData(cmd, 0, NULL);
    DBI_SetPhaseState(DISABLE, ENABLE);
    for (uint8_t j = 0; j < len; j++) {
        DBI_SendCmdWithNormalData(0xFF, 1, (uint8_t *)&data[j]);
    }
    DBI_SetPhaseState(ENABLE, ENABLE);
}

int ili9341_dbi_draw_is_busy(void)
{
    if (dma_channel_check_busy(g_dma_dev.id, g_dma_dev.ch)) {
        return 1;
    }
    while (DBI_GetBusBusyStatus()) {
    }
    DBI_SetDMA(DISABLE);
    DBI_IntClear();
    DBI_SetPeriod(&period_ls);
    return 0;
}

int ili9341_dbi_init(void)
{
    /* div 3 = 40 MHz DBI clock, the speed this driver was verified at: until GLB_DBI_CFG0_OFFSET was
     * corrected (0x1F0 -> 0x1E0) this call did nothing and the reset value 0x103 applied */
    GLB_Set_DBI_CLK(ENABLE, GLB_DBI_CLK_MCU_MUXPLL_160M, 3);
    ili9341_dbi_hw_reset();
    ili9341_dbi_peripheral_init();

    for (uint32_t i = 0; i < sizeof(ili9341_dbi_init_cmds) / sizeof(ili9341_dbi_init_cmds[0]); i++) {
        const ili9341_dbi_init_cmd_t *c = &ili9341_dbi_init_cmds[i];
        if (c->cmd == 0xFF) {
            arch_delay_ms(c->databytes);
        } else {
            ili9341_dbi_send_cmd(c->cmd, (const uint8_t *)c->data, c->databytes);
        }
    }
    ili9341_dbi_send_cmd(0x36, &s_madctl, 1); /* memory access control */
    ili9341_dbi_send_cmd(0x29, NULL, 0);      /* display on */
    arch_delay_ms(20);
    printf("[ILI9341] init done: SCL hs len %u ls len %u (~20/(len+1) MHz), CPHA %u CPOL %u, MADCTL 0x%02x, %dx%d\r\n",
           (unsigned)s_hs_len, (unsigned)s_ls_len, (unsigned)s_cpha, (unsigned)s_cpol, (unsigned)s_madctl,
           ILI9341_DBI_W, ILI9341_DBI_H);
    printf("[ILI9341] GPIO9 (RESET) cfg 0x%08lx\r\n", (unsigned long)readl(GLB_GPIO_CFG_ADDR(ILI9341_DBI_RST_PIN)));
    return 0;
}

/* ---- bit-banged SPI on the same four pads (no DBI): wiring / panel check ---- */

static inline void bb_pin(uint8_t pin, int level)
{
    uint32_t a = GLB_GPIO_CFG_ADDR(pin);
    uint32_t v = readl(a);
    writel(level ? (v | GLB_GPIO_CFG_O) : (v & ~GLB_GPIO_CFG_O), a);
}

static void bb_byte(uint8_t b)
{
    for (int i = 7; i >= 0; i--) {
        bb_pin(ILI9341_DBI_SDA_PIN, (b >> i) & 1);
        bb_pin(ILI9341_DBI_SCL_PIN, 1); /* the panel samples on the rising edge (mode 0) */
        bb_pin(ILI9341_DBI_SCL_PIN, 0);
    }
}

static void bb_cmd(uint8_t cmd, const uint8_t *data, uint8_t len)
{
    bb_pin(ILI9341_DBI_CS_PIN, 0);
    bb_pin(ILI9341_DBI_DC_PIN, 0);
    bb_byte(cmd);
    bb_pin(ILI9341_DBI_DC_PIN, 1);
    for (uint8_t j = 0; j < len; j++) {
        bb_byte(data[j]);
    }
    bb_pin(ILI9341_DBI_CS_PIN, 1);
}

static void bb_fill(uint16_t x1, uint16_t y1, uint16_t x2, uint16_t y2, uint16_t rgb565)
{
    const uint8_t ca[4] = { (uint8_t)(x1 >> 8), (uint8_t)x1, (uint8_t)(x2 >> 8), (uint8_t)x2 };
    const uint8_t pa[4] = { (uint8_t)(y1 >> 8), (uint8_t)y1, (uint8_t)(y2 >> 8), (uint8_t)y2 };
    uint32_t n = (uint32_t)(x2 - x1 + 1) * (uint32_t)(y2 - y1 + 1);

    bb_cmd(0x2A, ca, 4);
    bb_cmd(0x2B, pa, 4);
    bb_pin(ILI9341_DBI_CS_PIN, 0);
    bb_pin(ILI9341_DBI_DC_PIN, 0);
    bb_byte(0x2C);
    bb_pin(ILI9341_DBI_DC_PIN, 1);
    while (n--) {
        bb_byte((uint8_t)(rgb565 >> 8));
        bb_byte((uint8_t)rgb565);
    }
    bb_pin(ILI9341_DBI_CS_PIN, 1);
}

/* Red screen, green box top-left, blue box bottom-right: proves wiring, reset and the panel without the DBI block. */
void ili9341_dbi_bitbang_test(void)
{
    static const uint8_t pins[4] = { ILI9341_DBI_SCL_PIN, ILI9341_DBI_CS_PIN, ILI9341_DBI_SDA_PIN, ILI9341_DBI_DC_PIN };
    const uint8_t px565 = 0x55;

    for (uint32_t i = 0; i < sizeof(pins); i++) {
        ili9341_dbi_pad_out(pins[i], pins[i] == ILI9341_DBI_CS_PIN ? 1 : 0);
    }
    ili9341_dbi_hw_reset();
    for (uint32_t i = 0; i < sizeof(ili9341_dbi_init_cmds) / sizeof(ili9341_dbi_init_cmds[0]); i++) {
        const ili9341_dbi_init_cmd_t *c = &ili9341_dbi_init_cmds[i];
        if (c->cmd == 0xFF) {
            arch_delay_ms(c->databytes);
        } else {
            bb_cmd(c->cmd, (const uint8_t *)c->data, c->databytes);
        }
    }
    bb_cmd(0x3A, &px565, 1); /* 16 bits a pixel for the bit-banged fill */
    bb_cmd(0x36, &s_madctl, 1);
    bb_cmd(0x29, NULL, 0);
    arch_delay_ms(20);
    bb_fill(0, 0, ILI9341_DBI_W - 1, ILI9341_DBI_H - 1, 0xF800);
    bb_fill(10, 10, 109, 89, 0x07E0);
    bb_fill(ILI9341_DBI_W - 110, ILI9341_DBI_H - 90, ILI9341_DBI_W - 11, ILI9341_DBI_H - 11, 0x001F);
    printf("[ILI9341] bit-bang test done: expect RED screen, GREEN box top-left, BLUE box bottom-right\r\n");
    printf("[ILI9341] (pads are GPIO now: run `lcd9341 init` to go back to DBI)\r\n");
}

int ili9341_dbi_set_dir(uint8_t dir, uint8_t mir_flag)
{
    static const uint8_t madctl[4][2] = { { 0x08, 0x48 }, { 0x68, 0x28 }, { 0xC8, 0x88 }, { 0xA8, 0xE8 } };
    if (dir > 3) {
        return -1;
    }
    uint8_t param = madctl[dir][mir_flag ? 1 : 0];
    ili9341_dbi_send_cmd(0x36, &param, 1);
    return dir;
}

void ili9341_dbi_set_draw_window(uint16_t x1, uint16_t y1, uint16_t x2, uint16_t y2)
{
    uint8_t param[4];

    param[0] = (y1 >> 8) & 0xFF;
    param[1] = y1 & 0xFF;
    param[2] = (y2 >> 8) & 0xFF;
    param[3] = y2 & 0xFF;
    DBI_SetPhaseState(ENABLE, ENABLE);
    DBI_SendCmdWithNormalData(0x2B, 4, param);

    param[0] = (x1 >> 8) & 0xFF;
    param[1] = x1 & 0xFF;
    param[2] = (x2 >> 8) & 0xFF;
    param[3] = x2 & 0xFF;
    DBI_SendCmdWithNormalData(0x2A, 4, param);
}

void ili9341_dbi_draw_point(uint16_t x, uint16_t y, ili9341_dbi_color_t color)
{
    ili9341_dbi_set_draw_window(x, y, x, y);
    DBI_SetCommand(0x2C);
    DBI_SetPhaseState(ENABLE, ENABLE);
    DBI_SendCmdWithPixelData(0x2C, 1, (uint32_t *)(&color));
}

/* Start a DMA write of pixel data to 0x2C; src_inc 0 repeats one 32-bit word (a fill). */
static void ili9341_dbi_start_dma(uint16_t x1, uint16_t y1, uint16_t x2, uint16_t y2, const void *src, int src_inc)
{
    uint32_t count = (uint32_t)(x2 - x1 + 1) * (uint32_t)(y2 - y1 + 1);
    uint32_t bytes = count << 2;

    ili9341_dbi_set_draw_window(x1, y1, x2, y2);
    DBI_Disable();
    DBI_SetPeriod(&period_hs);
    DBI_TxFifoClear();
    DBI_IntClear();
    DBI_SetCommand(0x2C);
    DBI_SetPhaseState(ENABLE, ENABLE);
    DBI_SetDataTypeAndCount(DBI_DATA_PIXEL, count);

    dma_close(g_dma_dev.id, g_dma_dev.ch);
    g_dma_dev.src_addr_inc = src_inc ? DMA_ADDR_INCREMENT_ENABLE : DMA_ADDR_INCREMENT_DISABLE;
    dma_setConfig(&g_dma_dev);
    dma_init(g_dma_dev.id, g_dma_dev.ch);
    dma_ioctl(g_dma_dev.id, g_dma_dev.ch, DMA_CTRL_SET_INT, NULL);
    L1C_DCACHE_CLEAN_RANGE((unsigned long)src, src_inc ? bytes : 4);
    dma_reload(g_dma_dev.id, g_dma_dev.ch, (uint32_t)src, (uint32_t)DMA_ADDR_DBI_TDR, bytes, NULL);
    DBI_SetDMA(ENABLE);
    dma_channel_start(g_dma_dev.id, g_dma_dev.ch);
    DBI_Enable();
}

void ili9341_dbi_draw_area(uint16_t x1, uint16_t y1, uint16_t x2, uint16_t y2, ili9341_dbi_color_t color)
{
    static uint32_t color_src;

    color_src = color;
    ili9341_dbi_sync_flush_flag = true;
    ili9341_dbi_start_dma(x1, y1, x2, y2, &color_src, 0);
    while (ili9341_dbi_draw_is_busy()) {
    }
    dma_close(g_dma_dev.id, g_dma_dev.ch);
}

void ili9341_dbi_draw_area_nonblocking(uint16_t x1, uint16_t y1, uint16_t x2, uint16_t y2, ili9341_dbi_color_t color)
{
    static uint32_t color_src; /* must outlive the call: the DMA reads it after we return */

    color_src = color;
    ili9341_dbi_start_dma(x1, y1, x2, y2, &color_src, 0);
}

void ili9341_dbi_draw_picture_nonblocking(uint16_t x1, uint16_t y1, uint16_t x2, uint16_t y2, ili9341_dbi_color_t *picture)
{
    ili9341_dbi_start_dma(x1, y1, x2, y2, picture, 1);
}

void ili9341_dbi_draw_picture_blocking(uint16_t x1, uint16_t y1, uint16_t x2, uint16_t y2, ili9341_dbi_color_t *picture)
{
    ili9341_dbi_sync_flush_flag = true;
    ili9341_dbi_draw_picture_nonblocking(x1, y1, x2, y2, picture);
    while (ili9341_dbi_draw_is_busy()) {
    }
}

#endif /* LCD_DBI_ILI9341 */
