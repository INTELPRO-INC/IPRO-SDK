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

#include <generated/autoconf.h>
#ifdef CONFIG_FREERTOS
#include <FreeRTOS.h>
#include <task.h>
#endif
#include "compiler/common.h"
#include "drv_common.h"
#include "drv_sflash.h"
#include "drv_glb.h"
#include <stdio.h>
#include "drv_pds.h"
#include "drv_hbn.h"
#include "drv_aon.h"
#include "drv_uart.h"
#include "drv_romdriver.h"     /* RomDriver_GLB_Power_Off_WIFIPLL & friends */
#include "hal_pm.h"
#include "hal_flash.h"
#if defined(IPRO6)
#include "hal_lp.h"            /* hal_lp_param: resleep re-arms do_xip_recovery */
#include "lp_fw.h"             /* LP_FW_XTAL_LEGACY_KNOB_*: A/B crystal-policy revert */
#endif
#include "hal_psram.h"
#include "pds_reg.h"
#include "hbn_reg.h"
#include "system_soc.h"        /* L1C_DCACHE_CLEAN_INVALID */

#ifdef CONFIG_USE_PSRAM
#include "drv_psram.h"
#endif

SPI_Flash_Cfg_Type *flash_cfg;

/* Retained breadcrumbs for validating undocumented PDS domain controls.
 * [0..3] are the four config words passed to the driver; [4..7] are the
 * corresponding hardware registers read back after programming and before
 * WFI.  The btctrl2 PDS probe consumes these only for diagnostics. */
volatile uint32_t pm_pds_last_domain_words[8]
    __attribute__((section(".ocram_bss"), aligned(4)));

/* Last OCRAM retention programming.
 * [0] magic
 * [1] PDS_RAM1 cfg:    RET1[15:0] | RET2[15:0] << 16
 * [2] PDS_RAM2 cfg:    PGEN[15:0]
 * [3] PDS_RAM1 readback after programming
 * [4] PDS_RAM2 readback after programming
 *
 * IPRO7 connected BLE PDS product target is to retain only:
 *   - OCRAM bits 0..3  : 64 KiB software-retained window
 *   - EM bit 7         : 16 KiB BLE EM (128..144 KiB in PDS RAM map)
 * and progressively enable low-power/PGEN only for proven non-retained OCRAM
 * bits.  The current verified connected-PDS baseline keeps all OCRAM RAM state
 * valid across PDS (RET1=0, RET2=0xffff, PGEN=0).  Do not tighten this again
 * until all warm-resume state in the candidate power-gated bank is either moved
 * into retained OCRAM/HBN or explicitly reconstructed after wake. */
volatile uint32_t pm_pds_last_ram_words[5]
    __attribute__((section(".hbn_noinit"), used, aligned(4)));

/* Last RTC-arm transaction in always-on RAM.  CCI can inspect this even when
 * the CPU remains parked in PDS, unlike cacheable OCRAM diagnostics. */
volatile uint32_t pm_pds_hbn_arm_diag[40]
    __attribute__((section(".hbn_noinit"), used, aligned(4)));
#if defined(CONFIG_IPRO_PM_PDS_ARM_STEP_DIAG)
/* Bench: HBN_CTL after each arm-prep step (plain reads, no RTC latch) */
volatile uint32_t pm_pds_arm_step_ctl[8];
volatile uint32_t pm_pds_arm_step_mtime[8];   /* MTIME low word at each step */
#define PM_ARM_STEP(i) do { pm_pds_arm_step_ctl[(i)] = readl(HBN_BASE + HBN_CTL_OFFSET); \
                            pm_pds_arm_step_mtime[(i)] = (uint32_t)SysTimer_GetLoadValue(); } while (0)
#else
#define PM_ARM_STEP(i) ((void)0)
#endif

/* One-shot absolute HBN RTC target. Access is serialized by the caller's
 * IRQ-disabled PDS entry section. */
static volatile uint64_t s_pm_pds_rtc_target_override;

void pm_pds_rtc_target_override_set(uint64_t target_ticks)
{
    s_pm_pds_rtc_target_override = target_ticks;
}

/* One-shot bounded compare for the PDS WFI (MTIME counts, 0 = park it). */
static volatile uint64_t s_pm_pds_wfi_fallback;

void pm_pds_wfi_fallback_set(uint64_t counts)
{
    s_pm_pds_wfi_fallback = counts;
}

/* The domain policy (and the retention layout it selects) is compiled for the
 * BLE controller's connected PDS and for ipro_pm, which also enters PDS from
 * the idle task (Thread). */
#if !defined(IPRO6) && (defined(CONFIG_BT_CTLR_IPRO) || defined(CONFIG_IPRO_PM))
#define HAL_PM_DOMAIN_POLICY 1
#endif

#if defined(HAL_PM_DOMAIN_POLICY)
/* Runtime BLE-controller PDS domain sweep mask.  Low 16 bits are test
 * controls; high bits keep this CCI-tuned diagnostic in .data rather than a
 * fragile zeroed BSS location on the live DUT.
 *
 * bit0  MISC power off
 * bit1  MISC reset
 * bit2  MISC clock gate
 * bit3  MISC isolation
 * bit4  BLE reset
 * bit5  BLE clock gate
 * bit6  BLE isolation
 * bit8  RF power controlled by PDS
 * bit9  BZ reset
 * bit10 BZ clock gate
 * bit11 BZ isolation
 */
volatile uint32_t pm_pds_diag_domain_override = UINT32_C(0x50440000);
volatile uint32_t pm_pds_ble_ctlr_domain_policy =
    PM_PDS_BLE_CTLR_DOMAIN_POLICY_NONE;

#define PM_PDS_DIAG_MISC_PWR_OFF  UINT32_C(1 << 0)
#define PM_PDS_DIAG_MISC_RST      UINT32_C(1 << 1)
#define PM_PDS_DIAG_MISC_GATE     UINT32_C(1 << 2)
#define PM_PDS_DIAG_MISC_ISO      UINT32_C(1 << 3)
#define PM_PDS_DIAG_BLE_RST       UINT32_C(1 << 4)
#define PM_PDS_DIAG_BLE_GATE      UINT32_C(1 << 5)
#define PM_PDS_DIAG_BLE_ISO       UINT32_C(1 << 6)
#define PM_PDS_DIAG_RF_PWR_OFF    UINT32_C(1 << 8)
#define PM_PDS_DIAG_BZ_RST        UINT32_C(1 << 9)
#define PM_PDS_DIAG_BZ_GATE       UINT32_C(1 << 10)
#define PM_PDS_DIAG_BZ_ISO        UINT32_C(1 << 11)

#define PM_PDS_RAM_DIAG_MAGIC UINT32_C(0x52414d31) /* "RAM1" */
#define PM_PDS_OCRAM_RETAIN1_SAFE_MASK UINT32_C(0x0000)
#define PM_PDS_OCRAM_RETAIN2_SAFE_MASK UINT32_C(0xffff)
#define PM_PDS_OCRAM_PGEN_SAFE_MASK    UINT32_C(0x0000)
#endif

/* -----------------------------------------------------------------------
 * PDS power-down defaults
 * ----------------------------------------------------------------------- */
#define PM_PDS_FLASH_POWER_OFF   1
#define PM_PDS_DLL_POWER_OFF     1
#define PM_PDS_PLL_POWER_OFF     1
#define PM_PDS_RF_POWER_OFF      1

/* Diagnostic only — see the two call sites around __WFI() in pm_pds_enable()
 * for what it bisects. TEMPORARILY 1 while chasing the hang where
 * hal_lp_enter() never returns on ipro_ble_lowpower_test; this file is
 * recompiled per app rather than shared as a prebuilt object, so this has no
 * effect on any other app's binary, but flip back to 0 once resolved so it
 * does not linger as a silent default for the next person to touch this
 * file. */
#ifndef PM_PDS_WFI_TRACE
#define PM_PDS_WFI_TRACE 0
#endif

/* DIAGNOSTIC — keep the whole BLE side powered and clocked through PDS31.
 *
 * ⚠️ Costs a lot of sleep current by construction. Do NOT ship with this on;
 * it exists to answer one question and then go back to 0.
 *
 * The question: a connected PDS31 leaves the link permanently deaf, and by
 * now everything measurable on our side has been eliminated -- sub-half-slot
 * timing (anchor err 15-16 us on the event that lands), coarse timebase
 * (credit err -1..1), the event counter checked against the PEER across the
 * sleep (d_ec == want, using CRC-OK-to-CRC-OK sampling), the channel map
 * (channels actually used match the applied map exactly), the whole RF
 * register block, a full RF recalibration run while deaf, and the receive
 * hardware itself (a reconnect restores full reception immediately).
 *
 * What has NOT been tested is this: BZ_BLE (the BLE core) is kept alive
 * today, but BZ -- the PHY/baseband next to it -- is reset AND clock-gated
 * on every PDS entry (BzRst/BzGateClk = 1), and PDS is also allowed to power
 * the RF down (pdsCtlRfSel = 1). So the half that was "kept alive" was only
 * ever half of the radio.
 *
 * With this on, nothing on the BLE side loses power, reset or clock:
 *   BzRst/BzGateClk = 0   PHY/baseband stays out of reset and clocked
 *   BleMemStby      = 0   no memory standby on the BLE core either
 *   pdsCtlRfSel     = 0   PDS does not gate RF power
 *   Bz/BleIsoEn     = 0   neither domain is isolated
 *
 * Binary outcome:
 *   link survives  -> the fault is in BZ/RF state torn down by PDS, and the
 *                     search narrows to what BzRst/BzGateClk destroy that the
 *                     existing restore path does not rebuild
 *   still deaf     -> the BLE side is fully exonerated as a whole, and the
 *                     fault is somewhere PDS touches that is not the radio */
/* VERDICT (measured, both outcomes): keep this 0.
 *
 * 1. It does NOT fix the deafness. With the leak repair in place connected
 *    PDS genuinely engaged (conn sleeps 4x, enter climbing) and the link was
 *    still deaf -- so by the criterion set out above, the BLE side as a whole
 *    is exonerated and the fault is somewhere PDS touches that is not the
 *    radio.
 * 2. It is not a stable base to build on anyway. With the domain kept alive
 *    while everything around it power-cycles, CLKN behaviour is
 *    non-deterministic: PDS entries in one run measured ran=3193 vs slept=50,
 *    ran=50 vs slept=208 (frozen), and ran=32000 vs slept=6565 -- a ten-second
 *    jump inside a two-second window, read from hardware before any reload.
 *    Survival was intermittent (4 of 14) even when it behaved. */
#ifndef IPRO7_PDS31_KEEP_BLE_ALIVE
#define IPRO7_PDS31_KEEP_BLE_ALIVE 0
#endif

#if PM_PDS_WFI_TRACE
/* Shared non-blocking trace primitive for this file. Same discipline as
 * hal_lp.c's LP_TRACE: queue-then-bounded-drain, so "byte never appeared"
 * cannot be confused with "queued but not yet clocked out before a power
 * domain transition." Register offsets duplicated from lp_uart.c. */
static void ATTR_TCM_SECTION pm_pds_trace_char(char c)
{
    volatile uint32_t *tx_cnt = (volatile uint32_t *)(UART0_BASE + 0x84);
    volatile uint32_t *tx_wr = (volatile uint32_t *)(UART0_BASE + 0x88);
    uint32_t spin;

    if ((*tx_cnt & 0x1Fu) != 0u) {
        *tx_wr = (uint32_t)c;
    }
    spin = 200000;
    while ((*tx_cnt & 0x1Fu) != 0x1Fu && --spin) {
        /* drain until FIFO reports fully empty, bounded */
    }
}
#define PM_TRACE(c) pm_pds_trace_char(c)

static void ATTR_TCM_SECTION pm_pds_trace_hex(uint32_t v)
{
    static const char digits[] = "0123456789ABCDEF";
    int shift;

    pm_pds_trace_char('0');
    pm_pds_trace_char('x');
    for (shift = 28; shift >= 0; shift -= 4) {
        pm_pds_trace_char(digits[(v >> shift) & 0xFu]);
    }
}
#define PM_TRACE_HEX(v) pm_pds_trace_hex(v)
#else
#define PM_TRACE(c)
#define PM_TRACE_HEX(v)
#endif
#define PM_PDS_LDO_LEVEL_DEFAULT HBN_LDO_LEVEL_0P90V
#define PM_HBN_LDO_LEVEL_DEFAULT HBN_LDO_LEVEL_0P90V

/* -----------------------------------------------------------------------
 * PDS hardware configuration — the deepest (and on IPRO6 the ONLY) PDS level.
 * CPU, RF controller ("Bz"), and misc peripherals are all reset + clock-gated
 * during sleep.
 *
 * Per-chip naming: IPRO6 has a SINGLE PDS level, which is the pds15-equivalent
 * of the reference part — so its config struct is pdsCfgLevel15 and BOTH the
 * first sleep (pm_pds_enable) and the DTIM wake-path re-sleep (pm_pds_resleep)
 * use it. IPRO7 keeps pdsCfgLevel31. The public selector PM_PDS_LEVEL_31 is a
 * generic "deepest level" token (PDS_Default_Level_Config takes the cfg struct,
 * not a level number); on IPRO6 it simply selects this one pds15 config.
 *
 * pdsCtl  — master power/clock/isolation controls
 * pdsCtl2 — force-mode overrides (all 0 = let HW decide)
 * pdsCtl3 — miscellaneous isolation
 * pdsCtl4 — per-domain reset / gate-clock enables:
 *           CPU, RF controller, Misc peripherals
 *
 * OCRAM retention: on the IPRO7 DUTs verified for BLE connected-PDS, the
 *                  practical safe baseline is to leave the platform's RAM
 *                  retention defaults intact.  Do not apply undocumented
 *                  RAM-retention clock bits; previous attempts wedged resume.
 *                  When CONFIG_OCRAM_NORET_SPLIT is explicitly enabled by a
 *                  BLE application, pm_pds_config_ocram_safe_retention()
 *                  records and applies the separately validated PDS_RAM1/2
 *                  words (currently RET1=0, RET2=0xffff, PGEN=0). The lp_fw
 *                  image therefore lives in retained OCRAM, not WRAM.
 *
 * IPRO6 OCRAM retention: hardware default retains ALL banks (PDS_RAM3 OCRAM_RET2 =
 *                  0xFFFFF, 320 KB). No explicit PDS_RAM_Config() call needed —
 *                  and enabling the PDS_RAM1[31] retention clock WEDGES resume,
 *                  so it must stay untouched. The lp_fw image lives in OCRAM.
 *
 * IPRO6 WRAM retention:  WRAM content survives PDS as well — PDS gates the MAC/RF
 *                  LOGIC, it does not wipe the memory. Measured 2026-08-08: a
 *                  canary across the full 160 KB RAM_WIFI span (0x21050400 /
 *                  0x21060000 / 0x21070000 / 0x21077F00) read back intact after
 *                  a PDS cycle, 4 of 4. So anything the MAC DMA'd there — the
 *                  lp_fw RX ring included — outlives the power-down, apart from
 *                  the small window the BROM wake path overwrites (see
 *                  LPFW_BROM_SCRATCH_ADDR in lp_fw.h).
 * ----------------------------------------------------------------------- */
#if defined(IPRO6)
static ATTR_DTCM_SECTION PDS_DEFAULT_LV_CFG_Type pdsCfgLevel15 = {
    .pdsCtl = {
        .pdsStart        = 1,
        .sleepForever    = 0,
        .xtalForceOff    = 0,
        .saveWiFiState   = 0,
        .ldo11Off        = 1,
        .bgSysOff        = 1,   /* overridden to 0 when PSRAM is used */
        .ctrlGpioIePuPd  = 0,
        .dcdc18Off       = 1,   /* overridden to 0 when PSRAM is used */
        .clkOff          = 1,
        .memStby         = 1,
        .glbRstProtect   = 0,
        .isolation       = 1,
        /* 0 (the 08-15 shape, re-qualified as SHIPPING default 2026-08-18):
         * the wake releases immediately; the stub starts the crystal and runs
         * on RC32M while it ramps, the blob's PLL bring-up absorbs the
         * residue. The reference value (1: sequencer holds the wake until
         * xtal_rdy, stub runs ready-XTAL40M) was implemented and measured
         * 2026-08-18 -- it collapses the CPU-visible wake to ~0.66 ms but
         * LOSES the dtim_base A/B/A (loss 5.36 vs 0.00%, +50..100 uJ/cyc,
         * fat t_wait tail; suspected untrimmed-capcode ramp jitter, this DUT
         * has no capcode efuse). Kept selectable via LP_FW_XTAL_SEQRDY_KNOB
         * (lp_fw.h), applied by pm_pds_xtal_policy_apply() at both entries. */
        .waitXtalRdy     = 0,
        .pdsPwrOff       = 1,
        .xtalOff         = 1,   /* vendor value; the sequencer owns the crystal */
        .socEnbForceOn   = 1,   /* match IPRO7 (same CPU): gates the AON soc-enable
                                 * flag, not the CPU power-gate (cpuPwrOff/cpuRst in
                                 * pdsCtl4 do that). IPRO7 runs PDS fine with this =1. */
        .pdsRstSocEn     = 1,
        .pdsRC32mOn      = 0,
        /* 0 (2026-08-18 vendor-align directive; was 1, the "DCDC lever"): the
         * sleep-time dcdc11 vsel is NOT applied, matching pds15.c. Any floor
         * delta from this rides the 3.3 V path -- invisible to the dual 1.8 V
         * bench taps; re-price on a 3.3 V-instrumented DUT if it matters. */
        .pdsDcdc11VselEn = 0,
        .usbpllOff       = 1,
        .aupllOff        = 1,
        .wifipllOff      = 0,   /* MUST stay 0 — the HW bit is broken for this
                                 * path on both parts. The reference PDS driver: "if
                                 * set to 1, it is unable to power on wifi pll
                                 * after wakeup!!!". Re-proven on IPRO6 2026-08-17
                                 * (R13/R14): first wake corpses at SoC ~9 mA with
                                 * the clock tree dead (JTAG: TAP alive, DM
                                 * clockless) before one instruction runs; a
                                 * pre-WFI root switch to RC32M did not help. The
                                 * PLL saving is taken in SOFTWARE instead, in the
                                 * reference driver's pre-process style — see the WFI block in
                                 * pm_pds_enable / pm_pds_resleep. */
        .pdsDcdc11Vsel   = 0x8,
        .pdsCtlRfSel     = 3,
        .pdsUseTbttSlp   = 0,
        .pdsGpioIsoMod   = 0,
    },
    .pdsCtl2 = {
        .forceCpuPwrOff  = 0, .forceWbPwrOff   = 0, .forceUsbPwrOff  = 0,
        .forceCpuIso     = 0, .forceWbIso       = 0, .forceUsbIso     = 0,
        .forceCpuPdsRst  = 0, .forceWbPdsRst    = 0, .forceUsbPdsRst  = 0,
        .forceCpuMemStby = 0, .forceWbMemStby   = 0, .forceUsbMemStby = 0,
        .forceCpuGateClk = 0, .forceWbGateClk   = 0, .forceUsbGateClk = 0,
    },
    .pdsCtl3 = {
        .forceMiscPwrOff  = 0, .forceMiscIsoEn  = 0, .forceMiscPdsRst  = 0,
        .forceMiscMemStby = 0, .forceMiscGateClk = 0,
        .cpuIsoEn = 1, .wbIsoEn = 1, .usbIsoEn = 1, .miscIsoEn = 1,
    },
    /* Misc domain takes ALL FOUR controls (PDS_CTL4[27:24] = 0xF).
     *
     * Only pwr_off/reset were set; mem_stby and gate_clk were inherited as 0
     * straight from the reference low-power firmware. That omission is worth 27 uA — measured
     * 2026-08-06 on the EVB at 3.3 V, control interleaved between every reading:
     *
     *   [25:24] pwr_off+reset only (as shipped)   67.04 uA   (68.5 / 66.5 / 66.1)
     *   [26]    + mem_stby                        40.47 uA   -26.57 uA
     *   [27:24] + gate_clk  (this)                40.08 uA   -26.96 uA  (-40%)
     *
     * The saving is entirely the MISC domain: the same sweep put cpuMemStby at
     * +0.15 uA, wbMemStby at 0.00 and usbMemStby at -0.35, all inside the noise,
     * so their bits stay clear — in particular cpuMemStby, the one that could
     * plausibly disturb a CPU-domain resume, is not needed and is not taken.
     *
     * OCRAM survives it: a 4 KB canary in a never-initialised NOLOAD section came
     * back intact (0 of 1024 words bad) across resume-in-place PDS, twice, and
     * also with all four domains' mem_stby set. Retention is governed by
     * PDS_RAM3/OCRAM_RET2, which this does not touch.
     *
     * Precedent: the older reference PDS configs set MiscMemStby/MiscGateClk in
     * every level; the newer reference dropped them, and we
     * inherited the drop. This restores the older reference behaviour for the
     * one domain that measurably matters. */
    .pdsCtl4 = {
        .cpuPwrOff  = 1, .cpuRst  = 1, .cpuMemStby  = 0, .cpuGateClk  = 0,
        .wbPwrOff   = 1, .wbRst   = 1, .wbMemStby   = 0, .wbGateClk   = 0,
        .usbPwrOff  = 1, .usbRst  = 1, .usbMemStby  = 0, .usbGateClk  = 0,
        .miscPwrOff = 1, .miscRst = 1, .miscMemStby = 1, .miscGateClk = 1,
    },
    .pdsCtl5 = {
        /* cpuWfiMask=1 (PDS_CTL5[0] cr_np_wfi_mask): PDS starts on the pdsStart
         * write and does NOT wait for the core's np_wfi. The race that =1 used to
         * lose (WFI returning before PDS's power-down latency elapsed) is closed by
         * neutralizing mtimecmp before WFI in pm_pds_enable(), so the core stays
         * parked in WFI long enough for PDS to power-gate it. NOTE: cpuWfiMask=0
         * (the reference value) was tried and breaks resume-in-place on this DUT. */
        /* cpuWfiMask=1 (PDS_CTL5[0] cr_np_wfi_mask): PDS starts on the pdsStart
         * write and does NOT wait for the core's np_wfi. The race that =1 used to
         * lose (WFI returning before PDS's power-down latency elapsed) is closed by
         * neutralizing mtimecmp before WFI (pm_pds_enable / pm_pds_resleep), so the
         * core stays parked in WFI long enough for PDS to power-gate it. NOTE:
         * cpuWfiMask=0 (the reference value) was tried and breaks resume on this DUT. */
        .cpuWfiMask = 1, .pdsPadOdEn = 0,
        .ctrlUsb33  = 1, .ldo18ioOff = 1, .pdsGpioKeep = 0,
    },
};
#else /* IPRO7 */
static ATTR_DTCM_SECTION PDS_DEFAULT_LV_CFG_Type pdsCfgLevel31 = {
    .pdsCtl = {
        .pdsStart       = 1,
        .sleepForever   = 0,
        .xtalForceOff   = 0,
        .waitRC32mRdy   = 1,
        .avdd14Off      = 1,    /* overridden to 0 when PSRAM is used */
        .bgSysOff       = 1,    /* overridden to 0 when PSRAM is used */
        .glbRstProtect  = 0,
        .puFlash        = 1,
        .clkOff         = 1,
        .memStby        = 1,
        .swPuFlash      = 1,
        .isolation      = 1,
        .waitXtalRdy    = 0,
        .pdsPwrOff      = 1,
        .xtalOff        = 1,
        .socEnbForceOn  = 1,
        .pdsRstSocEn    = 1,
        .pdsRC32mOn     = 0,
        .pdsLdoVselEn   = 1,
        .xtalCntRC32kEn = 0,
        .cpu0WfiMask    = 1,
        .ldo11Off       = 1,
        .pdsCtlRfSel    = 1,    /* PDS controls RF power on/off during sleep */
        .xtalDegEn      = 0,
        .bleWakeupReqEn = 0,
        .swGpioIsoMod   = 0,
        .pdsClkOff      = 0,
        .pdsGpioKeep    = 0x7,
        .pdsGpioIsoMod  = 0,
    },
    .pdsCtl2 = {
        .forceCpuPdsRst  = 0,
        .forceBzPdsRst   = 0,
        .forceCpuGateClk = 0,
        .forceBzGateClk  = 0,
    },
    .pdsCtl3 = {
        .forceMiscPwrOff  = 0,
        .forceMiscPdsRst  = 0,
        .forceMiscGateClk = 0,
        .MiscIsoEn        = 1,
        .BleIsoEn         = 0, /* isolating the core defeats keeping it alive */
        .BzIsoEn          = 0, /* likewise for the PHY/baseband next to it */
    },
    .pdsCtl4 = {
        .cpuRst      = 1,
        .cpuGateClk  = 1,
        .BzRst       = 1,
        .BzGateClk   = 1,
        /* Tried 1/1/1 (reset alongside BZ/CPU, matching arch_main.c's
         * ble_controller_restore_hw() which already exists to reinit+restore
         * BLE state on wake for that configuration): identical result, current
         * probe still pinned at PDS level, never returns. Same outcome as 0/0/0
         * (kept alive) -- the CPU itself never comes back either way. Not the
         * cause; reverted to kept-alive, which at least has a stated purpose
         * (letting the connection resume without a full reinit) even though
         * neither setting affects the actual hang.
         *
         * Original rationale for 0/0/0: with the reset default of 1/1/1 (BLE
         * domain reset like BZ), DEEPSLCNTL came back zero, no wake-up
         * interrupt could ever fire, and the controller stayed flagged as
         * sleeping forever while its clock was demonstrably still running --
         * but that was the CPU successfully waking and finding BLE software
         * state inconsistent, a different failure from the current-pinned
         * total non-wake being chased now. */
        .BlePwrOff   = 0,
        .BleRst      = 0,
        .BleMemStby  = 1,
        .BleGateClk  = 0,
        .MiscPwrOff  = 1,
        .MiscRst     = 1,
        .MiscGateClk = 1,
    },
};
#endif /* IPRO6 / IPRO7 */

/* -----------------------------------------------------------------------
 * Internal helpers
 * ----------------------------------------------------------------------- */

#if defined(IPRO6)
/* Crystal wake shape: the shipping legacy values, hardcoded 2026-08-31
 * (the SEQRDY alternative lost its A/B/A -- loss 5.36% vs 0.00% -- and the
 * 2026-08-26 reprice found no energy separation; xtalOff=0 measured NO-GO
 * at +~190 uJ/cyc on 2026-08-20). waitXtalRdy=0: the wake releases while
 * the crystal ramps and the blob's WFI wait absorbs it. socEnbForceOn=1:
 * clearing it loses beacons through indirect timing damage (2026-08-28
 * campaign). xtalOff=1: the sequencer owns the crystal (vendor value).
 * Called at BOTH PDS entries (pm_pds_mode_enter and pm_pds_resleep), both
 * callers ATTR_TCM_SECTION.
 *
 * always_inline is LOAD-BEARING, not a hint -- same rule as lp_fw_dbg_putc()
 * in lp_fw.h. Plain `static inline` cost a full bench day on 2026-08-20:
 * GCC emitted an out-of-line copy into XIP .text and the TCM resleep path
 * called into flash that is not mapped yet; the value written was identical
 * -- the regression was pure code placement. Verify with
 * `riscv64-unknown-elf-gcc-nm <elf> | grep pm_pds_xtal_policy_apply`: the
 * symbol must be ABSENT from both the carrier and the blob. */
__attribute__((always_inline)) static inline
void pm_pds_xtal_policy_apply(PDS_DEFAULT_LV_CFG_Type *cfg)
{
    cfg->pdsCtl.waitXtalRdy = 0u;
    cfg->pdsCtl.socEnbForceOn = 1u;
    cfg->pdsCtl.xtalOff = 1u;
}
#endif

/**
 * @brief Wait for UART TX FIFO to drain before entering sleep.
 */
static void pm_uart_flush(void)
{
    while (UART_GetTxBusBusyStatus(UART0_ID) == SET) {
        /* busy wait */
    }
}

/* -----------------------------------------------------------------------
 * PDS configuration tweaks
 * ----------------------------------------------------------------------- */

/* Raw access to the level-31 config the PDS entry applies.
 *
 * PDS_Enable() writes PDS_CTL and PDS_CTL4 straight out of this struct on
 * every single entry, and PDS_Force_Config() does the same for CTL2/CTL3, so
 * poking the hardware registers between sleeps achieves nothing -- the next
 * sleep overwrites them. Anything that wants to change what a PDS sleep does
 * has to change this.
 *
 * Additive: nothing else calls it, and the struct is unchanged. Exposed for
 * the low-power test app's runtime domain probe, which needs to walk the
 * per-domain matrix inside a single boot rather than one rebuild per cell --
 * this silicon's receiver calibration varies enough between cold starts that
 * comparing across boots is not sound. */
void *pm_pds_get_level31_cfg(void)
{
#if defined(IPRO6)
    /* PM_PDS_LEVEL_31 is the generic "deepest level" token on both chips; on
     * IPRO6 that level is backed by pdsCfgLevel15 (see the per-chip naming note
     * above), and pdsCfgLevel31 is not defined in this build at all. */
    return (void *)&pdsCfgLevel15;
#else
    return (void *)&pdsCfgLevel31;
#endif
}

void pm_pds_ble_ctlr_domain_policy_set(uint32_t policy)
{
#if defined(HAL_PM_DOMAIN_POLICY)
    pm_pds_ble_ctlr_domain_policy = policy;
#else
    (void)policy;
#endif
}

uint32_t pm_pds_ble_ctlr_domain_policy_get(void)
{
#if defined(HAL_PM_DOMAIN_POLICY)
    return pm_pds_ble_ctlr_domain_policy;
#else
    return PM_PDS_BLE_CTLR_DOMAIN_POLICY_NONE;
#endif
}

#if defined(HAL_PM_DOMAIN_POLICY) && defined(CONFIG_OCRAM_NORET_SPLIT)
static void ATTR_TCM_SECTION pm_pds_config_ocram_safe_retention(void)
{
    const uint32_t ret1_mask = PM_PDS_OCRAM_RETAIN1_SAFE_MASK;
    const uint32_t ret2_mask = PM_PDS_OCRAM_RETAIN2_SAFE_MASK;
    const uint32_t pgen_mask = PM_PDS_OCRAM_PGEN_SAFE_MASK;
    const uint32_t ram1 = ret1_mask | (ret2_mask << PDS_CR_PDS_RAM_RET2_POS);
    const uint32_t ram2 = pgen_mask << PDS_CR_PDS_RAM_PGEN_POS;

    pm_pds_last_ram_words[0] = PM_PDS_RAM_DIAG_MAGIC;
    pm_pds_last_ram_words[1] = ram1;
    pm_pds_last_ram_words[2] = ram2;

    writel(ram1, PDS_BASE + PDS_RAM1_OFFSET);
    writel(ram2, PDS_BASE + PDS_RAM2_OFFSET);

    pm_pds_last_ram_words[3] = readl(PDS_BASE + PDS_RAM1_OFFSET);
    pm_pds_last_ram_words[4] = readl(PDS_BASE + PDS_RAM2_OFFSET);
    pm_pds_hbn_arm_diag[24] = pm_pds_last_ram_words[0];
    pm_pds_hbn_arm_diag[25] = pm_pds_last_ram_words[1];
    pm_pds_hbn_arm_diag[26] = pm_pds_last_ram_words[2];
    pm_pds_hbn_arm_diag[27] = pm_pds_last_ram_words[3];
    pm_pds_hbn_arm_diag[28] = pm_pds_last_ram_words[4];
}
#endif

static void ATTR_TCM_SECTION pm_pds_clean_hbn_diag(void)
{
#if !defined(IPRO6)
    L1C_DCACHE_CLEAN_RANGE((uintptr_t)pm_pds_hbn_arm_diag,
                           sizeof(pm_pds_hbn_arm_diag));
#if defined(HAL_PM_DOMAIN_POLICY)
    L1C_DCACHE_CLEAN_RANGE((uintptr_t)pm_pds_last_ram_words,
                           sizeof(pm_pds_last_ram_words));
#endif
#endif
}

void pm_pds_set_misc_keep(bool keep)
{
    /* keep=true: Misc power domain stays alive across PDS sleep so M154
     * (802.15.4) register state survives. keep=false restores the HW
     * default of power-gating + reset on sleep entry. MiscGateClk is
     * left untouched — clock gating during sleep is fine, the wake
     * path re-asserts the per-block CLK_EN bits it needs.
     *
     * Note: This is the original BSP semantics. A "BZ-keep / wake-on-
     * M154-frame" PoC was attempted 2026-05-21 to see if a shallower
     * PDS could let the radio listen across sleep — the PDS state
     * machine refused to leave IDLE in every configuration tried
     * (misc_keep alone, misc_keep + bz_keep, with/without rail-off
     * bits). On this DUT family PDS only engages when MISC is
     * actually power-gated; LIGHT PDS is not achievable from the
     * exposed BSP knobs. */
#if defined(IPRO6)
    pdsCfgLevel15.pdsCtl4.miscPwrOff = keep ? 0 : 1;
    pdsCfgLevel15.pdsCtl4.miscRst    = keep ? 0 : 1;
#else
    pdsCfgLevel31.pdsCtl4.MiscPwrOff = keep ? 0 : 1;
    pdsCfgLevel31.pdsCtl4.MiscRst    = keep ? 0 : 1;
#endif
}

void pm_pds_set_dcdc11_vsel(uint8_t vsel, bool enable)
{
    /* INERT on IPRO6 — but the RAIL is not. Keep the distinction straight.
     *
     * The vendored driver misnames the field: pdsCtl[27:23] is
     * PDS_CR_PDS_LDO11_VOL (pds_reg.h has no DCDC11 field at all). It selects the
     * voltage of the MAIN LDO11, which pdsCtl[4] PDS_PD_LDO11 = 1 powers down for
     * the duration of PDS — so this knob has no load to act on and the PDS floor
     * held 43.7 uA across vsel 0x00–0x0E (2026-08-08).
     *
     * The rails that stay up are LDO11_RT/AON, and their LIVE vout is the SW_ copy
     * in HBN_GLB 0x3008F030 ([27:24] RT, [31:28] AON) — what HBN_Set_Ldo11_*_Vout()
     * writes. HBN_CTL[22:15] is a SECOND copy that drv_hbn.c applies only inside
     * the hibernate entry path, so sweeping it proves nothing about PDS. Sweeping
     * the HBN_GLB copy moves the floor a lot and monotonically: code 10/9/8/7/6 =
     * 43.7/39.0/34.7/30.9/27.5 uA, ~4.2 uA per 0.05 V, baseline interleaved.
     * Do NOT lower [19:16] SW_LDO11SOC (the running core's rail): it COSTS
     * +2.2 uA at code 8 and hangs the part at 6.
     *
     * IPRO7's pdsCfgLevel31 has no equivalent field, so this stays IPRO6-only. */
#if defined(IPRO6)
    pdsCfgLevel15.pdsCtl.pdsDcdc11Vsel   = vsel & 0x1F;
    pdsCfgLevel15.pdsCtl.pdsDcdc11VselEn = enable ? 1 : 0;
#else
    (void)vsel;
    (void)enable;
#endif
}

void pm_pds_get_dcdc11_vsel(uint8_t *vsel, uint8_t *enable)
{
#if defined(IPRO6)
    if (vsel) {
        *vsel = (uint8_t)pdsCfgLevel15.pdsCtl.pdsDcdc11Vsel;
    }
    if (enable) {
        *enable = (uint8_t)pdsCfgLevel15.pdsCtl.pdsDcdc11VselEn;
    }
#else
    if (vsel) {
        *vsel = 0;
    }
    if (enable) {
        *enable = 0;
    }
#endif
}

#if defined(HAL_PM_DOMAIN_POLICY)
static void pm_pds_apply_ble_ctlr_domain_override(PDS_DEFAULT_LV_CFG_Type *cfg)
{
    uint32_t policy = pm_pds_ble_ctlr_domain_policy;
    uint32_t mask = pm_pds_diag_domain_override & UINT32_C(0x0000ffff);

    if ((policy & PM_PDS_BLE_CTLR_DOMAIN_POLICY_ENABLE) == 0U) {
        return;
    }

    /* APP-selected connected-PDS baseline.  The BSP struct above stays at its
     * default reset/power policy; only applications that explicitly opt in get
     * the BLE keep-alive profile and the CCI diagnostic mask layered on top. */
    cfg->pdsCtl.pdsCtlRfSel =
        ((policy & PM_PDS_BLE_CTLR_DOMAIN_POLICY_KEEP_RF) != 0U) ? 0 : 1;
    cfg->pdsCtl4.BzRst =
        ((policy & PM_PDS_BLE_CTLR_DOMAIN_POLICY_KEEP_BZ) != 0U) ? 0 : 1;
    cfg->pdsCtl4.BzGateClk =
        ((policy & PM_PDS_BLE_CTLR_DOMAIN_POLICY_KEEP_BZ) != 0U) ? 0 : 1;
    cfg->pdsCtl3.BzIsoEn = 0;
    cfg->pdsCtl3.BleIsoEn = 0;
    cfg->pdsCtl4.BlePwrOff =
        ((policy & PM_PDS_BLE_CTLR_DOMAIN_POLICY_BLE_PWR_OFF) != 0U) ? 1 : 0;
    cfg->pdsCtl4.BleRst = 0;
    cfg->pdsCtl4.BleMemStby =
        ((policy & PM_PDS_BLE_CTLR_DOMAIN_POLICY_BLE_MEM_ACTIVE) != 0U) ? 0 : 1;
    cfg->pdsCtl4.BleGateClk = 0;

    /* A retained BLE transaction is not merely retained RAM: DEEPSLCNTL's
     * sleep timer and its hidden radio wake state must cross PDS unchanged.
     * PDS_CTL[16] makes PDS drive the SoC pds_rst line on entry/exit.  On
     * IPRO7AI that edge terminates the BLE native sleep transaction and raises
     * SLPINT even though BLE/BZ power, reset and clocks are all configured to
     * remain live.  Keep the BSP default for cold BLE-power-off PDS, but do
     * not assert pds_rst for the explicit retained-controller policy. */
    if (((policy & PM_PDS_BLE_CTLR_DOMAIN_POLICY_BLE_PWR_OFF) == 0U) ||
        ((policy & PM_PDS_BLE_CTLR_DOMAIN_POLICY_NO_SOC_RST) != 0U)) {
        cfg->pdsCtl.pdsRstSocEn = 0;
    }

    /* BLE controller retained host/RTOS state currently requires MISC power
     * and reset to stay alive.  Stage-D sweeps must explicitly enable MISC
     * teardown and then prove retained placement before that can ship. */
    if ((policy & (PM_PDS_BLE_CTLR_DOMAIN_POLICY_KEEP_MISC |
                   PM_PDS_BLE_CTLR_DOMAIN_POLICY_KEEP_MISC_LIVE)) != 0U) {
        cfg->pdsCtl4.MiscPwrOff = 0;
        cfg->pdsCtl4.MiscRst = 0;
    } else {
        cfg->pdsCtl4.MiscPwrOff = 1;
        cfg->pdsCtl4.MiscRst = 1;
    }
    cfg->pdsCtl4.MiscGateClk =
        ((policy & PM_PDS_BLE_CTLR_DOMAIN_POLICY_KEEP_MISC_LIVE) != 0U) ? 0 : 1;
    cfg->pdsCtl3.MiscIsoEn =
        ((policy & PM_PDS_BLE_CTLR_DOMAIN_POLICY_KEEP_MISC_LIVE) != 0U) ? 0 : 1;

    if ((policy & PM_PDS_BLE_CTLR_DOMAIN_POLICY_KEEP_CLOCKS) != 0U) {
        cfg->pdsCtl.xtalForceOff = 0;
        cfg->pdsCtl.clkOff = 0;
        cfg->pdsCtl.waitXtalRdy = 1;
        cfg->pdsCtl.xtalOff = 0;
        cfg->pdsCtl.pdsRC32mOn = 1;
        cfg->pdsCtl.pdsLdoVselEn = 0;
        cfg->pdsCtl.ldo11Off = 0;
    }
    if ((policy & PM_PDS_BLE_CTLR_DOMAIN_POLICY_KEEP_GLOBAL_PWR) != 0U) {
        cfg->pdsCtl.pdsPwrOff = 0;
    }
    if ((policy & PM_PDS_BLE_CTLR_DOMAIN_POLICY_KEEP_ANALOG) != 0U) {
        cfg->pdsCtl.avdd14Off = 0;
        cfg->pdsCtl.bgSysOff = 0;
    }

    if ((mask & PM_PDS_DIAG_MISC_PWR_OFF) != 0U) {
        cfg->pdsCtl4.MiscPwrOff = 1;
    }
    if ((mask & PM_PDS_DIAG_MISC_RST) != 0U) {
        cfg->pdsCtl4.MiscRst = 1;
    }
    if ((mask & PM_PDS_DIAG_MISC_GATE) != 0U) {
        cfg->pdsCtl4.MiscGateClk = 1;
    }
    if ((mask & PM_PDS_DIAG_MISC_ISO) != 0U) {
        cfg->pdsCtl3.MiscIsoEn = 1;
    }
    if ((mask & PM_PDS_DIAG_BLE_RST) != 0U) {
        cfg->pdsCtl4.BleRst = 1;
    }
    if ((mask & PM_PDS_DIAG_BLE_GATE) != 0U) {
        cfg->pdsCtl4.BleGateClk = 1;
    }
    if ((mask & PM_PDS_DIAG_BLE_ISO) != 0U) {
        cfg->pdsCtl3.BleIsoEn = 1;
    }
    if ((mask & PM_PDS_DIAG_RF_PWR_OFF) != 0U) {
        cfg->pdsCtl.pdsCtlRfSel = 1;
    }
    if ((mask & PM_PDS_DIAG_BZ_RST) != 0U) {
        cfg->pdsCtl4.BzRst = 1;
    }
    if ((mask & PM_PDS_DIAG_BZ_GATE) != 0U) {
        cfg->pdsCtl4.BzGateClk = 1;
    }
    if ((mask & PM_PDS_DIAG_BZ_ISO) != 0U) {
        cfg->pdsCtl3.BzIsoEn = 1;
    }
}
#endif

void pm_ldo11_rt_set(uint8_t sel)
{
    /* LDO11 RETENTION voltage: HBN_GLB 0x3008F030 [27:24] SW_LDO11_RT_VOUT_SEL
     * (0.60 + 0.05*code V; silicon default 10 = 1.10 V). The register is
     * PDS-retained, so one write per cold boot covers every PDS cycle of the
     * session -- and the raw `lp raw`/`lp sleep` floors too. Measured ladder
     * (2026-08-08, baseline interleaved): code 10/9/8/7/6 = 43.7/39.0/34.7/
     * 30.9/27.5 uA PDS floor, ~4.2 uA per 0.05 V. Do NOT touch [19:16]
     * SW_LDO11SOC here (the running core's rail; LISTENGATE owns it). */
#if defined(IPRO6)
    uint32_t v = readl(0x3008F030u);
    writel((v & ~(0xFu << 24)) | (((uint32_t)sel & 0xFu) << 24), 0x3008F030u);
#else
    (void)sel;
#endif
}

/* LDO11 SOC [19:16] / RT [27:24] codes in HBN_GLB: 0.60 + 0.05 * code V. */
#define PM_LDO11_CODE_1V00  8u
#define PM_LDO11_CODE_1V05  9u
#define PM_LDO11_CODE_1V10  10u   /* silicon default */
#define PM_HBN_GLB_ADDR     0x3008F030u

#if defined(IPRO6) && defined(CONFIG_LP_EXT_DCDC_EN_GPIO)
#define PM_EXT_DCDC_GPIO    1
#define PM_EXT_DCDC_PIN     ((uint32_t)CONFIG_LP_EXT_DCDC_EN_PIN)
/* EA8103 has an internal soft start with no time in its datasheet; 2 ms is
 * several times what a 10 uF output needs. Measure DVDD11 to shorten it. */
#define PM_EXT_DCDC_START_MS 2u

#ifdef CONFIG_LP_EXT_DCDC_PDS_KEEP
static uint8_t s_ext_dcdc_pds_keep = 1;
#else
static uint8_t s_ext_dcdc_pds_keep = 0;
#endif

static uint32_t pm_ext_dcdc_cfg_addr(void)
{
    return GLB_BASE + GLB_GPIO_CFG0_OFFSET + (PM_EXT_DCDC_PIN << 2);
}

/* Plain GPIO output, no pulls, normal output mode (bits 30-31 = 0) so bit 24
 * drives the pad. Written whole, not through gpio_set_mode(), which leaves
 * outputMode uninitialised. */
static void pm_ext_dcdc_pin_write(uint32_t level)
{
    uint32_t v = 0;

    v = reg_set_bits(v, GLB_REG_GPIO_0_FUNC_SEL, GPIO_FUN_GPIO);
    v = reg_set_bit(v, GLB_REG_GPIO_0_OE);
    v = reg_set_bit(v, GLB_REG_GPIO_0_SMT);
    if (level) {
        v = reg_set_bit(v, GLB_REG_GPIO_0_O);
    }
    writel(v, pm_ext_dcdc_cfg_addr());
}

/* High only if the pad is still our GPIO output driving 1: a PDS wake or a
 * reset puts the cfg register back to its reset value. */
static uint8_t pm_ext_dcdc_pin_is_high(void)
{
    uint32_t v = readl(pm_ext_dcdc_cfg_addr());

    return (reg_get_bits(v, GLB_REG_GPIO_0_FUNC_SEL) == GPIO_FUN_GPIO) &&
           (v & GLB_REG_GPIO_0_OE_MSK) && (v & GLB_REG_GPIO_0_O_MSK);
}

static uint8_t pm_ldo11_soc_code(void)
{
    return (uint8_t)((readl(PM_HBN_GLB_ADDR) >> 16) & 0xFu);
}

/* Raise LDO11 SOC one code per ms up to target. Used while the core may be
 * running on LDO11 (DCDC off or unknown), so the rail never steps 0.1 V. */
static void pm_ldo11_soc_step_up(uint8_t target)
{
    uint8_t code = pm_ldo11_soc_code();

    while (code < target) {
        code++;
        HBN_Set_Ldo11_Soc_Vout(code);
        arch_delay_ms(1);
    }
}
#endif /* PM_EXT_DCDC_GPIO */

void pm_ext_dcdc_on(void)
{
#ifdef PM_EXT_DCDC_GPIO
    uint8_t was_high = pm_ext_dcdc_pin_is_high();

    /* Safe floor first: if the DCDC is off the core is on LDO11 right now. */
    pm_ldo11_soc_step_up(PM_LDO11_CODE_1V10);
    pm_ext_dcdc_pin_write(1);
    AON_Output_Float_DCDC18();
    if (was_high) {
        /* The DCDC never stopped (pad kept through PDS): it carries the core,
         * so the LDO11 target can drop straight away, no awake time spent. */
        HBN_Set_Ldo11_Rt_Vout(PM_LDO11_CODE_1V00);
        HBN_Set_Ldo11_Soc_Vout(PM_LDO11_CODE_1V00);
        return;
    }
    arch_delay_ms(PM_EXT_DCDC_START_MS);
    /* The DCDC (above 1.10 V) carries the core: LDO11 below it drops out. */
    HBN_Set_Ldo11_Rt_Vout(PM_LDO11_CODE_1V05);
    HBN_Set_Ldo11_Soc_Vout(PM_LDO11_CODE_1V05);
    arch_delay_ms(1);
    HBN_Set_Ldo11_Rt_Vout(PM_LDO11_CODE_1V00);
    HBN_Set_Ldo11_Soc_Vout(PM_LDO11_CODE_1V00);
#endif
}

void pm_ext_dcdc_off(uint8_t rt_code)
{
#ifdef PM_EXT_DCDC_GPIO
    pm_ldo11_soc_step_up(PM_LDO11_CODE_1V10);
    HBN_Set_Ldo11_Rt_Vout(rt_code);
    arch_delay_ms(1);
    pm_ext_dcdc_pin_write(0);
#else
    (void)rt_code;
#endif
}

void pm_ext_dcdc_before_hbn(void)
{
#ifdef PM_EXT_DCDC_GPIO
    /* Hibernate powers the core domain down; a DCDC left on keeps feeding it.
     * The SW POR that enters HBN resets the pad, so turn the DCDC off while
     * the CPU still runs, and leave LDO11 SOC at 1.10 V for the cold boot. */
    pm_ext_dcdc_off(PM_LDO11_CODE_1V10);
#endif
}

void pm_ext_dcdc_before_pds(void)
{
#ifdef PM_EXT_DCDC_GPIO
    if (s_ext_dcdc_pds_keep && pm_ext_dcdc_pin_is_high()) {
        /* DCDC stays on. LDO11 is off in PDS anyway (ldo11Off); SOC at 1.10 V
         * only matters on the wake, where it keeps the core safe if the pad
         * did not survive. No delay: the DCDC is carrying the rail. */
        HBN_Set_Ldo11_Soc_Vout(PM_LDO11_CODE_1V10);
    } else {
        pm_ext_dcdc_off((uint8_t)CONFIG_LP_LDO11_RT_SEL);
    }
#endif
}

void pm_ext_dcdc_after_wake(void)
{
#ifdef PM_EXT_DCDC_GPIO
    pm_ext_dcdc_on();
#endif
}

void pm_ext_dcdc_set_pds_keep(uint8_t keep)
{
#ifdef PM_EXT_DCDC_GPIO
    s_ext_dcdc_pds_keep = keep ? 1u : 0u;
#else
    (void)keep;
#endif
}

int pm_ext_dcdc_get_state(uint8_t *pin, uint8_t *level, uint8_t *pds_keep,
                          uint8_t *soc_code, uint8_t *rt_code)
{
#ifdef PM_EXT_DCDC_GPIO
    uint32_t glb = readl(PM_HBN_GLB_ADDR);

    *pin = (uint8_t)PM_EXT_DCDC_PIN;
    *level = pm_ext_dcdc_pin_is_high();
    *pds_keep = s_ext_dcdc_pds_keep;
    *soc_code = (uint8_t)((glb >> 16) & 0xFu);
    *rt_code = (uint8_t)((glb >> 24) & 0xFu);
    return 0;
#else
    (void)pin; (void)level; (void)pds_keep; (void)soc_code; (void)rt_code;
    return -1;
#endif
}

void pm_ldo11_use_ext_dcdc(void)
{
    /* LDO11 SOC [19:16] and RT [27:24] to 1.05 V, then 1.00 V, below the
     * external 1.1 V so that rail carries the core load. With the GPIO
     * enable, the DCDC is switched on first (pm_ext_dcdc_on). */
#if defined(IPRO6)
#ifdef PM_EXT_DCDC_GPIO
    pm_ext_dcdc_on();
#else
    AON_Output_Float_DCDC18();
    HBN_Set_Ldo11_Rt_Vout(PM_LDO11_CODE_1V05);
    HBN_Set_Ldo11_Soc_Vout(PM_LDO11_CODE_1V05);
    arch_delay_ms(1);
    HBN_Set_Ldo11_Rt_Vout(PM_LDO11_CODE_1V00);
    HBN_Set_Ldo11_Soc_Vout(PM_LDO11_CODE_1V00);
#endif
#endif
}

/* Legacy sleep paths force-select RC32K on entry unless an application takes
 * explicit ownership with pm_pds_set_32k_src().  The controller qualification
 * path does that before rwip_init(): it selects XTAL32K, measures it against
 * XTAL32M, and falls back to calibrated RC32K only when the measured error
 * exceeds the BLE sleep-clock budget.  Do not reintroduce unconditional RC
 * selection in the IPRO7 controller path; current hardware PDS wake validation
 * is based on the selected/qualified 32 kHz source, not a hardcoded RC path. */
static uint8_t s_32k_force_rc = 1;
static uint8_t s_32k_use_xtal = 0;

void pm_pds_set_32k_src(uint8_t use_xtal, uint32_t settle_ms)
{
    if (use_xtal) {
        HBN_Power_On_Xtal_32K();
        if (settle_ms) {
            arch_delay_ms(settle_ms);
        }
        HBN_32K_Sel(HBN_32K_XTAL);
        s_32k_use_xtal = 1;
    } else {
        /* Same operation, different spelling per chip: IPRO6 calls it
         * HBN_Keep_On_RC32K(), IPRO7 HBN_Power_On_RC32K(). Neither header
         * declares the other, so an unguarded call breaks the sibling build —
         * boot2 compiles this file for BOTH chips. */
#if defined(IPRO6)
        HBN_Keep_On_RC32K();
#else
        HBN_Power_On_RC32K();
#endif
        HBN_32K_Sel(HBN_32K_RC);
        s_32k_use_xtal = 0;
    }
    s_32k_force_rc = 0;
}

void pm_pds_get_32k_src(uint8_t *use_xtal, uint8_t *forced_rc)
{
    if (use_xtal) {
        /* HBN_CTL is not the selector — F32K_SEL is HBN_GLB[4:3]. */
        uint32_t sel = reg_get_bits(readl(HBN_BASE + HBN_GLB_OFFSET), HBN_F32K_SEL);
        *use_xtal = (uint8_t)(sel == HBN_32K_XTAL);
    }
    if (forced_rc) {
        *forced_rc = s_32k_force_rc;
    }
}

/* -----------------------------------------------------------------------
 * PDS entry
 * ----------------------------------------------------------------------- */

/**
 * @brief Configure hardware and enter PDS sleep.
 *
 * @param cfg  Pointer to PM_PDS_CFG_Type (cast to uint32_t* for legacy API).
 *
 * Flow:
 *   1. If PSRAM present — put PSRAM into hybrid-sleep, adjust avdd14/bgSys
 *   2. Select PDS level configuration struct
 *   3. Program PDS hardware and issue WFI
 *   4. On wakeup, execution resumes after WFI (if cpuRst=1, bootrom runs first)
 */
void ATTR_TCM_SECTION pm_pds_enable(uint32_t *cfg)
{
    PM_PDS_CFG_Type *p = (PM_PDS_CFG_Type *)cfg;
    PDS_DEFAULT_LV_CFG_Type *pPdsCfg = NULL;
    PDS_DEFAULT_LV_CFG_Type pdsCfgEffective;
#if !defined(IPRO6)
    /* An aborted power-down returns here: give the caller back its own
     * interrupt state (hal_lp_enter() enters with MIE=0 and may still be on
     * its LP stack), not unconditionally enabled interrupts. */
    unsigned long saved_mie;

    __asm__ volatile("csrr %0, mstatus" : "=r"(saved_mie) :: "memory");
    saved_mie &= 0x8UL; /* MSTATUS_MIE */
#endif

#if defined(CONFIG_USE_PSRAM) && !defined(IPRO6)
    /* IPRO6 has no internal PSRAM, and this keep-alive uses registers/fields
     * (PDS_PSRAM_IEOE/O offsets, pdsCtl.avdd14Off) that exist only on chips
     * with an on-die PSRAM controller — so it is excluded from IPRO6 builds.
     *
     * hal_lp_enter() already performs a broad cache clean/invalidate before
     * it starts the PDS entry sequence, but more state is written afterwards:
     * LP parameters, saved CPU context, task stack spill, and possibly
     * controller/host state reached through late callbacks.  Wake-up later
     * invalidates D-cache unconditionally, so any dirty cacheable PSRAM line
     * not written back before PSRAM hybrid-sleep can be lost and reappear as
     * stale controller state after resume.  Do the final write-back at the
     * last point before PSRAM is parked. */
    pm_pds_hbn_arm_diag[34] = UINT32_C(0x50434c4e); /* "PCLN" */
    L1C_DCACHE_CLEAN();
    __RWMB();
    pm_pds_hbn_arm_diag[35] = UINT32_C(0x50434c44); /* "PCLD" */

    /* Put PSRAM into hybrid-sleep and float its I/O pins */
    hal_psram_enter_hybridsleep();
    GLB_Set_PSRAMB_CLK_Sel(DISABLE, GLB_PSRAMB_PLL_480M, 0);
    writel(0xfff << 16, PDS_BASE + PDS_PSRAM_IEOE_OFFSET);
    writel(0xfff << 0,  PDS_BASE + PDS_PSRAM_O_OFFSET);

#elif !defined(IPRO6)
    /* Same write-back without PSRAM: hal_lp_enter() cleans D-cache before it
     * saves its wake context, the wake path invalidates it, and PDS31 powers
     * the cache off in between.  Anything written to cacheable OCRAM after
     * that first clean would otherwise be lost on wake. */
    L1C_DCACHE_CLEAN();
    __RWMB();
#endif

    cpu_global_irq_disable();
    PM_TRACE('M');

    switch (p->pdsLevel) {
    case PM_PDS_LEVEL_31:
        /* On IPRO6 this selector maps to the single pds15-equivalent config;
         * IPRO7 keeps pdsCfgLevel31. */
#if defined(IPRO6)
        pPdsCfg = &pdsCfgLevel15;
#else
        pPdsCfg = &pdsCfgLevel31;
#endif
        break;
    default:
        cpu_global_irq_enable();
        return;
    }
    PM_TRACE('N');

    /* Work on a per-entry copy.  BLE connected-PDS and PSRAM self-refresh are
     * application/product policies layered onto this single sleep transaction;
     * they must not mutate the BSP level-31 defaults globally.  Otherwise an
     * app that disables BLE PDS after one cycle would silently keep the prior
     * RF/BZ/MISC settings for every later pm_pds_mode_enter(). */
    memcpy(&pdsCfgEffective, pPdsCfg, sizeof(pdsCfgEffective));
    pPdsCfg = &pdsCfgEffective;

#if defined(IPRO6)
    pm_pds_xtal_policy_apply(pPdsCfg);
#endif

#if defined(CONFIG_USE_PSRAM) && !defined(IPRO6)
    /* PSRAM needs AVDD14 and bandgap to stay on for self-refresh. */
    pPdsCfg->pdsCtl.avdd14Off = 0;
    pPdsCfg->pdsCtl.bgSysOff = 0;
#endif

#if defined(HAL_PM_DOMAIN_POLICY)
    pm_pds_apply_ble_ctlr_domain_override(pPdsCfg);
#endif
    /* Raw register content about to be written, in case the config struct
     * itself is somehow different from the known-good standalone case.
     * memcpy rather than a pointer cast: the bitfield structs alias uint32_t
     * for the writel() calls inside PDS_Force_Config()/PDS_Enable() too, but
     * -Werror=strict-aliasing only flags it through an explicit dereference
     * here, not through their own (uint32_t *)cfg parameter types. */
    {
        uint32_t word;

        memcpy(&word, &pPdsCfg->pdsCtl, sizeof(word));
        pm_pds_last_domain_words[0] = word;
        pm_pds_hbn_arm_diag[15] = word;
        PM_TRACE_HEX(word);
        memcpy(&word, &pPdsCfg->pdsCtl2, sizeof(word));
        pm_pds_last_domain_words[1] = word;
        pm_pds_hbn_arm_diag[16] = word;
        PM_TRACE_HEX(word);
        memcpy(&word, &pPdsCfg->pdsCtl3, sizeof(word));
        pm_pds_last_domain_words[2] = word;
        pm_pds_hbn_arm_diag[17] = word;
        PM_TRACE_HEX(word);
        memcpy(&word, &pPdsCfg->pdsCtl4, sizeof(word));
        pm_pds_last_domain_words[3] = word;
        pm_pds_hbn_arm_diag[18] = word;
        PM_TRACE_HEX(word);
    }
    pm_pds_hbn_arm_diag[14] =
#if defined(HAL_PM_DOMAIN_POLICY)
        pm_pds_diag_domain_override;
#else
        0U;
#endif
    pm_pds_hbn_arm_diag[29] =
#if defined(HAL_PM_DOMAIN_POLICY)
        pm_pds_ble_ctlr_domain_policy;
#else
        0U;
#endif
    PM_TRACE_HEX(p->sleepTime);

#if defined(HAL_PM_DOMAIN_POLICY) && defined(CONFIG_OCRAM_NORET_SPLIT)
    if (p->ocramRetetion &&
        ((pm_pds_ble_ctlr_domain_policy &
          PM_PDS_BLE_CTLR_DOMAIN_POLICY_SAFE_OCRAM) != 0U)) {
        pm_pds_config_ocram_safe_retention();
    }
#endif
#if !defined(IPRO6)
    /* The state the PDS starts from (the core is normally gone inside
     * PDS_Default_Level_Config(), so nothing after it is recorded): HBN IRQ
     * status - a wake source already asserted here never makes an edge -,
     * HBN_CTL, the RTC now (low word, latched) and the compare readback. */
    {
        uint32_t lo;
        uint32_t hi;

        HBN_Get_RTC_Timer_Val(&lo, &hi);
        pm_pds_hbn_arm_diag[9] = readl(HBN_BASE + HBN_IRQ_STAT_OFFSET);
        pm_pds_hbn_arm_diag[10] = readl(HBN_BASE + HBN_CTL_OFFSET);
        pm_pds_hbn_arm_diag[11] = lo;
        pm_pds_hbn_arm_diag[12] = readl(HBN_BASE + HBN_TIME_L_OFFSET);
        pm_pds_hbn_arm_diag[13] = readl(PDS_BASE + PDS_INT_OFFSET);
    }
#endif
    PDS_Default_Level_Config(pPdsCfg, p->sleepTime);
    /* Index 0 is no longer consumed after the RTC arm sequence and, unlike
     * stage index 8, the LP wake framework does not overwrite it. */
    pm_pds_hbn_arm_diag[0] = readl(PDS_BASE + PDS_CTL_OFFSET);
    pm_pds_last_domain_words[4] = readl(PDS_BASE + PDS_CTL_OFFSET);
    pm_pds_last_domain_words[5] = readl(PDS_BASE + PDS_CTL2_OFFSET);
    pm_pds_last_domain_words[6] = readl(PDS_BASE + PDS_CTL3_OFFSET);
    pm_pds_last_domain_words[7] = readl(PDS_BASE + PDS_CTL4_OFFSET);
    pm_pds_hbn_arm_diag[19] = pm_pds_last_domain_words[4];
    pm_pds_hbn_arm_diag[20] = pm_pds_last_domain_words[5];
    pm_pds_hbn_arm_diag[21] = pm_pds_last_domain_words[6];
    pm_pds_hbn_arm_diag[22] = pm_pds_last_domain_words[7];
    pm_pds_hbn_arm_diag[23] = readl(PDS_BASE + PDS_STAT_OFFSET);
    pm_pds_clean_hbn_diag();
    PM_TRACE('O');

    /*
     * Neutralize the machine-timer (CLINT mtimecmp) before issuing WFI.
     *
     * cpu_global_irq_disable() only clears mstatus.MIE — it does NOT stop the
     * FreeRTOS tick. RISC-V WFI wakes on any pending interrupt (mip & mie)
     * regardless of MIE, so a still-pending MTIP makes __WFI() fall through
     * immediately: the core never enters the WFI low-power state, np_wfi never
     * asserts, and the PDS controller never powers down. Pushing the compare
     * to its maximum keeps MTIP clear so WFI actually stalls and PDS engages.
     * The wakeup itself comes from the separate 32 kHz PDS/HBN RTC compare
     * programmed in pm_pds_mode_enter().
     *
     * On a SUCCESSFUL power-down the CPU cold-restarts and startup re-arms the
     * tick, so nothing needs restoring. The hazard is the other case: parking
     * mtimecmp at its maximum removes the only thing that can wake this core if
     * PDS does NOT engage, and then the stall is unrecoverable in software --
     * the CPU sits in WFI with its wake source disabled by the instruction two
     * lines above it, and only a hardware reset returns. On a board with no
     * reset pin wired that costs a rail cycle every time.
     *
     * A BOUNDED compare keeps both properties: 50 ms is far beyond the
     * microseconds PDS needs to take the core, so MTIP cannot go pending before
     * the power-down and cannot spoil it; and if PDS never takes the core, the
     * timer fires, WFI returns, and the abort becomes visible ('#' below)
     * instead of fatal.
     *
     * Same discipline as the reference SDK sleep hook, which re-enables
     * the timer interrupt on every path that does not sleep -- generalised here
     * to the path that cannot re-enable anything because it never returns.
     */
#if defined(IPRO6)
    {
        /* Machine timer is 1 MHz on IPRO6 (configSYSTICK_CLOCK_HZ). */
        const uint64_t PDS_WFI_FALLBACK_TICKS = 50000ULL;
        uint64_t saved_cmp = SysTimer_GetCompareValue();
        /* Reference-driver pre-process discipline: the wifipllOff config bit is
         * broken (see its comment above), so take the PLL down in SOFTWARE.
         * Root must leave the PLL first — killing the PLL under a core
         * running from it stops the CPU dead (lp_fw.c makes the same point).
         * root = XCLK = RC32M (HBN_GLB[1:0] = 0) is exactly the state
         * hal_lp_main's first writes establish on every wake anyway. The
         * WIFIPLL cfg regs sit behind the CCI bridge — CCI AHB clock on
         * first (idempotent; same as hal_lp_restore_sys_clk). */
        uint32_t saved_glb = readl(0x3008F030u);
#else
    /* IPRO7: the software PLL-off / bounded-fallback sequence above is IPRO6
     * mask-ROM + HBN specific (RomDriver_GLB_Power_Off_WIFIPLL, HBN_Get_Xtal_Type
     * do not exist here). Keep the pre-2026-09-12 behaviour: park mtimecmp and
     * let the PDS sequencer take the core. */
    {
        /* A one-shot bounded fallback (pm_pds_wfi_fallback_set()) makes a
         * power-down that never engages return here instead of stalling;
         * hal_lp_enter() then reports HAL_LP_ERR_ENTRY_ABORTED. */
        uint64_t fallback = s_pm_pds_wfi_fallback;
        uint64_t saved_cmp = SysTimer_GetCompareValue();

        s_pm_pds_wfi_fallback = 0U;
        SysTimer_SetCompareValue((fallback != 0U) ? (SysTimer_GetLoadValue() + fallback)
                                                  : 0xFFFFFFFFFFFFFFFFULL);
#endif

#if PM_PDS_WFI_TRACE
    /* Diagnostic only, default off. Bisects a hang where hal_lp_enter() never
     * returns: this file has no unbounded busy-wait anywhere in the entry
     * path, so __WFI() is the only place the CPU can actually park. 'W'
     * proves execution reached this instruction; 'w' proves WFI fell through
     * without the PDS controller ever powering the core down (a config or
     * pending-interrupt issue, still inside this C function). 'W' with no
     * 'w' and no wake-side trace afterward means the CPU truly parked here
     * and the failure is in the PDS/HBN hardware sequencer or the bootrom
     * wake jump — outside anything software can single-step or print through,
     * since nothing runs on this core again until either wake succeeds or the
     * board is reset.
     *
     * The queue-and-go version of this (no drain) shipped first and produced
     * an ambiguous result: no 'W' printed, which could mean either "never
     * reached this line" or "reached it, but MISC/UART lost power before the
     * shift register finished clocking the byte out" — queuing into the FIFO
     * is not the same as the byte having left the pin. Draining here closes
     * that gap: bounded so it cannot itself hang (same discipline as
     * lp_trace_drain() in lp_test_power.c), and short enough — a handful of
     * bit-times at any UART baud rate in use — to be very unlikely to be
     * itself the difference between a run that hangs and one that does not.
     *
     * Register offsets duplicated from lp_uart.c, which keeps them
     * file-private. */
    {
        volatile uint32_t *tx_cnt = (volatile uint32_t *)(UART0_BASE + 0x84);
        volatile uint32_t *tx_wr = (volatile uint32_t *)(UART0_BASE + 0x88);
        uint32_t spin;

        if ((*tx_cnt & 0x1Fu) != 0u) {
            *tx_wr = (uint32_t)'W';
        }
        spin = 200000;
        while ((*tx_cnt & 0x1Fu) != 0x1Fu && --spin) {
            /* Wait for the FIFO to report empty (0x1F = all slots free). */
        }
    }
#endif

#if defined(IPRO6)
        SysTimer_SetCompareValue(SysTimer_GetLoadValue() + PDS_WFI_FALLBACK_TICKS);
        writel(saved_glb & ~3u, 0x3008F030u);
        /* Move the SF clock off the PLL BEFORE killing it. On the session's
         * FIRST entry SF_CFG0 still carries the cold-boot MUXPLL_80M select;
         * powering the PLL off under it kills the flash controller's clock
         * mid-transaction (the reference driver is immune only because its pre-process
         * powers the flash down first). XTAL leg, proper EN-off sequence. */
        writel(readl(0x30000170u) & ~(1u << 11), 0x30000170u);
        writel(0x00004000u, 0x30000170u);
        writel(0x00004800u, 0x30000170u);
        writel(readl(0x30000580u) | (1u << 4), 0x30000580u);
        RomDriver_GLB_Power_Off_WIFIPLL();
#endif

        __WFI();

#if defined(IPRO6)
        /* Aborted power-down: bring the PLL back with the full mask-ROM
         * bring-up (the bare Power_On without the off->ref-sel->on->lock
         * sequence is what "unable to power on after wakeup" is about),
         * and only then hand the root back to it. */
        {
            uint8_t xtalType = GLB_XTAL_NONE;

            HBN_Get_Xtal_Type(&xtalType);
            RomDriver_GLB_Power_On_XTAL_And_PLL_CLK(xtalType, GLB_PLL_WIFIPLL);
        }
        writel(saved_glb, 0x3008F030u);
#endif
        /* Reached only when the power-down aborted or the fallback fired (a
         * real PDS wake resets the core into the HBN stub): the caller's
         * compare back.  One already in the past just makes MTIP fire at
         * once, which is exactly the wanted "restart the tick" behaviour. */
        SysTimer_SetCompareValue(saved_cmp);
    }

#if PM_PDS_WFI_TRACE
    {
        volatile uint32_t *tx_cnt = (volatile uint32_t *)(UART0_BASE + 0x84);
        volatile uint32_t *tx_wr = (volatile uint32_t *)(UART0_BASE + 0x88);

        if ((*tx_cnt & 0x1Fu) != 0u) {
            *tx_wr = (uint32_t)'w';
        }
    }
#endif

#if defined(IPRO6)
    /* Wake-trace (debug scaffold 2026-08-03): a real PDS wake is a CPU reset
     * into the HBN stub — execution NEVER resumes here. Seeing '#' therefore
     * means the power-down aborted / WFI fell through. */
    {
        extern void lp_dbg_putc(char c);

        lp_dbg_putc('#');
    }

    cpu_global_irq_enable();
#else
    if (saved_mie != 0UL) {
        cpu_global_irq_enable();
    }
#endif
}

/* -----------------------------------------------------------------------
 * PDS mode public API
 * ----------------------------------------------------------------------- */


/* -----------------------------------------------------------------------
 * PDS GPIO wakeup
 *
 * PDS31 resets and clock-gates PD_CORE_MISC_DIG but leaves the GPIO pad logic
 * powered, so any of GPIO0..41 can wake it - unlike HBN, where only the ten
 * AON pads have a path. The hardware groups the pins four at a time and the
 * trigger is per group, so pins in one group necessarily share a trigger.
 *
 * IPRO7 only. PDS_GPIO_GROUP_SET_Type, PDS_GPIO_Cfg_Type, PDS_Set_GPIO_Pad_Cfg
 * and the PDS_GPIO_* register offsets exist in bsp/drivers/ipro7_soc alone, and
 * the one caller (apps/multimedia/ipro_pdm_mic_demo) is an IPRO7 app, so the
 * whole section compiles out rather than growing IPRO6 stubs. The arm() call in
 * pm_pds_mode_enter() is already inside that function's !IPRO6 region.
 * ----------------------------------------------------------------------- */
#if !defined(IPRO6)
static uint64_t s_pds_gpio_wake_mask;
static uint8_t  s_pds_gpio_wake_trig[PDS_GPIO_GROUP_SET_GPIO40_GPIO43 + 1];
static uint32_t s_pds_gpio_wake_groups;

/*
 * PDS_GPIO_INT_MASK and PDS_GPIO_STAT are packed: bits [9:0] are GPIO0..9 and
 * bits [31:10] are GPIO20..41 - GPIO10..19 have no PDS interrupt (register
 * table; same mapping as the vendor PDS_Set_GPIO_Pad_IntMask). The PU/PD/IE
 * registers are one bit per pin. Using the pin number as the bit left every
 * GPIO20..41 wake masked: Reef V4 SW4 (GPIO27) never woke, because bit 27 is
 * GPIO37. GPIO0..9 map to themselves, which is why GPIO5/6/7 always worked.
 */
static inline uint32_t pm_pds_gpio_int_bit(uint8_t pin)
{
    return (pin <= 9U) ? pin : (uint32_t)(pin - 10U);
}

/*
 * HBN pin wake into PDS, for the pads PDS has no interrupt group for
 * (GPIO10..19). Measured on a Reef V4 (IPRO7AI) with the shell's m/p
 * commands, driving a pad low under AON control and reading HBN_IRQ_STAT
 * with every pin unmasked:
 *   - HBN_PAD_CTRL_0/1 (AON control, IE/SMT, PU/PD/OE) are indexed pin - 10.
 *   - HBN_IRQ_MODE.hbn_pin_wakeup_mask [14:4] and HBN_IRQ_STAT [10:0] are
 *     indexed pin - 10 too (GPIO10 = bit 0, GPIO11 = bit 1). drv_hbn.h's
 *     HBN_INT_GPIO9 = 0 order does not hold on IPRO7.
 *   - Status bits 2..10 read active at idle (pads not under AON input
 *     control), so all eleven mask bits stay set except the armed ones; with
 *     only ten masked the part woke ~0.1 s after entering PDS.
 *   - hbn_pin_wakeup_option [15] = 1 restricts pin wake to HBN mode, and it
 *     read 1 at run time: it is cleared here or PDS never sees the pin.
 *   - hbn_pin_wakeup_mode follows the register table (1010 = async low),
 *     not drv_hbn.h's HBN_GPIO_INT_Trigger_Type (6 = 0110, not async).
 * The pin wake drives HBN_IRQ_OUT, which PDS takes as a wake source.
 * Verified on GPIO10/11 (Reef SW3/SW5) only; GPIO12..17 follow the same
 * index but are untested.
 */
static uint16_t s_pds_hbn_wake_bits;

int pm_pds_hbn_pin_wakeup_set(uint8_t pin)
{
    if (pin < 10U || pin > 17U) {
        return -1;
    }
    s_pds_hbn_wake_bits |= (uint16_t)(1U << (pin - 10U));
    return 0;
}

void pm_pds_hbn_pin_wakeup_clear(void)
{
    s_pds_hbn_wake_bits = 0U;
}

void pm_pds_hbn_pin_release(uint8_t pin)
{
    uint32_t bit, v;

    if (pin < 10U || pin > 17U) {
        return;
    }
    bit = 1UL << (pin - 10U);
    v = readl(HBN_BASE + HBN_PAD_CTRL_0_OFFSET);
    v &= ~((bit << HBN_REG_EN_AON_CTRL_GPIO_7_0_POS) | (bit << HBN_REG_AON_GPIO_IE_SMT_POS));
    writel(v, HBN_BASE + HBN_PAD_CTRL_0_OFFSET);
    v = readl(HBN_BASE + HBN_PAD_CTRL_1_OFFSET);
    v &= ~((bit << HBN_REG_AON_GPIO_PU_POS) | (bit << HBN_REG_AON_GPIO_PD_POS) |
           (bit << HBN_REG_AON_GPIO_OE_POS));
    writel(v, HBN_BASE + HBN_PAD_CTRL_1_OFFSET);
    writel(readl(HBN_BASE + HBN_IRQ_MODE_OFFSET) | (0x7FFU << 4), HBN_BASE + HBN_IRQ_MODE_OFFSET);
    writel(bit, HBN_BASE + HBN_IRQ_CLR_OFFSET);
    writel(0x0U, HBN_BASE + HBN_IRQ_CLR_OFFSET);
}

/* After the blanket mask/clear in pm_pds_mode_enter(): the pads input (IE/SMT)
 * with pull-up under AON control, async LOW level (HBN has no clock for the
 * sync modes), unmasked, not limited to HBN, and HBN_IRQ_OUT as a PDS wake
 * source. The AON control survives the wake reset: hand the pad back to GLB
 * with pm_pds_hbn_pin_release() before using it as a GPIO again. */
static void pm_pds_hbn_pin_wakeup_arm(void)
{
    uint32_t v;
    uint32_t aon = s_pds_hbn_wake_bits;

    if (aon == 0U) {
        return;
    }
    v = readl(HBN_BASE + HBN_PAD_CTRL_1_OFFSET);
    v &= ~(aon << HBN_REG_AON_GPIO_OE_POS);
    v &= ~(aon << HBN_REG_AON_GPIO_PD_POS);
    v |= aon << HBN_REG_AON_GPIO_PU_POS;
    writel(v, HBN_BASE + HBN_PAD_CTRL_1_OFFSET);
    v = readl(HBN_BASE + HBN_PAD_CTRL_0_OFFSET);
    v |= aon << HBN_REG_AON_GPIO_IE_SMT_POS;
    v |= aon << HBN_REG_EN_AON_CTRL_GPIO_7_0_POS;
    writel(v, HBN_BASE + HBN_PAD_CTRL_0_OFFSET);

    v = readl(HBN_BASE + HBN_IRQ_MODE_OFFSET);
    v &= ~0xFU;
    v |= 0xAU;                                     /* async low level */
    v |= 0x7FFU << 4;                              /* mask all eleven ... */
    v &= ~((uint32_t)s_pds_hbn_wake_bits << 4);    /* ... but the armed ones */
    v &= ~(1U << 15);                              /* not HBN-only */
    writel(v, HBN_BASE + HBN_IRQ_MODE_OFFSET);
    PDS_Wakeup_Src_En(PDS_WAKEUP_SRC_HBN_IRQ_OUT, 1);
}

static int pm_pds_gpio_group(uint8_t pin, PDS_GPIO_GROUP_SET_Type *grp)
{
    if (pin <= 3U)                     { *grp = PDS_GPIO_GROUP_SET_GPIO0_GPIO3;   return 0; }
    if (pin >= 4U  && pin <= 7U)       { *grp = PDS_GPIO_GROUP_SET_GPIO4_GPIO7;   return 0; }
    if (pin >= 8U  && pin <= 9U)       { *grp = PDS_GPIO_GROUP_SET_GPIO8_GPIO9;   return 0; }
    if (pin >= 20U && pin <= 23U)      { *grp = PDS_GPIO_GROUP_SET_GPIO20_GPIO23; return 0; }
    if (pin >= 24U && pin <= 27U)      { *grp = PDS_GPIO_GROUP_SET_GPIO24_GPIO27; return 0; }
    if (pin >= 28U && pin <= 31U)      { *grp = PDS_GPIO_GROUP_SET_GPIO28_GPIO31; return 0; }
    if (pin >= 32U && pin <= 35U)      { *grp = PDS_GPIO_GROUP_SET_GPIO32_GPIO35; return 0; }
    if (pin >= 36U && pin <= 39U)      { *grp = PDS_GPIO_GROUP_SET_GPIO36_GPIO39; return 0; }
    if (pin >= 40U && pin <= 41U)      { *grp = PDS_GPIO_GROUP_SET_GPIO40_GPIO43; return 0; }
    /* GPIO10..19 have no PDS interrupt group in this part. */
    return -1;
}

int pm_pds_gpio_wakeup_set(uint8_t pin, uint8_t trigger)
{
    PDS_GPIO_GROUP_SET_Type grp;
    PDS_GPIO_Cfg_Type pad;

    if (pin > 41U || pm_pds_gpio_group(pin, &grp) != 0) {
        return -1;
    }

    /*
     * During PDS the pads are driven from PDS's own PU/PD/IE registers, not
     * from the ordinary GPIO configuration. Without ie_en the input buffer is
     * off and the pin's level simply is not observed, so the wake never fires
     * however the trigger is programmed - which is exactly what grounding the
     * pin produced: nothing.
     *
     * The pull-up is enabled even when the board already has one. Measured on
     * an EVB whose buttons carry a 20k pull-up: with PDS_GPIO_PU_SET clear,
     * PDS_GPIO_STAT read 0 for those pins both released and grounded - the
     * PDS domain does not see the external pull. Against a LOW-level trigger
     * that reads as "already asserted", so the part woke the instant sleep was
     * armed. Callers that genuinely need a pull-down should get an argument
     * for it rather than have this guess.
     */
    pad.ie_en = 1U;
    pad.oe_en = 0U;
    pad.pu_en = 1U;
    pad.pd_en = 0U;
    if (PDS_Set_GPIO_Pad_Cfg((PDS_GPIO_Type)pin, &pad) != 0) {
        return -1;
    }
    s_pds_gpio_wake_mask |= (uint64_t)1U << pin;
    s_pds_gpio_wake_trig[grp] = trigger;
    s_pds_gpio_wake_groups |= 1U << (uint32_t)grp;
    return 0;
}

void pm_pds_gpio_wakeup_clear(void)
{
    s_pds_gpio_wake_mask = 0U;
    s_pds_gpio_wake_groups = 0U;
}

void pm_pds_gpio_wakeup_unset(uint8_t pin)
{
    PDS_GPIO_GROUP_SET_Type grp;
    uint64_t group_pins = 0U;

    if (pin > 41U || pm_pds_gpio_group(pin, &grp) != 0) {
        return;
    }
    s_pds_gpio_wake_mask &= ~((uint64_t)1U << pin);
    for (uint8_t p = 0U; p <= 41U; p++) {
        PDS_GPIO_GROUP_SET_Type g;

        if ((pm_pds_gpio_group(p, &g) == 0) && (g == grp)) {
            group_pins |= (uint64_t)1U << p;
        }
    }
    if ((s_pds_gpio_wake_mask & group_pins) == 0U) {
        s_pds_gpio_wake_groups &= ~(1U << (uint32_t)grp);
    }
}

static void pm_pds_gpio_wakeup_arm(void);

void pm_pds_gpio_wakeup_dump(void)
{
    /* Apply the arming first: mask, trigger and wake-source enables are all
     * programmed by the entry path, so a dump taken before that shows the
     * unarmed state and says nothing about what sleep would see. */
    pm_pds_gpio_wakeup_arm();

    uint32_t stat = readl(PDS_BASE + PDS_GPIO_STAT_OFFSET);
    uint32_t ie   = readl(PDS_BASE + PDS_GPIO_IE_SET_OFFSET);
    uint32_t mask = readl(PDS_BASE + PDS_GPIO_INT_MASK_OFFSET);
    uint32_t trig = readl(PDS_BASE + PDS_GPIO_INT_SET_OFFSET);
    uint32_t pu   = readl(PDS_BASE + PDS_GPIO_PU_SET_OFFSET);

    printf("\r\nPDS_GPIO_STAT     0x%08lx  (interrupt status, [9:0] GPIO0-9, [31:10] GPIO20-41)\r\n",
           (unsigned long)stat);
    printf("PDS_GPIO_IE_SET   0x%08lx  (1 = input buffer on)\r\n",
           (unsigned long)ie);
    printf("PDS_GPIO_INT_MASK 0x%08lx  (1 = masked, same packing as STAT)\r\n",
           (unsigned long)mask);
    printf("PDS_GPIO_INT_SET  0x%08lx  (4 bits per group of pins)\r\n",
           (unsigned long)trig);
    printf("PDS_GPIO_PU_SET   0x%08lx\r\n", (unsigned long)pu);
    printf("armed mask        0x%08lx\r\n",
           (unsigned long)(uint32_t)s_pds_gpio_wake_mask);
    printf("wake src GPIO_IRQ %d   PDS_IO_INT %d   HBN %d   WDG %d\r\n",
           PDS_Get_Wakeup_Src(PDS_WAKEUP_SRC_GPIO_IRQ),
           PDS_Get_Wakeup_Src(PDS_WAKEUP_SRC_PDS_IO_INT),
           PDS_Get_Wakeup_Src(PDS_WAKEUP_SRC_HBN_IRQ_OUT),
           PDS_Get_Wakeup_Src(PDS_WAKEUP_SRC_WDG_TIMEOUT));
    for (uint8_t pin = 0U; pin <= 41U; pin++) {
        if ((s_pds_gpio_wake_mask & ((uint64_t)1U << pin)) == 0U) {
            continue;
        }
        printf("  GPIO%u  pds_int %lu  masked %lu\r\n", pin,
               (unsigned long)((stat >> pm_pds_gpio_int_bit(pin)) & 1U),
               (unsigned long)((mask >> pm_pds_gpio_int_bit(pin)) & 1U));
    }
}

int pm_pds_gpio_wakeup_source(void)
{
    for (uint8_t pin = 0U; pin <= 41U; pin++) {
        if ((s_pds_gpio_wake_mask & ((uint64_t)1U << pin)) == 0U) {
            continue;
        }
        if (readl(PDS_BASE + PDS_GPIO_STAT_OFFSET) & (1U << pm_pds_gpio_int_bit(pin))) {
            return (int)pin;
        }
    }
    return -1;
}

/* Program the armed groups and enable the GPIO wake path. Called from the
 * PDS entry path after every source has been masked. */
static void pm_pds_gpio_wakeup_arm(void)
{
    if (s_pds_gpio_wake_groups == 0U) {
        return;
    }
    for (uint32_t g = 0; g <= (uint32_t)PDS_GPIO_GROUP_SET_GPIO40_GPIO43; g++) {
        if ((s_pds_gpio_wake_groups & (1U << g)) == 0U) {
            continue;
        }
        PDS_Set_GPIO_Pad_IntClr((PDS_GPIO_GROUP_SET_Type)g);
        PDS_Set_GPIO_Pad_IntMode((PDS_GPIO_GROUP_SET_Type)g,
                                 (PDS_GPIO_INT_TRIG_Type)s_pds_gpio_wake_trig[g]);
    }

    /*
     * Clear the GLB GPIO latch for the armed pins first.
     *
     * GLB's per-pin interrupt status stays set until an ISR acknowledges it,
     * and PDS_WAKEUP_SRC_GPIO_IRQ is fed from that line - so a button pressed
     * before `pds` leaves a latch that fires the moment sleep is armed, and
     * the part wakes immediately without anyone touching it.
     */
    for (uint8_t pin = 0U; pin <= 41U; pin++) {
        if ((s_pds_gpio_wake_mask & ((uint64_t)1U << pin)) != 0U) {
            GLB_GPIO_IntClear((int)pin, 1);
            GLB_GPIO_IntClear((int)pin, 0);
        }
    }

    /*
     * Unmask the armed pins. PDS_GPIO_INT_MASK has one bit per PDS-capable
     * GPIO (packed, see pm_pds_gpio_int_bit()) and no driver function touches
     * it, so it keeps its reset value - everything masked. Programming the trigger alone leaves the interrupt permanently
     * suppressed, which is what a correctly configured pad that still never
     * wakes looks like.
     */
    {
        uint32_t mask = readl(PDS_BASE + PDS_GPIO_INT_MASK_OFFSET);
        for (uint8_t pin = 0U; pin <= 41U; pin++) {
            if ((s_pds_gpio_wake_mask & ((uint64_t)1U << pin)) != 0U) {
                mask &= ~(1U << pm_pds_gpio_int_bit(pin));  /* 0 = unmasked */
            }
        }
        writel(mask, PDS_BASE + PDS_GPIO_INT_MASK_OFFSET);
    }

    /*
     * Both GPIO-ish wake sources are enabled.
     *
     * PDS_WAKEUP_SRC_GPIO_IRQ is the GLB gpio_irq line, and PDS31 resets
     * PD_CORE_MISC_DIG - where the GPIO controller lives - so that line is not
     * obviously alive during sleep. PDS_WAKEUP_SRC_PDS_IO_INT is fed by the
     * PDS-domain sensing this function programs. Which one the part actually
     * routes is not documented here, they cost one always-on comparator each,
     * and pm_pds_gpio_wakeup_source() reports the pin either way.
     */
    PDS_Wakeup_Src_En(PDS_WAKEUP_SRC_GPIO_IRQ, 1);
    PDS_Wakeup_Src_En(PDS_WAKEUP_SRC_PDS_IO_INT, 1);
}
#endif /* !IPRO6 */


/**
 * @brief Enter PDS sleep mode.
 *
 * @param pds_level  PDS level (currently only PM_PDS_LEVEL_31).
 * @param sleep_time Sleep duration in RTC ticks (32.768 kHz).
 *                   Pass 0 for indefinite sleep (wakeup by GPIO/BLE only).
 *
 * Before entering PDS:
 *   - Configures RTC compare for timed wakeup (if sleep_time > 0)
 *   - Clears all pending PDS/HBN GPIO and interrupt flags
 */
#if defined(IPRO6)
/*
 * Keep a live 32 kHz for the PDS/HBN AON sequencer WITHOUT stomping a caller's
 * XTAL32K selection.
 *
 * The sequencer is clocked by the 32 kHz: with it dead the PDS state machine
 * stays frozen in IDLE -- pdsStart never latches, the sleep timer never counts,
 * the wake compare never fires. But that requirement is "some 32 kHz runs", not
 * "the RC runs", and the three sleep paths here used to satisfy it by forcing
 * HBN_32K_Sel(HBN_32K_RC) unconditionally.
 *
 * XTAL32K sits in the HBN domain, which PDS does NOT gate off, so once it is
 * oscillating it clocks the sequencer across every sleep and its ~1 s start-up
 * is paid once at cold boot. Forcing RC here silently undid a caller's
 * selection: the crystal stayed powered and unused while the tracker kept
 * seeing RC32K's +42000 ppm through PDS (measured 2026-08-08 -- err_ppm 42329
 * after five minutes nominally "on" XTAL32K).
 *
 * The caller owns the choice AND the evidence: there is no ready bit for the
 * crystal, so selecting a dead one here would freeze the sequencer with no wake
 * source, costing a power cycle to recover. Hence switch to RC only when XTAL
 * is not already selected, and keep RC32K powered as the fallback either way.
 */
static void ATTR_TCM_SECTION pm_32k_keep_alive(void)
{
    if ((((*(volatile uint32_t *)(HBN_BASE + HBN_GLB_OFFSET)) & HBN_F32K_SEL_MSK)
         >> HBN_F32K_SEL_POS) == HBN_32K_XTAL) {
        return;                     /* crystal already drives it; leave it alone */
    }
    HBN_Keep_On_RC32K();
    HBN_32K_Sel(HBN_32K_RC);
}
#endif /* IPRO6 */

void pm_pds_mode_enter(enum pm_pds_sleep_level pds_level, uint32_t sleep_time)
{
#if !defined(IPRO6)
    /* IPRO7 path — restored from the pre-IPRO6-rewrite implementation (stubbed
     * by 22ffb1cde when the rewrite pulled in IPRO6-only symbols). Deliberate
     * differences from the IPRO6 branch below:
     *   - no HBN_Keep_On_RC32K(): symbol does not exist on IPRO7; RC32K stays
     *     powered by hardware default (validated pre-rewrite flow never set it).
     *   - no HBN_32K_Sel(): on IPRO7 it re-applies the efuse/ROM RC32K trim,
     *     clobbering any runtime hal_rc32k_force_cal() result — far more than
     *     the 500 ppm SCA budget a BLE connected sleep can absorb.
     *   - no PDS_WAKEUP_SRC_PDS_TIMER: the enum value does not exist on IPRO7
     *     (PDS_Enable() ignores pdsSleepCnt; there is no PDS_TIME1 register);
     *     HBN RTC compare via HBN_IRQ_OUT is the only timed-wake source. */
    PM_PDS_CFG_Type cfg = {
        .pdsLevel       = pds_level,
        .turnOffRF      = PM_PDS_RF_POWER_OFF,
        .powerDownFlash = PM_PDS_FLASH_POWER_OFF,
        .ocramRetetion  = 1,
        .turnoffPLL     = PM_PDS_PLL_POWER_OFF,
        .turnoffDLL     = PM_PDS_DLL_POWER_OFF,
        .pdsLdoEn       = PM_PDS_PLL_POWER_OFF,
        .flashContRead  = 0,
        .sleepTime      = sleep_time,
        .fastRecovery   = 0,
        .flashCfg       = NULL,
        .ldoLevel       = PM_PDS_LDO_LEVEL_DEFAULT,
        .preCbFun       = NULL,
        .postCbFun      = NULL,
    };

    uint32_t flash_cfg_len;
    flash_get_cfg((uint8_t **)&flash_cfg, &flash_cfg_len);
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Waddress-of-packed-member"
    cfg.flashCfg = (uint32_t *)&flash_cfg;
#pragma GCC diagnostic pop
    PM_TRACE('G');

    /* The PDS/HBN AON sequencer is clocked from the 32 kHz domain; the RTC
     * counter must be running before the compare target is derived from it. */
    if (!s_32k_use_xtal) {
        /* RC32K-only boards must keep the RC oscillator alive across PDS so
         * the HBN RTC compare can wake the core.  Do not call HBN_32K_Sel()
         * here: on IPRO7 it reapplies efuse trim and would discard the
         * runtime RC32K calibration selected by the BLE low-power init. */
#if defined(CONFIG_IPRO_PM_PDS_RC32K_SKIP_IF_READY)
        /* Bench: the RTC already counts on a ready RC32K; the ROM power-on is
         * suspected of restarting the counter under an XTAL root clock. */
        if ((readl(HBN_BASE + HBN_RC32K_CTRL0_OFFSET) & (1U << HBN_RC32K_RDY_POS)) == 0U)
#endif
        HBN_Power_On_RC32K();
    }
    PM_ARM_STEP(0);
    HBN_Enable_RTC_Counter();
    PM_ARM_STEP(1);

    /* Mask every wakeup source first, then arm only the timed-wake path. A
     * stale enable keeps its always-on detect logic clocked through PDS,
     * risking a spurious early wake and raising the sleep floor. */
    PDS_Wakeup_Src_En_DisableAll();
    HBN_Pin_WakeUp_Mask(0x3FF);
    PM_ARM_STEP(2);
    PM_TRACE('H');

    /* Ack stale wake state before arming the RTC comparator.  In particular,
     * never clear HBN IRQs after HBN_Set_RTC_Timer(): on repeated IPRO7 PDS31
     * entries the RTC clear also drops HBN_CTL compare mode [3:1].  The board
     * then reaches WFI with no live timed-wake source (observed on cycle 4 as
     * HBN_CTL=...01 and enter/wake/restore=1/0/0). */
    HBN_Disable_RTC_Compare();
    PM_ARM_STEP(3);
    PDS_Set_All_GPIO_IntClear();
    PDS_IntClear();
    PM_ARM_STEP(4);
    HBN_Clear_All_IRQ();
    PM_ARM_STEP(5);
#if defined(CONFIG_IPRO_PM_PDS_ARM_RTC_RESYNC)
    {
        uint32_t lo_;
        uint32_t hi_;

        HBN_Get_RTC_Timer_Val(&lo_, &hi_);
    }
#endif
    /* After the blanket clear, so the arm is not immediately wiped. */
    pm_pds_gpio_wakeup_arm();
    pm_pds_hbn_pin_wakeup_arm();
    PM_ARM_STEP(6);
    pm_pds_hbn_arm_diag[0] = readl(HBN_BASE + HBN_CTL_OFFSET);
    pm_pds_hbn_arm_diag[1] = readl(HBN_BASE + HBN_IRQ_STAT_OFFSET);

    /* Configure RTC wakeup */
    if (sleep_time > 0) {
        uint32_t rtc_low, rtc_high;
        uint64_t rtc_now, rtc_target;
        HBN_RTC_INT_Delay_Type rtc_delay = HBN_RTC_INT_DELAY_32T;

        PM_TRACE('I');
        PM_ARM_STEP(7);
        HBN_Get_RTC_Timer_Val(&rtc_low, &rtc_high);
        PM_TRACE('J');
        PM_TRACE_HEX(rtc_high);
        PM_TRACE_HEX(rtc_low);
        rtc_now = ((uint64_t)rtc_high << 32) | rtc_low;
        if (s_pm_pds_rtc_target_override != 0U) {
            const uint64_t rtc_mask = (UINT64_C(1) << 45) - UINT64_C(1);
            const uint64_t override_target =
                s_pm_pds_rtc_target_override & rtc_mask;
            const uint64_t delta = (override_target - rtc_now) & rtc_mask;

            s_pm_pds_rtc_target_override = 0U;
            if ((delta != 0U) && (delta < (UINT64_C(1) << 44))) {
                rtc_target = override_target;
                rtc_delay = HBN_RTC_INT_DELAY_0T;
            } else {
                rtc_target = (rtc_now + sleep_time) & rtc_mask;
            }
        } else {
            rtc_target = rtc_now + sleep_time;
        }
        pm_pds_hbn_arm_diag[2] = rtc_low;
        pm_pds_hbn_arm_diag[3] = rtc_high;
        pm_pds_hbn_arm_diag[4] = (uint32_t)rtc_target;
        pm_pds_hbn_arm_diag[5] = (uint32_t)(rtc_target >> 32);
        PM_TRACE_HEX((uint32_t)(rtc_target >> 32));
        PM_TRACE_HEX((uint32_t)(rtc_target & 0xFFFFFFFFu));

        /* An absolute shared deadline must not inherit the 32T (~1 ms)
         * comparator delay used by the legacy relative-timer path. */
        HBN_Set_RTC_Timer(rtc_delay,
                          rtc_target & 0xFFFFFFFF,
                          (rtc_target >> 32) & 0x1fff, 1);
        PDS_Wakeup_Src_En(PDS_WAKEUP_SRC_HBN_IRQ_OUT, 1);
        pm_pds_hbn_arm_diag[6] = readl(HBN_BASE + HBN_CTL_OFFSET);
        pm_pds_hbn_arm_diag[7] = readl(PDS_BASE + PDS_INT_OFFSET);
        pm_pds_hbn_arm_diag[8] = UINT32_C(0x50445330); /* "PDS0": armed */
        PM_TRACE('K');
    }

    /* The compare is armed now.  Do not acknowledge HBN RTC here: that can
     * disarm the just-programmed compare on this silicon. */
    PM_TRACE('L');

    pm_pds_enable((uint32_t *)&cfg);
#else
    PM_PDS_CFG_Type cfg = {
        .pdsLevel       = pds_level,
        .turnOffRF      = PM_PDS_RF_POWER_OFF,
        .powerDownFlash = PM_PDS_FLASH_POWER_OFF,
        .ocramRetetion  = 1,
        .turnoffPLL     = PM_PDS_PLL_POWER_OFF,
        .turnoffDLL     = PM_PDS_DLL_POWER_OFF,
        .pdsLdoEn       = PM_PDS_PLL_POWER_OFF,
        .flashContRead  = 0,
        .sleepTime      = sleep_time,
        .fastRecovery   = 0,
        .flashCfg       = NULL,
        .ldoLevel       = PM_PDS_LDO_LEVEL_DEFAULT,
        .preCbFun       = NULL,
        .postCbFun      = NULL,
    };

    /* External core DCDC (GPIO enable): set its PDS state now, before the RTC
     * compare is armed below, so the few ms this can take never eat into a
     * short sleep. */
    pm_ext_dcdc_before_pds();

    uint32_t flash_cfg_len;
    flash_get_cfg((uint8_t **)&flash_cfg, &flash_cfg_len);
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Waddress-of-packed-member"
    cfg.flashCfg = (uint32_t *)&flash_cfg;
#pragma GCC diagnostic pop

    /* Keep a live 32 kHz for the AON sequencer — see pm_32k_keep_alive().
     * The PDS/HBN AON sequencer is clocked by this 32 kHz: with it dead the PDS
     * state machine stays frozen in IDLE — pdsStart never latches into PDS_CTL,
     * the sleep timer never counts, and the wake compare never fires. Must run
     * BEFORE reading the RTC value so the compare delta is taken off a live
     * counter. Mirrors the reference rtc_init (RC32K path). */
    pm_32k_keep_alive();
    HBN_Enable_RTC_Counter();

    /* Mask EVERY wakeup source first, then enable only the timed-wake path
     * (PDS timer + HBN RTC) below. A stale PDS wakeup source or an unmasked HBN
     * pad-wake keeps its always-on detect logic clocked through PDS, which both
     * risks a spurious early wake and holds a sense/clock domain alive — pulling
     * the sleep floor up. The HBN enter path already does this; the PDS path
     * must too. */
    PDS_Wakeup_Src_En_DisableAll();
    HBN_Pin_WakeUp_Mask((uint8_t)0xFF);

    /* Configure RTC wakeup */
    if (sleep_time > 0) {
        uint32_t rtc_low, rtc_high;
        uint64_t rtc_now, rtc_target;

        /* Ack a stale RTC IRQ BEFORE arming — doing it after is fatal.
         * HBN_Clear_RTC_INT() acks by clearing HBN_CTL[3:1] (HBN_RTC_CTL compare
         * mode), which is the SAME field HBN_Set_RTC_Timer() writes to arm the
         * comparator. The ack used to sit below with the PDS int clears, i.e.
         * after this arm, so it disarmed the compare and
         * PDS_WAKEUP_SRC_HBN_IRQ_OUT could never fire. Measured 2026-08-12:
         * RTC-only wake scored 0/4 even on RC32K. */
        HBN_Clear_RTC_INT();

        HBN_Get_RTC_Timer_Val(&rtc_low, &rtc_high);
        rtc_now = ((uint64_t)rtc_high << 32) | rtc_low;
        rtc_target = rtc_now + sleep_time;
        HBN_Set_RTC_Timer(HBN_RTC_INT_DELAY_32T,
                          rtc_target & 0xFFFFFFFF,
                          (rtc_target >> 32) & 0x1fff, 1);
        /* Both timed-wake sources. PDS_TIMER (pds_sleep_cnt == 0) is driven by
         * PDS_TIME1, which PDS_Enable() programs from sleepTime. HBN_IRQ_OUT is
         * the HBN RTC compare — a real second source now that the ack above no
         * longer disarms it; measured 2026-08-12 it wakes 4/4 on its own. Both
         * live in PDS_INT[19:10].
         *
         * Neither fires when F32K_SEL = XTAL32K (0/4 each, same build): the HBN
         * RTC keeps perfect time on the crystal but the PDS/AON sequencer never
         * sequences, so PDS is RC32K-only on this part. That is why the select
         * above force-picks RC. */
        PDS_Wakeup_Src_En(PDS_WAKEUP_SRC_PDS_TIMER, 1);
        PDS_Wakeup_Src_En(PDS_WAKEUP_SRC_HBN_IRQ_OUT, 1);
    }

    /* Clear all pending wakeup sources. The IPRO6 RTC ack is NOT done here — it
     * would clear HBN_CTL[3:1] and disarm the compare armed above; it runs
     * before the arm instead (see HBN_Clear_RTC_INT() in the block above). */
    PDS_Set_All_GPIO_IntClear();
    PDS_IntClear();
#if !defined(IPRO6)
    HBN_Clear_All_IRQ();
#endif

#if defined(IPRO6)
    /* New PDS session: zero the resleep cycle counter (JTAG park probe,
     * see pm_pds_resleep). Debug scaffold 2026-08-04. */
    *(volatile uint32_t *)0x2104FFD4u = 0u;

    /* First-arm wake-trace (debug scaffold 2026-08-03, pairs with the
     * pm_pds_resleep R/x/a/w chars): E + armed sleep_time in RTC ticks,
     * flushed so the line survives the power-down. Full-FW UART divisor is
     * live here, so these chars come out clean (unlike the stage-1 set). */
    {
        extern void lp_dbg_putc(char c);
        extern void lp_dbg_puthex(uint32_t val);
        uint32_t dbg_lo, dbg_hi;

        /* live counter alongside the armed delta: successive entries must
         * advance ~32.768 ticks/ms — a repeated value = frozen RTC counter,
         * i.e. a comparator that can never match. */
        HBN_Get_RTC_Timer_Val(&dbg_lo, &dbg_hi);
        lp_dbg_putc('E');
        lp_dbg_puthex(sleep_time);
        lp_dbg_putc('.');
        lp_dbg_puthex(dbg_lo);
    }
#endif

    pm_pds_enable((uint32_t *)&cfg);
#endif /* !IPRO6 */
}

/**
 * @brief Re-enter PDS from the wake path without resuming the full firmware.
 *
 * The DTIM loop uses this: when lp_fw decides SLEEP, the full firmware's saved
 * resume context (cpu_regs in HBN RAM) must stay untouched while we sleep
 * another beacon interval. Runs entirely from TCM — there is no flash XIP on the
 * wake path yet — and never returns; the next PDS wake re-enters
 * hal_lp_wakeup_entry exactly as the first sleep did.
 *
 * This is the IPRO6 port of the reference lp_fw "pds15" enter (the wake-path
 * re-sleep the reference firmware uses between beacons). It reuses the proven
 * first-sleep PDS mechanism (the pds15 config with cpuWfiMask=1, then
 * PDS_Default_Level_Config + mtimecmp-max + WFI, exactly as pm_pds_enable) plus
 * the few extras the wake context needs, which pm_pds_mode_enter does not do:
 *
 *   Crystal policy (2026-08-18): the PDS sequencer owns the 40M crystal
 *   (xtalOff=1) and the old keystone -- AON_Power_On_XTAL() re-power +
 *   ready-wait before every re-sleep -- is GONE in both wake shapes. Default
 *   (waitXtalRdy=0) does not gate the power-down on the crystal at all.
 *   Under the SEQRDY knob (waitXtalRdy=1, reference shape) entry aborts the
 *   power-down in ~10 us on a not-ready crystal -- but the crystal has been
 *   up since the sequencer ramped it at this wake, so the check passes on
 *   its own (bench-verified 2026-08-18, XPOL legs: 60+ resleep cycles, no
 *   stall). WATCH ITEM: if a seqrdy leg ever stops sleeping ('!' marker,
 *   cyc frozen), that entry check is the first suspect.
 *
 *   Other wake-context extras, on top of the proven wake-source arming (RC32K +
 *   RTC counter + HBN RTC compare + PDS timer):
 *     - Ack the latched PDS reset event (PDS_STAT.PDS_CLR_RESET_EVENT) left by the
 *       wake that brought us here.
 *     - Re-arm the bootrom fast-wake vector: the bootrom clears the HBN_RSV0
 *       enter-flag after taking the wake, so it must be re-asserted or the next
 *       PDS wake does not re-enter the HBN stub (RSV1, the address, survives).
 *     - ctrlGpioIePuPd if a GPIO wake is pending. No D-cache sweep is needed:
 *       retained LP state is in HBN RAM or accessed through uncached OCRAM.
 *
 * Two reference pds15 steps are deliberately omitted on IPRO6:
 *   - AON_Set_LDO11_SOC_Sstart_Delay() — not present in the IPRO6 std_drv (an
 *     LDO11 soft-start latency tweak, not required for PDS to engage).
 *   - the PDS_RAM1[31] retention-clock write — setting it WEDGES resume on this
 *     DUT (OCRAM is retained by the HW default; see pdsCfgLevel15 above).
 *
 * Both the first sleep (pm_pds_enable) and this re-sleep use the SAME IPRO6
 * config, pdsCfgLevel15 — the chip has a single PDS level (the pds15-equivalent
 * of the reference part). The public selector PM_PDS_LEVEL_31 stays as a generic
 * "deepest level" token (PDS_Default_Level_Config takes the cfg struct, not a
 * level number; IPRO7 genuinely uses pdsCfgLevel31), so it is not renamed.
 *
 * Every primitive here is TCM- or ram_tcm-resident (AON_Power_On_XTAL is
 * ATTR_CLOCK_SECTION, which the linker places in ram_tcm), so all are reachable
 * with no flash XIP.
 *
 * @param sleep_time  next sleep duration in 32 kHz RTC ticks.
 */
void ATTR_TCM_SECTION pm_pds_resleep(uint32_t sleep_time)
{
#if !defined(IPRO6)
    /* IPRO7 build stub — the body below uses IPRO6-only symbols (AON_Power_On_XTAL,
     * pdsCfgLevel15, HBN_Keep_On_RC32K). No IPRO7 caller exists: the IPRO7 LP flow
     * (hal_lp_enter) always resumes the full firmware and re-enters sleep from
     * tickless idle rather than re-sleeping on the wake path. Port the
     * pdsCfgLevel31 equivalent if a DTIM-style wake-path re-sleep is ever needed. */
    (void)sleep_time;
#else

    /* Resleep cycle counter (debug scaffold 2026-08-04, JTAG park probe):
     * 0x2104FFD4 counts resleeps of the CURRENT PDS session (zeroed by
     * pm_pds_mode_enter). Pairs with the park selector before WFI below. */
    (*(volatile uint32_t *)0x2104FFD4u)++;

    cpu_global_irq_disable();

    /* Ack the latched PDS reset event (PDS_STAT.PDS_CLR_RESET_EVENT, bit31) so the
     * state machine is not held by the previous wake's event. */
    {
        uint32_t s0 = readl(PDS_BASE + PDS_STAT_OFFSET);
        writel(s0 | (1u << 31), PDS_BASE + PDS_STAT_OFFSET);
        writel(s0 & ~(1u << 31), PDS_BASE + PDS_STAT_OFFSET);
    }

    /* Re-assert the 32 kHz source + RTC counter. The PDS/HBN AON sequencer is
     * clocked by this 32 kHz; if it is not live the PDS state machine never
     * latches the sleep and the core never powers down (see pm_pds_mode_enter).
     * Re-doing it every cycle is idempotent and avoids depending on whether a
     * PDS wake leaves the selection intact. */
    pm_32k_keep_alive();
    HBN_Enable_RTC_Counter();

    /* This re-entry powers the flash down exactly like the first sleep did,
     * but only hal_lp_enter ever set do_xip_recovery and the first wake
     * consumed it -- so the full-FW resume after ANY resleep cycle skipped
     * the whole XIP recovery, leaving the flash in DPD/stale-mode roulette
     * (persistent garbage ifetch at the first flash call on the bad rolls:
     * the 08-13..17 session deaths, caught at pm_clear_wakeup_callback by
     * the TCM catcher). Re-arm it on every re-entry. */
    hal_lp_param->do_xip_recovery = 1;

    /* Clear every stale wakeup source first. A leftover wakeup source latched
     * from the wake that brought us here would sit pending in the ECLIC; the
     * core must stay parked in WFI long enough for PDS to power-gate it, and a
     * pending-and-enabled interrupt makes WFI fall through, so the core resumes
     * before the gate completes (it spins at ~15 mA). */
    PDS_Wakeup_Src_En_DisableAll();
    HBN_Pin_WakeUp_Mask((uint8_t)0xFF);

    if (sleep_time > 0) {
        uint32_t rtc_low, rtc_high;
        uint64_t rtc_now, rtc_target;

        /* (2a) Clear the PREVIOUS cycle's latched RTC compare match before arming
         * the new one. The HBN RTC IRQ is latched in HBN_CTL[3:1] (the "delayed
         * RTC IRQ", see HBN_Clear_RTC_INT) and drives HBN_IRQ_OUT; HBN_Set_RTC_Timer
         * only OR-sets the compare-enable, it never clears a prior match. Since the
         * previous DTIM cycle woke us *on* an RTC match, that latch is still set, so
         * the PDS_WAKEUP_SRC_HBN_IRQ_OUT armed below would be satisfied immediately
         * and this re-sleep would wake at once instead of waiting sleep_time — the
         * whole DTIM burst then collapses into a few ms. Inlined (HBN_Clear_RTC_INT
         * is not TCM-resident and we run before XIP restore). */
        writel(readl(HBN_BASE + HBN_CTL_OFFSET) & 0xfffffff1u,
               HBN_BASE + HBN_CTL_OFFSET);

        /* (2b) Arm the SAME wake sources the proven first-sleep path arms: the HBN
         * RTC compare (the actual sleep_time timer on IPRO6 — the PDS internal
         * timer alone wakes almost immediately) routed to PDS via HBN_IRQ_OUT,
         * plus the PDS sleep-timer. */
        HBN_Get_RTC_Timer_Val(&rtc_low, &rtc_high);
        rtc_now = ((uint64_t)rtc_high << 32) | rtc_low;
        rtc_target = rtc_now + sleep_time;
        HBN_Set_RTC_Timer(HBN_RTC_INT_DELAY_32T,
                          rtc_target & 0xFFFFFFFF,
                          (rtc_target >> 32) & 0x1fff, 1);
        PDS_Wakeup_Src_En(PDS_WAKEUP_SRC_PDS_TIMER, 1);
        PDS_Wakeup_Src_En(PDS_WAKEUP_SRC_HBN_IRQ_OUT, 1);
    }

    /* Clear pending PDS interrupt status so a stale latch does not make WFI fall
     * through. We do NOT touch the HBN RTC IRQ here: coming out of the wake the
     * core has been cold-reset (mip == 0, verified), so there is nothing pending
     * to clear, and pulsing HBN_IRQ_CLR in this context faults the wake path. */
    PDS_Set_All_GPIO_IntClear();
    PDS_IntClear();

    /* If a GPIO wake is pending/configured, keep the pad IE/PU/PD alive across
     * sleep so the level is sensed — mirrors the reference pds15 enter. */
    if (readl(PDS_BASE + PDS_GPIO_I_SET_OFFSET) != 0) {
        pdsCfgLevel15.pdsCtl.ctrlGpioIePuPd = 1;
    }

    /* Re-arm the bootrom fast-wake vector for THIS re-sleep's wake. The reference
     * pds15 enter does this every cycle (blfw_pds_mode_enter -> set wakeup
     * callback). The first sleep set HBN_RSV1 = &hal_lp_wakeup_entry and
     * HBN_RSV0 = enter-flag; the bootrom consumes (clears) the RSV0 flag when it
     * takes the fast-wake on a PDS wake, so without re-asserting it the wake from
     * THIS sleep finds no flag and cold-boots / jumps nowhere instead of
     * re-entering the HBN stub — which is why the re-sleep powered down (PPK2 saw
     * the ~3 uA dip) but never resumed the loop. RSV1 (the address) survives in
     * the always-on HBN domain, so read it back and re-assert both. Raw writes:
     * pm_set_wakeup_callback() is not TCM-resident. */
    {
        uint32_t vec = readl(HBN_BASE + HBN_RSV1_OFFSET);
        writel(vec, HBN_BASE + HBN_RSV1_OFFSET);
        writel(0x4E424845u, HBN_BASE + HBN_RSV0_OFFSET);   /* HBN_STATUS_ENTER_FLAG */
    }

    /* No D-cache sweep is needed on the LPFW re-sleep path. Persistent state
     * is either in uncacheable HBN RAM or accessed through the 0x21 OCRAM
     * alias. Sweeping the whole cache here only delays every DTIM cycle. */

    /* Make WFI actually park the core until PDS power-gates it. cpuWfiMask=1
     * starts the power-down on the pdsStart write (below), but the core still has
     * to stay in WFI until the gate completes — if WFI falls through, the core
     * resumes and spins instead of powering off. Two pends can make it fall
     * through from the wake context:
     *   - The PDS/HBN wakeup IRQ that brought us out of the previous sleep is
     *     still latched in the ECLIC (PDS_IntClear only clears the PDS-register
     *     status, not the ECLIC pending bit) — clear those pendings.
     *   - The reset CLINT can leave MTIP pending — push mtimecmp to its max.
     * Then raise the ECLIC level threshold to its max so no remaining enabled
     * interrupt can wake WFI. The PDS wake is a hardware reset (the core is
     * power-gated, cpuPwrOff=1), not an interrupt, so blocking interrupts here
     * does not prevent it. */
    ECLIC_ClearPendingIRQ(PDS_WAKEUP_IRQn);
    ECLIC_ClearPendingIRQ(HBN_OUT0_IRQn);
    ECLIC_ClearPendingIRQ(HBN_OUT1_IRQn);
    ECLIC_SetMth(0xFF);
    SysTimer_SetCompareValue(0xFFFFFFFFFFFFFFFFULL);

    /* Software WIFIPLL power-off, same reference-driver discipline as pm_pds_enable's
     * WFI block (the wifipllOff config bit is broken — see its comment).
     * The blob may still be rooted on the PLL from its 240M beacon work, so
     * leave the PLL FIRST (root -> XCLK = XTAL40M crystal; NOT RC32M --
     * RC32M is gated in the blob wake context, so the old & ~3u
     * froze the core at 16-22 mA = the awake-flat wedge; A/B
     * 2026-09-04: RC32M 4/4 vs XTAL40M 0/3), then kill it. No restore path here: a real
     * power-down re-derives clocks from scratch, and the fall-through below
     * is already a terminal park. ROM-API only — XIP may be stale. */
    writel((readl(0x3008F030u) & ~2u) | 1u, 0x3008F030u);
    /* SF clock off the PLL before killing it — same hazard as pm_pds_enable
     * (the tier-2 heal can leave SF on MUXPLL_80M mid-session). */
    writel(readl(0x30000170u) & ~(1u << 11), 0x30000170u);
    writel(0x00004000u, 0x30000170u);
    writel(0x00004800u, 0x30000170u);
    writel(readl(0x30000580u) | (1u << 4), 0x30000580u);
    RomDriver_GLB_Power_Off_WIFIPLL();

    /* Program the PDS hardware (cpuWfiMask=1, same as the first sleep) and issue
     * WFI to park the core while PDS powers it down (the IPRO6 pds15 enter). */
    pm_pds_xtal_policy_apply(&pdsCfgLevel15);
    PDS_Default_Level_Config(&pdsCfgLevel15, sleep_time);

    /* cpuWfiMask=1: the START write above gates the core within a few
     * instructions, so the code below runs only when PDS refuses the
     * start; the WFI then parks the core until a wake source. */
    /* JTAG park: 0x2104FFD8 == 0xB10BAAAA spins here unless 0x2104FFDC
     * equals the cycle count (0x2104FFD4); 0x2104FFD0 records the flag
     * value read. Engages only on a refused start (see above). */
    *(volatile uint32_t *)0x2104FFD0u = *(volatile uint32_t *)0x2104FFD8u;

    while (*(volatile uint32_t *)0x2104FFD8u == 0xB10BAAAAu &&
           *(volatile uint32_t *)0x2104FFDCu !=
               *(volatile uint32_t *)0x2104FFD4u) {
        __asm__ volatile("nop");
    }

    __WFI();

    /* not reached on real power-down */
    while (1) {
        __asm__ volatile("nop");
    }
#endif /* !IPRO6 */
}

/* -----------------------------------------------------------------------
 * HBN mode public API
 * ----------------------------------------------------------------------- */

/**
 * @brief Enter HBN (Hibernate) sleep mode.
 *
 * HBN is deeper than PDS — all SRAM is lost, only HBN RAM (4 KB) is retained.
 * Wakeup causes a full system reset (cold boot).
 *
 * @param hbn_level  HBN level (0, 1, or 2).
 * @param sleep_time Sleep duration in RTC ticks (32.768 kHz), 0 = indefinite.
 */
void pm_hbn_mode_enter(enum pm_hbn_sleep_level hbn_level, uint32_t sleep_time)
{
#if defined(IPRO6)
    /* IPRO6 HBN is a full power-down, NOT a PDS resume-in-place. On wake the chip
     * cold-boots BROM -> boot2 -> FW; only the HBN/AON registers and the 4 KB HBN
     * RAM survive. So this path deliberately does NOT set the HBN_RSV0 enter-flag:
     * that flag steers the bootrom into the fast-wake path (jump to HBN RAM) and
     * would prevent the clean cold boot. Mirrors the ipro7 / reference HBN flow.
     *
     * Two IPRO6-specific deviations from the generic HBN_Enable() driver path:
     *   - no HBN_RSV0 enter-flag (cold boot, per above);
     *   - the terminal wait before the SW POR spins on a bare cycle loop, NOT
     *     arch_delay_ms(): arch_delay_ms() busy-waits on the SysTimer, whose clock
     *     is gated by the HBN config, so it would hang and the POR never fires. */
    uint32_t tmpVal;
    uint32_t valLow = 0, valHigh = 0;
    uint64_t val;

    /* External core DCDC (GPIO enable) off while the CPU still runs: the SW
     * POR below resets the pad, and a DCDC left on would keep powering the
     * core domain HBN switches off. */
    pm_ext_dcdc_before_hbn();

    cpu_global_irq_disable();

    /* RTC is the only wake source */
    PDS_Wakeup_Src_En_DisableAll();
    HBN_Pin_WakeUp_Mask((uint8_t)0xFF);

    /* clear any latched HBN IRQ that would otherwise abort hibernate */
    writel(0xFFFFFFFFu, HBN_BASE + HBN_IRQ_CLR_OFFSET);
    writel(0x0u, HBN_BASE + HBN_IRQ_CLR_OFFSET);

    /* Guarantee a cold boot on wake: clear any stale PDS/LP enter-flag left in
     * HBN_RSV0 (it lives in the AON domain, which level 0 retains) so the bootrom
     * never takes the fast-wake path. */
    writel(0x0u, HBN_BASE + HBN_RSV0_OFFSET);

    /* Keep RC32K powered so the HBN RTC counter advances through hibernate; without
     * it the compare never matches and the wake never fires. */
    pm_32k_keep_alive();

    /* arm RTC compare = now + sleep_time (RTC ticks) */
    HBN_Clear_RTC_Counter();
    if (sleep_time != 0) {
        HBN_Get_RTC_Timer_Val(&valLow, &valHigh);
        val = (uint64_t)valLow + ((uint64_t)valHigh << 32);
        val += sleep_time;
        HBN_Set_RTC_Timer(HBN_RTC_INT_DELAY_0T, (uint32_t)(val & 0xffffffff),
                          (uint32_t)(val >> 32), HBN_RTC_COMP_BIT0_39);
        HBN_Enable_RTC_Counter();
    }

    /* HBN retention LDO @ 1.10 V; the 0.90 V default browns out the always-on
     * domain (RTC counter + wake comparator) so the wake never fires. */
    tmpVal = readl(HBN_BASE + HBN_CTL_OFFSET);
    tmpVal = reg_set_bits(tmpVal, HBN_LDO11_AON_VOUT_SEL, HBN_LDO_LEVEL_1P10V);
    tmpVal = reg_set_bits(tmpVal, HBN_LDO11_RT_VOUT_SEL, HBN_LDO_LEVEL_1P10V);
    writel(tmpVal, HBN_BASE + HBN_CTL_OFFSET);

    /* HBN level: L0 keeps the AON core (HBN RAM retained); L1 powers it down
     * (HBN RAM lost). Keep the HBN RTC powered in both so the wake can fire. */
    tmpVal = readl(HBN_BASE + HBN_CTL_OFFSET);
    if (hbn_level == PM_HBN_LEVEL_0) {
        tmpVal = reg_clr_bit(tmpVal, HBN_PWRDN_HBN_CORE);
    } else {
        tmpVal = reg_set_bit(tmpVal, HBN_PWRDN_HBN_CORE);
    }
    tmpVal = reg_clr_bit(tmpVal, HBN_PWRDN_HBN_RTC);
    tmpVal = reg_clr_bit(tmpVal, HBN_PWR_ON_OPTION);
    writel(tmpVal, HBN_BASE + HBN_CTL_OFFSET);

    pm_uart_flush();

    /* MCU -> RC32M before arming HBN */
    GLB_Set_MCU_System_CLK(GLB_MCU_SYS_CLK_RC32M);

    /* clear HBN IRQ once more, then arm HBN_MODE */
    writel(0xFFFFFFFFu, HBN_BASE + HBN_IRQ_CLR_OFFSET);
    writel(0x0u, HBN_BASE + HBN_IRQ_CLR_OFFSET);
    tmpVal = readl(HBN_BASE + HBN_CTL_OFFSET);
    tmpVal = reg_set_bit(tmpVal, HBN_MODE);
    writel(tmpVal, HBN_BASE + HBN_CTL_OFFSET);

    /* HBN_MODE only arms; the SW power-on reset transitions into HBN (the power
     * controller honours HBN_MODE on the POR, and the RTC cold-boots out of it).
     * Bare cycle-loop settle (NOT arch_delay_ms — see header comment). */
    for (volatile uint32_t i = 0; i < 200000u; i++) {
        __asm volatile("nop");
    }
    GLB_SW_POR_Reset();
    while (1) {
        __asm volatile("nop");
    }
#else
    HBN_APP_CFG_Type cfg = {
        .useXtal32k  = 0,
        .sleepTime   = sleep_time,
        .hw_pu_pd_en = 0,
        .flashCfg    = NULL,
        .hbnLevel    = hbn_level,
        .ldoLevel    = PM_HBN_LDO_LEVEL_DEFAULT,
    };
    uint32_t flash_cfg_len;
    flash_get_cfg((uint8_t **)&cfg.flashCfg, &flash_cfg_len);

    PDS_Wakeup_Src_En_DisableAll();
    HBN_Pin_WakeUp_Mask(0x3FF);

    pm_uart_flush();
    HBN_Mode_Enter(&cfg);   /* never returns; the chip resets on wake */
#endif
}

/* -----------------------------------------------------------------------
 * Wakeup callback management
 * ----------------------------------------------------------------------- */

/**
 * @brief Register a wakeup callback for LP (PDS) mode.
 *
 * Stores the callback address in HBN_RSV1 and sets HBN_STATUS_ENTER_FLAG
 * in HBN_RSV0.  After PDS wakeup with cpuRst=1, bootrom detects the flag
 * and jumps to the callback instead of doing a full cold boot.
 */
void pm_set_wakeup_callback(void (*wakeup_callback)(void))
{
    writel((uint32_t)wakeup_callback, HBN_BASE + HBN_RSV1_OFFSET);
    writel(HBN_STATUS_ENTER_FLAG, HBN_BASE + HBN_RSV0_OFFSET);
}

/**
 * @brief Clear wakeup callback — next reset will be a normal cold boot.
 */
void pm_clear_wakeup_callback(void)
{
    writel(0xFFFFFFFF, HBN_BASE + HBN_RSV1_OFFSET);
    writel(0, HBN_BASE + HBN_RSV0_OFFSET);
}
