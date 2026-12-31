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
 * @file test_bsp_board.c
 * @brief On-board checks for three IPRO7 BSP fixes
 *
 * - AUADC: the AMIC PGA gain asked for with hal_auadc_set_analog_gain() is the
 *   one hal_auadc_amic_init() programs (register read-back), and the capture's
 *   noise floor moves with it.
 * - PWM: a PWM_INT_PRDE callback installed with PWM_Int_Callback_Install()
 *   runs on period end.
 * - eFuse capcode: read-only. Slot 0 agrees with the "xtal" common trim; slots
 *   1 and 2 have no storage on IPRO7. Nothing here calls a write function, so
 *   no eFuse is ever programmed.
 *
 * Written for the IPRO7AI Reef (headset mic on AIN7/AIN6); nothing needs to be
 * plugged into the jack - the noise test only compares two gains.
 */

#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include "unity.h"
#include "FreeRTOS.h"
#include "task.h"
#include "hal_auadc.h"
#include "hal_cache_alloc.h"
#include "system_soc.h"
#include "ipro7.h"
#include "aud_reg.h"
#include "drv_pwm.h"
#include "drv_ef_ctrl.h"
#include "drv_ef_cfg.h"

/* ------------------------------------------------------------------ */
/* AUADC                                                                */
/* ------------------------------------------------------------------ */

#ifdef BOARD_HSMIC_POS_CH
#define MIC_POS_CH BOARD_HSMIC_POS_CH
#define MIC_NEG_CH BOARD_HSMIC_NEG_CH
#else
#define MIC_POS_CH 7 /* Reef headset mic, ipro7ai_reef_board_config.h */
#define MIC_NEG_CH 6
#endif

#define FRAME_SAMPLES  256
#define FRAME_BYTES    (FRAME_SAMPLES * sizeof(int16_t))
#define SKIP_FRAMES    20     /* 320 ms: let the PGA, VMID and filters settle */
#define CAPTURE_MS     1000

static int16_t *s_dma;
static volatile uint32_t s_frames;
static volatile int64_t s_sum;
static volatile uint64_t s_sumsq;
static volatile uint32_t s_count;

static void frame_cb(int buf_idx)
{
    int16_t *p = s_dma + (buf_idx ? FRAME_SAMPLES : 0);

    L1C_DCACHE_INVALID_RANGE(p, FRAME_BYTES);
    if (++s_frames <= SKIP_FRAMES) {
        return;
    }
    for (uint32_t i = 0; i < FRAME_SAMPLES; i++) {
        int32_t v = p[i];
        s_sum += v;
        s_sumsq += (uint64_t)(v * v);
    }
    s_count += FRAME_SAMPLES;
}

static uint32_t pga_field(void)
{
    uint32_t v = *(volatile uint32_t *)(AUD_BASE + AUDADC_CMD_OFFSET);
    return (v & AUDADC_PGA_GAIN_MSK) >> AUDADC_PGA_GAIN_POS;
}

/* One capture at @p gain_db. Returns the PGA field read right after init and
 * the noise floor in dBFS x10 (an int: the SDK printf has no 64-bit/float
 * formats worth trusting). */
static int capture(int gain_db, uint32_t *field, int *dbfs_x10)
{
    hal_auadc_amic_cfg_t cfg = {
        .amic_single_ended = 0,
        .amic_pos_ch       = MIC_POS_CH,
        .amic_neg_ch       = MIC_NEG_CH,
        .pcm_frame_size    = FRAME_BYTES,
        .pcm_frame_buf     = { s_dma, s_dma + FRAME_SAMPLES },
        .pcm_frame_event   = frame_cb,
    };

    s_frames = 0;
    s_sum = 0;
    s_sumsq = 0;
    s_count = 0;

    hal_auadc_set_analog_gain(gain_db);
    if (hal_auadc_amic_init(&cfg) != 0) {
        return -1;
    }
    *field = pga_field();
    if (hal_auadc_start() != 0) {
        hal_auadc_deinit();
        return -2;
    }
    vTaskDelay(pdMS_TO_TICKS(CAPTURE_MS));
    hal_auadc_stop();
    hal_auadc_deinit();

    if (s_count == 0) {
        return -3;
    }
    double n = (double)s_count;
    double mean = (double)s_sum / n;
    double var = (double)s_sumsq / n - mean * mean;
    if (var < 1e-6) {
        var = 1e-6;
    }
    *dbfs_x10 = (int)lround(100.0 * log10(var / (32768.0 * 32768.0)));
    return 0;
}

static void print_db(const char *what, int x10)
{
    printf("%s%s%d.%d dB", what, x10 < 0 ? "-" : "", (x10 < 0 ? -x10 : x10) / 10,
           (x10 < 0 ? -x10 : x10) % 10);
}

TEST_CASE(test_auadc_pga_field_follows_request)
{
    static const int gains[] = { 6, 30, 42 };

    if (!s_dma) {
        s_dma = (int16_t *)pvPortMallocCacheAligned(FRAME_BYTES * 2);
    }
    TEST_ASSERT_NOT_NULL(s_dma);

    for (unsigned i = 0; i < sizeof(gains) / sizeof(gains[0]); i++) {
        uint32_t field = 0xff;
        int db = 0;
        int ret = capture(gains[i], &field, &db);

        printf("  AMIC %2d dB: PGA field %u (expect %d)\n",
               gains[i], (unsigned)field, gains[i] / 3);
        TEST_ASSERT_EQUAL_INT(0, ret);
        TEST_ASSERT_EQUAL_UINT((uint32_t)(gains[i] / 3), field);
    }
}

/*
 * The noise floor alone is not a gain measurement: on the first board run every
 * capture was at 42 dB (before the fix) and the floors still spread over 40 dB
 * (start-up transient, pick-up on the open jack). So one warm-up capture is
 * thrown away, and 30 dB and 6 dB are interleaved twice; the step between the
 * gains must clear the spread between repeats of the same gain by 6 dB.
 */
TEST_CASE(test_auadc_noise_moves_with_gain)
{
    static const int order[] = { 30, 6, 30, 6 };
    int db[4];
    uint32_t field;
    int warm;

    if (!s_dma) {
        s_dma = (int16_t *)pvPortMallocCacheAligned(FRAME_BYTES * 2);
    }
    TEST_ASSERT_NOT_NULL(s_dma);
    TEST_ASSERT_EQUAL_INT(0, capture(30, &field, &warm));

    for (unsigned i = 0; i < 4; i++) {
        TEST_ASSERT_EQUAL_INT(0, capture(order[i], &field, &db[i]));
        printf("  capture %u at %2d dB (PGA field %u): ", i + 1, order[i], (unsigned)field);
        print_db("noise ", db[i]);
        printf("FS\n");
    }

    int mean30 = (db[0] + db[2]) / 2;
    int mean6 = (db[1] + db[3]) / 2;
    int spread = abs(db[0] - db[2]);
    if (abs(db[1] - db[3]) > spread) {
        spread = abs(db[1] - db[3]);
    }
    int step = mean30 - mean6;

    print_db("  30 dB - 6 dB = ", step);
    print_db(", repeat spread ", spread);
    printf(" (24 dB expected if the PGA input noise dominates)\n");
    /* Before the fix both gains ran at 42 dB: step ~0, within the spread. */
    TEST_ASSERT_TRUE(step > spread + 60);
}

/* ------------------------------------------------------------------ */
/* PWM                                                                  */
/* ------------------------------------------------------------------ */

static volatile uint32_t s_prde;

static void prde_cb(void)
{
    s_prde++;
}

TEST_CASE(test_pwm_prde_callback_runs)
{
    /* 32 MHz XCLK / 32 -> 1 MHz counter, period 1000 -> 1 kHz. No channel is
     * routed to a pad. */
    PWMx_CFG_Type cfg = {
        .clk         = PWM_CLK_XCLK,
        .stopMode    = PWM_STOP_ABRUPT,
        .extPol      = PWM_BREAK_Polarity_LOW,
        .adcSrc      = PWM_TRIGADC_SOURCE_NONE,
        .stpRept     = 0,
        .clkDiv      = 32,
        .period      = 1000,
        .intPulseCnt = 0,
    };

    s_prde = 0;
    PWMx_Disable(PWM0_ID);
    TEST_ASSERT_EQUAL_INT(0, PWMx_Init(PWM0_ID, &cfg));
    PWM_Int_Callback_Install(PWM0_ID, PWM_INT_PRDE, prde_cb);
    PWM_Int_Clear(PWM0_ID, PWM_INT_PRDE);
    PWM_Int_Mask(PWM0_ID, PWM_INT_PRDE, UNMASK);
    CPU_Interrupt_Enable(PWM_IRQn);
    PWMx_Enable(PWM0_ID);

    vTaskDelay(pdMS_TO_TICKS(100));

    PWMx_Disable(PWM0_ID);
    PWM_Int_Mask(PWM0_ID, PWM_INT_PRDE, MASK);
    CPU_Interrupt_Disable(PWM_IRQn);
    PWM_Int_Callback_Install(PWM0_ID, PWM_INT_PRDE, NULL);

    printf("  PRDE callbacks in 100 ms at 1 kHz: %u\n", (unsigned)s_prde);
    TEST_ASSERT_TRUE(s_prde > 10);
}

/* ------------------------------------------------------------------ */
/* eFuse capcode (read only)                                            */
/* ------------------------------------------------------------------ */

TEST_CASE(test_efuse_capcode_slot0_matches_xtal_trim)
{
    Efuse_Common_Trim_Type trim;
    uint8_t code = 0xAA;

    memset(&trim, 0, sizeof(trim));
    EF_Ctrl_Read_Common_Trim("xtal", &trim, 1);
    uint8_t empty = EF_Ctrl_Is_CapCode_Empty(0, 1);
    int ret = EF_Ctrl_Read_CapCode_Opt(0, &code, 1);

    printf("  xtal trim: en %u empty %u len %u value %u parity %u\n",
           trim.en, trim.empty, trim.len, (unsigned)trim.value, trim.parity);
    printf("  slot 0: empty %u, read %d, code %u\n", empty, ret, code);

    if (empty) {
        /* Blank part: no capcode to read. */
        TEST_ASSERT_TRUE(ret != SUCCESS);
        TEST_ASSERT_EQUAL_UINT(0, trim.en);
    } else {
        TEST_ASSERT_EQUAL_INT(SUCCESS, ret);
        TEST_ASSERT_EQUAL_UINT(1, trim.en);
        TEST_ASSERT_EQUAL_UINT(trim.value, code);
    }
}

TEST_CASE(test_efuse_capcode_slots_1_2_have_no_storage)
{
    for (uint8_t slot = 1; slot <= 2; slot++) {
        uint8_t code = 0xAA;
        uint8_t empty = EF_Ctrl_Is_CapCode_Empty(slot, 1);
        int ret = EF_Ctrl_Read_CapCode_Opt(slot, &code, 1);

        printf("  slot %u: empty %u, read %d\n", slot, empty, ret);
        TEST_ASSERT_EQUAL_UINT(0, empty);
        TEST_ASSERT_TRUE(ret != SUCCESS);
    }
}

void test_bsp_board_run(void)
{
    printf("Running BSP board tests (AUADC gain, PWM PRDE, eFuse capcode read)\n");
    RUN_TEST(test_auadc_pga_field_follows_request);
    RUN_TEST(test_auadc_noise_moves_with_gain);
    RUN_TEST(test_pwm_prde_callback_runs);
    RUN_TEST(test_efuse_capcode_slot0_matches_xtal_trim);
    RUN_TEST(test_efuse_capcode_slots_1_2_have_no_storage);
    if (s_dma) {
        vPortFreeCacheAligned(s_dma);
        s_dma = NULL;
    }
}
