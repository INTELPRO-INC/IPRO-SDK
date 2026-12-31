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

/*
 * Individual TWT requester for the low-power standby (CONFIG_WIFI_TWT_REQ).
 *
 * The macsw TWT task answers through fhost_cntrl; the hooks below copy the
 * answer into lp_twt_st. `lp twt` drives setup / teardown and prints the
 * agreement, the AP TWT Responder bit and the SP counters.
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "FreeRTOS.h"
#include "task.h"
#include "timers.h"

#include "fhost.h"
#include "wifi_mgmr_ext.h"
#include "wifi_mgmr.h"
#include <export/export_macsw.h>

#include "lp_twt.h"
#include "lp_demo.h"
#include "lwip/stats.h"

#define LP_TWT_SETUP_SUGGEST    1u
#define LP_TWT_SETUP_ACCEPT     4u
/* AP TSF lead of the first SP over "now" */
#define LP_TWT_FIRST_SP_LEAD_US 700000ull
/* SP start after its TBTT: the full FW is RX-ready by then */
#define LP_TWT_SP_PHASE_US      15000u
/* 300 beacons of 100 TU = 30.72 s = 30000 x 2^10 us; 250 x 256 us = 64 ms */
#define LP_TWT_DEF_MANT         30000u
#define LP_TWT_DEF_EXP          10u
#define LP_TWT_DEF_DUR          250u
/* Auto setup retries while the peer TSF is not known yet */
#define LP_TWT_AUTO_RETRY_MS    1000u
#define LP_TWT_AUTO_RETRIES     5u
/* AP SP phase in its beacon interval: after the beacon, and the SP
 * ends this far before the next TBTT */
#define LP_TWT_PHASE_MIN_US     2000u
#define LP_TWT_PHASE_GUARD_US   5000u
/* No SP in the DTIM beacon interval (slot 0): a test AP sends nothing
 * there; the requested slot is the middle of the DTIM period */
#define LP_TWT_SLOT_UNKNOWN     0xFFu

struct lp_twt_state {
    volatile uint8_t phase;
    uint8_t cfm_status;
    uint8_t req_token;
    uint8_t vif_idx;
    struct macsw_twt_req req;
    struct macsw_twt_result res;
    volatile uint32_t n_cfm;
    volatile uint32_t n_ind;
    volatile uint32_t n_sp_start;
    volatile uint32_t n_sp_end;
    volatile uint32_t n_token_mismatch;
    volatile uint32_t n_orphan;
    uint32_t bi_us;
    uint32_t sp_phase_us;
    uint64_t dtim_tbtt;
    uint8_t dtim_period;
    uint8_t sp_dtim_slot;
    uint32_t t_req_ms;
    uint32_t t_ind_ms;
    uint32_t t_act_ms;
    /* Active agreement deleted by macsw (AP teardown or STA delete),
     * not by lp_twt_teardown() */
    uint32_t t_lost_ms;
    uint8_t lost;
    /* Last setup indications as received, newest in [0] */
    struct macsw_twt_result log[4];
    uint32_t log_ms[4];
};

static struct lp_twt_state lp_twt_st;
static uint8_t lp_twt_auto = 1;
/* The standby schedules the SPs (macsw SP timer off); 0 = macsw does,
 * for TWT without PDS */
static uint8_t lp_twt_ext = 1;
/* 0: guard entry deletes the agreement without telling the AP */
static uint8_t lp_twt_rktd = 1;
/* Test: teardown frames dropped at each guard entry */
static uint8_t lp_twt_tdskip;
/* Test: the next n accepted agreements are refused */
static uint8_t lp_twt_refuse;
/* 1: DTIM until the first rekey on an unknown AP. 0: TWT at once, the
 * first missed rekey (reason 2) gives the period for the guard */
static uint8_t lp_twt_learn;
/* Blob anchors older than this do not give the peer TSF */
#define LP_TWT_ANCHOR_MAX_MS    60000u
static uint8_t lp_twt_auto_left;
static TimerHandle_t lp_twt_auto_tmr;
/* No PDS entry this long after a setup request: its answer is due */
#define LP_TWT_SETUP_HOLD_MS    300u
/* Setup again in rekey mode TWT with no agreement: base delay,
 * doubled per try up to the cap; the cap at once after an accept out
 * of our limits; base again after LP_TWT_REDO_HELD_MS of agreement. */
#define LP_TWT_REDO_BASE_MS     300000u
#define LP_TWT_REDO_MAX_MS      3600000u
#define LP_TWT_REDO_SOON_MS     60000u
#define LP_TWT_REDO_HELD_MS     600000u
#define LP_TWT_REDO_N_MAX       UINT8_MAX   /* delay = the cap */
static TimerHandle_t lp_twt_redo_tmr;
static uint32_t lp_twt_redo_base_ms = LP_TWT_REDO_BASE_MS;
static uint8_t lp_twt_redo_n;
static uint32_t lp_twt_n_redo;
/* Keepalives that repeat a request without an answer */
#define LP_TWT_KA_TRIES         3u
static uint8_t lp_twt_redo_due;
static uint8_t lp_twt_ka_left;
static uint32_t lp_twt_n_ka_try;

/* GTK rekey guard. The AP gives up on a group rekey ~4 s after its
 * first message 1 and does not wait for the SP, so the STA is on DTIM
 * around each expected rekey and on TWT in between. */
#define LP_TWT_RK_PERIOD_MS     3600000u
#define LP_TWT_RK_LEARN_MS      3700000u
#define LP_TWT_RK_PRE_MS        75000u
#define LP_TWT_RK_POST_MS       60000u
#define LP_TWT_RK_MIN_MS        60000u
#define LP_TWT_RK_TOL_MS        5000u
#define LP_TWT_RK_GIVEUP_MS     4000u
#define LP_TWT_RK_REPEAT        2u
#define LP_TWT_RK_REPEAT_MS     200u
#define LP_TWT_RK_START_MS      10u
#define LP_TWT_RK_LOST_MS       2000u
/* Guard recovery: resend the teardown on a wake while none is acked
 * or while wakes keep coming without data (normal runs reach 5) */
#define LP_TWT_RS_GAP_MS        900u
#define LP_TWT_RS_STREAK        6u
#define LP_TWT_RS_HOLD_MS       (LP_TWT_RK_PRE_MS + 30000u)
/* Teardown outside a guard: resent on a wake until one is acked */
#define LP_TWT_OWE_MAX          8u

enum lp_twt_rk_mode {
    LP_TWT_RK_OFF = 0,
    LP_TWT_RK_LEARN,        /* DTIM until the first rekey or timeout */
    LP_TWT_RK_TWT,          /* TWT, guard timer armed if known */
    LP_TWT_RK_GUARD,        /* DTIM around an expected rekey */
};

struct lp_twt_rk {
    uint8_t mode;
    uint8_t valid;          /* t_last_ms holds a rekey time */
    uint8_t conf;           /* period seen on two rekeys in a row */
    uint8_t wide;           /* t_last_ms estimated from a missed rekey */
    uint8_t start_pending;  /* set up TWT on the next timer run */
    uint8_t repeat_left;
    uint8_t rs_on;          /* guard entered with a teardown */
    uint8_t streak;         /* wakes without data in a row */
    uint8_t cand;           /* t_cand_ms holds a miss off the grid */
    uint8_t bssid[6];
    uint32_t t_last_ms;
    uint32_t t_cand_ms;
    uint32_t t_exp_ms;      /* expected rekey of the armed guard */
    uint32_t period_ms;     /* 0 = unknown */
    uint32_t period_set_ms; /* CLI override of the assumed period */
    uint32_t n_seen;
    uint32_t n_guard;
    uint32_t n_guard_empty;
    uint32_t n_miss;
    uint32_t n_q_fail;      /* timer command not queued */
    uint32_t t_guard_ms;    /* guard entry */
    uint32_t td_ack0;       /* teardown acks at guard entry */
    uint32_t t_rs_ms;       /* last teardown sent in the guard */
    uint32_t n_rs_ack;      /* resends: no teardown acked yet */
    uint32_t n_rs_stall;    /* resends: wakes without data */
    volatile uint8_t owe;   /* teardown outside a guard not acked yet */
    uint8_t owe_left;
    uint8_t owe_flow;       /* resent as sent: one flow or all */
    uint8_t owe_all;
    uint32_t owe_ack0;      /* teardown acks before it was sent */
    uint32_t t_owe_ms;
    uint32_t n_owe;
    uint32_t n_owe_rs;
    uint32_t n_owe_giveup;
};

static struct lp_twt_rk lp_twt_rk;
static TimerHandle_t lp_twt_rk_tmr;

/* Rekey timing learned per AP, kept across reconnects */
#define LP_TWT_RK_APS           4u
struct lp_twt_rk_ap {
    uint8_t bssid[6];
    uint8_t valid;
    uint8_t conf;
    uint8_t wide;
    uint32_t t_last_ms;
    uint32_t period_ms;
    uint32_t t_use_ms;      /* 0 = free slot */
};

static struct lp_twt_rk_ap lp_twt_rk_aps[LP_TWT_RK_APS];

static uint32_t lp_twt_now_ms(void)
{
    return (uint32_t)(xTaskGetTickCount() * portTICK_PERIOD_MS);
}

static int lp_twt_vif(uint8_t *idx)
{
    void *mac_vif = fhost_to_mac_vif(0);

    if (!mac_vif) {
        return -1;
    }
    *idx = mac_vif_get_index(mac_vif);
    return 0;
}

static uint32_t lp_twt_td_acked(void)
{
    struct macsw_twt_td_stats t;

    return macsw_twt_td_stats(&t) == 0 ? t.acked : 0u;
}

static void lp_twt_redo_arm(uint32_t delay_ms)
{
    if (lp_twt_redo_tmr &&
        xTimerChangePeriod(lp_twt_redo_tmr, pdMS_TO_TICKS(delay_ms), 0) != pdPASS) {
        lp_twt_rk.n_q_fail++;
    }
}

static uint32_t lp_twt_redo_delay(void)
{
    uint32_t d = lp_twt_redo_base_ms;
    uint8_t n;

    for (n = 0u; n < lp_twt_redo_n && d < LP_TWT_REDO_MAX_MS; n++) {
        d *= 2u;
    }
    return d < LP_TWT_REDO_MAX_MS ? d : LP_TWT_REDO_MAX_MS;
}

/* The active agreement ended outside a guard */
static void lp_twt_redo_ended(void)
{
    uint32_t soon = lp_twt_redo_base_ms < LP_TWT_REDO_SOON_MS ? lp_twt_redo_base_ms :
                                                                 LP_TWT_REDO_SOON_MS;

    if (lp_twt_now_ms() - lp_twt_st.t_act_ms >= LP_TWT_REDO_HELD_MS) {
        lp_twt_redo_n = 0u;
        lp_twt_redo_arm(soon);
    } else {
        lp_twt_redo_arm(lp_twt_redo_delay());
    }
}

static uint64_t lp_twt_interval_us(uint16_t mant, uint8_t exp)
{
    return (uint64_t)mant << exp;
}

/* Peer TSF now and beacon interval. In standby the MAC TSF restarts at
 * 0 on every PDS resume: take the TSF from the blob's beacon anchor. */
static int lp_twt_peer_now(uint8_t vif_idx, uint64_t *tsf, uint32_t *bi_us)
{
    uint64_t t;
    uint32_t age;

    if (macsw_twt_peer_tsf(vif_idx, tsf, bi_us) != 0) {
        return -1;
    }
    if (lp_tickless_armed() && lp_demo_peer_tsf_now(&t, NULL, &age) == 0 &&
        age < LP_TWT_ANCHOR_MAX_MS) {
        *tsf = t;
    }
    return 0;
}

/* Hand the active agreement to the standby, or take it back (NULL) */
static void lp_twt_sched(int on)
{
    const struct macsw_twt_result *r = &lp_twt_st.res;
    struct lp_tl_twt s;

    if (!on || !lp_twt_st.req.ext_sched) {
        lp_tickless_twt_set(NULL);
        return;
    }
    memset(&s, 0, sizeof(s));
    s.sp0_tsf = r->target_tsf;
    s.int_us = (uint32_t)lp_twt_interval_us(r->wake_int_mant, r->wake_int_exp);
    s.dur_us = (uint32_t)r->min_wake_dur * 256u;
    s.bi_us = lp_twt_st.bi_us;
    lp_tickless_twt_set(&s);
}

void fhost_twt_setup_cfm_hook(const void *param)
{
    uint8_t status, token;

    if (macsw_twt_setup_cfm_decode(param, &status, &token) != 0) {
        return;
    }
    lp_twt_st.cfm_status = status;
    lp_twt_st.req_token = token;
    lp_twt_st.n_cfm++;
    if (status != 0u && lp_twt_st.phase == LP_TWT_WAIT) {
        lp_twt_st.phase = LP_TWT_FAILED;
    }
}

/* Timer task: a teardown outside a guard is owed until acked */
static void lp_twt_owe_pend(void *p1, uint32_t ack0)
{
    struct lp_twt_rk *k = &lp_twt_rk;

    (void)p1;
    k->owe_ack0 = ack0;
    k->owe_left = LP_TWT_OWE_MAX;
    k->t_owe_ms = lp_twt_now_ms();
    k->n_owe++;
    k->owe = 1u;
}

/* Call before the teardown is sent */
static void lp_twt_owe(uint8_t flow, uint8_t all)
{
    lp_twt_rk.owe_flow = flow;
    lp_twt_rk.owe_all = all;
    if (xTimerPendFunctionCall(lp_twt_owe_pend, NULL, lp_twt_td_acked(), 0) != pdPASS) {
        lp_twt_rk.n_q_fail++;
    }
}

void fhost_twt_setup_ind_hook(const void *param)
{
    struct macsw_twt_result r;

    if (macsw_twt_setup_ind_decode(param, &r) != 0) {
        return;
    }
    lp_twt_st.n_ind++;
    memmove(&lp_twt_st.log[1], &lp_twt_st.log[0], 3 * sizeof(lp_twt_st.log[0]));
    memmove(&lp_twt_st.log_ms[1], &lp_twt_st.log_ms[0], 3 * sizeof(lp_twt_st.log_ms[0]));
    lp_twt_st.log[0] = r;
    lp_twt_st.log_ms[0] = lp_twt_now_ms();
    /* Some APs answer with their own token; only one request is open */
    if (lp_twt_st.phase == LP_TWT_WAIT && r.dialog_token != lp_twt_st.req_token) {
        lp_twt_st.n_token_mismatch++;
    }
    lp_twt_st.res = r;
    lp_twt_st.t_ind_ms = lp_twt_now_ms();
    if (lp_twt_st.phase == LP_TWT_WAIT) {
        int ok = lp_twt_accept_ok();

        if (!ok && r.resp_type == LP_TWT_SETUP_ACCEPT) {
            lp_twt_redo_n = LP_TWT_REDO_N_MAX;
            lp_twt_redo_arm(lp_twt_redo_delay());
        }
        if (ok && lp_twt_refuse != 0u) {
            lp_twt_refuse--;
            ok = 0;
        }
        if (ok) {
            lp_twt_st.phase = LP_TWT_ACTIVE;
            lp_twt_st.t_act_ms = lp_twt_now_ms();
            lp_twt_sched(1);
        } else {
            /* An agreement outside our limits is not kept: DTIM */
            if (r.resp_type == LP_TWT_SETUP_ACCEPT) {
                lp_twt_owe(r.flow_id, 0u);
                (void)macsw_twt_teardown(lp_twt_st.vif_idx, r.flow_id, 0);
            }
            lp_twt_st.phase = LP_TWT_FAILED;
        }
    } else if (r.resp_type == LP_TWT_SETUP_ACCEPT) {
        /* A late accept with no open request is not followed: drop it */
        if (lp_twt_st.phase != LP_TWT_ACTIVE) {
            lp_twt_st.n_orphan++;
            lp_twt_owe(r.flow_id, 0u);
            (void)macsw_twt_teardown(lp_twt_st.vif_idx, r.flow_id, 0);
        }
    } else {
        if (lp_twt_st.phase == LP_TWT_ACTIVE) {
            lp_twt_st.lost = 1u;
            lp_twt_st.t_lost_ms = lp_twt_now_ms();
            lp_twt_redo_ended();
        }
        lp_twt_st.phase = LP_TWT_IDLE;
        lp_twt_sched(0);
    }
}

void fhost_twt_sp_ind_hook(const void *param)
{
    uint8_t flow;
    int active;

    if (macsw_twt_sp_ind_decode(param, &flow, &active) != 0) {
        return;
    }
    if (active) {
        lp_twt_st.n_sp_start++;
    } else {
        lp_twt_st.n_sp_end++;
    }
}

/* Beacon intervals from the DTIM TBTT to the TBTT before tsf, modulo
 * the DTIM period; LP_TWT_SLOT_UNKNOWN without a DTIM period > 1. */
static uint8_t lp_twt_dtim_slot(uint64_t tsf)
{
    uint64_t per = lp_twt_st.dtim_period, bi = lp_twt_st.bi_us;

    if (per < 2u || bi == 0u) {
        return LP_TWT_SLOT_UNKNOWN;
    }
    return (uint8_t)(((tsf / bi) % per + per - (lp_twt_st.dtim_tbtt / bi) % per) % per);
}

static void lp_twt_read_dtim(uint8_t vif_idx)
{
    if (macsw_twt_peer_dtim(vif_idx, &lp_twt_st.dtim_tbtt, &lp_twt_st.dtim_period) != 0) {
        lp_twt_st.dtim_period = 0u;
    }
}

int lp_twt_accept_ok(void)
{
    const struct macsw_twt_result *r = &lp_twt_st.res;
    const struct macsw_twt_req *q = &lp_twt_st.req;
    uint64_t want = lp_twt_interval_us(q->wake_int_mant, q->wake_int_exp);
    uint64_t got = lp_twt_interval_us(r->wake_int_mant, r->wake_int_exp);
    uint32_t ph, dur_us = (uint32_t)r->min_wake_dur * 256u;

    if (r->resp_type != LP_TWT_SETUP_ACCEPT || got != want || r->trigger ||
        r->unannounced != q->unannounced || r->wake_dur_unit ||
        r->min_wake_dur > q->min_wake_dur || lp_twt_st.bi_us == 0u ||
        (want % lp_twt_st.bi_us) != 0ull) {
        return 0;
    }
    ph = (uint32_t)(r->target_tsf % lp_twt_st.bi_us);
    if (ph < LP_TWT_PHASE_MIN_US ||
        (uint64_t)ph + dur_us + LP_TWT_PHASE_GUARD_US > lp_twt_st.bi_us) {
        return 0;
    }
    lp_twt_st.sp_phase_us = ph;
    lp_twt_st.sp_dtim_slot = lp_twt_dtim_slot(r->target_tsf);
    if (lp_twt_st.sp_dtim_slot == 0u) {
        return 0;
    }
    return 1;
}

int lp_twt_phase(void)
{
    return lp_twt_st.phase;
}

/* First TBTT at least LP_TWT_FIRST_SP_LEAD_US ahead in DTIM slot
 * period / 2, + LP_TWT_SP_PHASE_US, in AP TSF. Any slot without a
 * DTIM period > 1. 0 when the peer TSF is not known yet. */
static uint64_t lp_twt_target_tsf(uint8_t vif_idx)
{
    uint64_t tsf, bi, t;
    uint8_t want;

    if (lp_twt_peer_now(vif_idx, &tsf, &lp_twt_st.bi_us) != 0) {
        return 0ull;
    }
    lp_twt_read_dtim(vif_idx);
    bi = lp_twt_st.bi_us;
    t = tsf + LP_TWT_FIRST_SP_LEAD_US;
    t = (t / bi + 1ull) * bi;
    want = lp_twt_st.dtim_period / 2u;
    while (lp_twt_dtim_slot(t) != LP_TWT_SLOT_UNKNOWN && lp_twt_dtim_slot(t) != want) {
        t += bi;
    }
    return t + LP_TWT_SP_PHASE_US;
}

/* First TBTT index i >= now + lead with i % mod == rem, + phase_us,
 * in AP TSF. 0 when the peer TSF is not known yet. */
static uint64_t lp_twt_target_grid(uint8_t vif_idx, uint32_t phase_us,
                                   uint32_t mod, uint32_t rem)
{
    uint64_t tsf, i;

    if (mod == 0u || lp_twt_peer_now(vif_idx, &tsf, &lp_twt_st.bi_us) != 0) {
        return 0ull;
    }
    i = (tsf + LP_TWT_FIRST_SP_LEAD_US) / lp_twt_st.bi_us + 1ull;
    while ((i % mod) != rem) {
        i++;
    }
    return i * lp_twt_st.bi_us + phase_us;
}

int lp_twt_setup(const struct macsw_twt_req *req)
{
    uint8_t vif_idx;

    if (!macsw_twt_supported() || lp_twt_vif(&vif_idx) != 0) {
        return -1;
    }
    lp_twt_sched(0);
    lp_twt_st.req = *req;
    lp_twt_st.sp_phase_us = 0u;
    lp_twt_st.sp_dtim_slot = LP_TWT_SLOT_UNKNOWN;
    if (lp_twt_st.req.target_tsf != LP_TWT_TARGET_TBTT) {
        uint64_t tsf;
        (void)lp_twt_peer_now(vif_idx, &tsf, &lp_twt_st.bi_us);
        lp_twt_read_dtim(vif_idx);
    } else {
        lp_twt_st.req.target_tsf = lp_twt_target_tsf(vif_idx);
        if (lp_twt_st.req.target_tsf == 0ull) {
            return -2;
        }
    }
    memset(&lp_twt_st.res, 0, sizeof(lp_twt_st.res));
    lp_twt_st.vif_idx = vif_idx;
    lp_twt_st.cfm_status = 0xFFu;
    lp_twt_st.t_req_ms = lp_twt_now_ms();
    lp_twt_st.lost = 0u;
    lp_twt_rk.owe = 0u;
    lp_twt_st.phase = LP_TWT_WAIT;
    if (macsw_twt_setup(vif_idx, &lp_twt_st.req) != 0) {
        lp_twt_st.phase = LP_TWT_FAILED;
        return -3;
    }
    return 0;
}

void lp_twt_default_req(struct macsw_twt_req *q)
{
    memset(q, 0, sizeof(*q));
    q->setup_cmd = LP_TWT_SETUP_SUGGEST;
    q->unannounced = 1;
    q->trigger = 0;
    q->wake_int_mant = LP_TWT_DEF_MANT;
    q->wake_int_exp = LP_TWT_DEF_EXP;
    q->min_wake_dur = LP_TWT_DEF_DUR;
    q->target_tsf = LP_TWT_TARGET_TBTT;
    q->no_rx_ba = 1;
    q->ext_sched = lp_twt_ext;
}

static void lp_twt_auto_try(void)
{
    struct macsw_twt_req q;
    uint8_t vif_idx;
    int resp, rc;

    if (lp_twt_vif(&vif_idx) != 0) {
        return;
    }
    /* The AP holds our downlink for the SPs: no agreement while the
     * standby socket is not up; lp_twt_on_standby(1) retries */
    if (!lp_tickless_armed()) {
        printf("twt: setup deferred until the standby is armed\r\n");
        return;
    }
    resp = macsw_twt_ap_responder(vif_idx);
    if (resp != 1) {
        printf("twt: AP TWT responder %d, DTIM\r\n", resp);
        return;
    }
    lp_twt_default_req(&q);
    /* Armed before the request; a refused accept re-arms it */
    lp_twt_redo_arm(lp_twt_redo_delay());
    rc = lp_twt_setup(&q);
    printf("twt: auto setup rc %d (tries left %u)\r\n", rc, lp_twt_auto_left);
    if (rc == -2 && lp_twt_auto_left != 0u && lp_twt_auto_tmr) {
        lp_twt_auto_left--;
        lp_twt_st.phase = LP_TWT_IDLE;
        xTimerStart(lp_twt_auto_tmr, 0);
    }
}

static void lp_twt_auto_start(void);

/* The next acked KA sends the setup, also of a later standby */
static void lp_twt_redo_cb(TimerHandle_t t)
{
    (void)t;
    if (!lp_twt_auto || lp_twt_rk.mode != LP_TWT_RK_TWT ||
        lp_twt_st.phase == LP_TWT_ACTIVE) {
        return;
    }
    if (lp_twt_redo_n != LP_TWT_REDO_N_MAX) {
        lp_twt_redo_n++;
    }
    lp_twt_n_redo++;
    lp_twt_redo_due = 1u;
}

static void lp_twt_auto_cb(TimerHandle_t t)
{
    (void)t;
    if (lp_twt_auto && lp_twt_st.phase == LP_TWT_IDLE) {
        lp_twt_auto_try();
    }
}

static void lp_twt_auto_start(void)
{
    if (!lp_twt_auto_tmr) {
        lp_twt_auto_tmr = xTimerCreate("twt_auto", pdMS_TO_TICKS(LP_TWT_AUTO_RETRY_MS),
                                       pdFALSE, NULL, lp_twt_auto_cb);
    }
    if (!lp_twt_redo_tmr) {
        lp_twt_redo_tmr = xTimerCreate("twt_redo", pdMS_TO_TICKS(LP_TWT_REDO_BASE_MS),
                                       pdFALSE, NULL, lp_twt_redo_cb);
    }
    lp_twt_redo_due = 0u;
    lp_twt_ka_left = LP_TWT_KA_TRIES;
    lp_twt_auto_left = LP_TWT_AUTO_RETRIES;
    lp_twt_st.phase = LP_TWT_IDLE;
    lp_twt_auto_try();
}

/* Service task, after an acked keepalive with PM=0 on the air: the AP
 * sends the answer at once. Returns 1 when a request went out. */
int lp_twt_on_ka(void)
{
    if (!lp_twt_auto || lp_twt_rk.mode != LP_TWT_RK_TWT ||
        lp_twt_st.phase == LP_TWT_ACTIVE || lp_twt_setup_hold()) {
        return 0;
    }
    if (lp_twt_redo_due) {
        printf("twt: setup again, try %u phase %u\r\n", lp_twt_redo_n, lp_twt_st.phase);
        lp_twt_auto_start();
    } else if (lp_twt_st.phase == LP_TWT_WAIT && lp_twt_ka_left != 0u) {
        lp_twt_ka_left--;
        lp_twt_n_ka_try++;
        printf("twt: no answer, setup in a KA (left %u)\r\n", lp_twt_ka_left);
        lp_twt_st.phase = LP_TWT_IDLE;
        lp_twt_auto_try();
    } else {
        return 0;
    }
    return lp_twt_st.phase == LP_TWT_WAIT;
}

static uint32_t lp_twt_rk_sp_gap_ms(void)
{
    return (uint32_t)(lp_twt_interval_us(LP_TWT_DEF_MANT, LP_TWT_DEF_EXP) / 1000ull);
}

/* Margin around an expected rekey: one SP gap more while the rekey
 * time is an estimate from a miss (the AP gave up in that gap). */
static uint32_t lp_twt_rk_margin_ms(uint32_t base)
{
    return lp_twt_rk.wide ? base + lp_twt_rk_sp_gap_ms() / 2u + LP_TWT_RK_TOL_MS : base;
}

/* d within tol * n of n periods for some n >= 1 */
static int lp_twt_rk_near(uint32_t d, uint32_t per, uint32_t tol)
{
    uint32_t n, e;

    if (per == 0u) {
        return 0;
    }
    n = (d + per / 2u) / per;
    if (n == 0u) {
        return 0;
    }
    e = (d > n * per) ? d - n * per : n * per - d;
    return e <= tol * n;
}

/* Rekey at t (estimated when missed). A seen one sets the anchor, its
 * gap to a seen anchor the period. A miss off the grid is kept aside:
 * two equal miss gaps in a row are a period. */
static void lp_twt_rk_note(uint32_t t, int missed)
{
    struct lp_twt_rk *k = &lp_twt_rk;
    uint32_t d = t - k->t_last_ms, tol, n, g0, g1;
    uint32_t def = k->period_set_ms ? k->period_set_ms : LP_TWT_RK_PERIOD_MS;
    int est = k->wide || missed, fit;

    if (!k->valid || (missed && k->period_ms == 0u)) {
        k->period_ms = def;
        k->conf = 0u;
    } else if (d >= LP_TWT_RK_MIN_MS) {
        tol = est ? lp_twt_rk_sp_gap_ms() / 2u + 2u * LP_TWT_RK_TOL_MS : LP_TWT_RK_TOL_MS;
        fit = lp_twt_rk_near(d, k->period_ms, tol);
        n = k->period_ms ? (d + k->period_ms / 2u) / k->period_ms : 0u;
        if (missed && !fit) {
            g0 = k->t_cand_ms - k->t_last_ms;
            g1 = t - k->t_cand_ms;
            if (!k->cand || (g1 > g0 ? g1 - g0 : g0 - g1) > tol) {
                k->t_cand_ms = t;
                k->cand = 1u;
                return;
            }
            k->period_ms = g1;
        } else if (fit ? n == 1u : (!est || k->period_ms == 0u)) {
            k->period_ms = d;
        }
        k->conf = (fit && !est) ? 1u : 0u;
    }
    k->t_last_ms = t;
    k->valid = 1u;
    k->wide = missed ? 1u : 0u;
    k->cand = 0u;
}

static void lp_twt_rk_arm(uint32_t delay_ms)
{
    if (!lp_twt_rk_tmr) {
        return;
    }
    if (xTimerChangePeriod(lp_twt_rk_tmr, pdMS_TO_TICKS(delay_ms ? delay_ms : 1u), 0) != pdPASS) {
        lp_twt_rk.n_q_fail++;
    }
}

/* Next expected rekey with its guard start still ahead of now */
static uint32_t lp_twt_rk_next(uint32_t now, uint32_t pre)
{
    const struct lp_twt_rk *k = &lp_twt_rk;
    uint32_t e = k->t_last_ms + k->period_ms;

    while ((int32_t)(e - pre - now) < 0 && (int32_t)(e + lp_twt_rk_margin_ms(LP_TWT_RK_POST_MS) -
                                                     now) < 0) {
        e += k->period_ms;
    }
    return e;
}

/* TWT now; guard timer at the next expected rekey when one is known */
static void lp_twt_rk_twt(void)
{
    struct lp_twt_rk *k = &lp_twt_rk;
    uint32_t now = lp_twt_now_ms(), pre = lp_twt_rk_margin_ms(LP_TWT_RK_PRE_MS);

    k->mode = LP_TWT_RK_TWT;
    k->rs_on = 0u;
    if (k->valid && k->period_ms) {
        k->t_exp_ms = lp_twt_rk_next(now, pre);
        if ((int32_t)(k->t_exp_ms - pre - now) <= 0) {
            /* Already inside the guard window: stay on DTIM */
            k->mode = LP_TWT_RK_GUARD;
            k->n_guard++;
            lp_twt_rk_arm(k->t_exp_ms + lp_twt_rk_margin_ms(LP_TWT_RK_POST_MS) - now);
            return;
        }
        lp_twt_rk_arm(k->t_exp_ms - pre - now);
    } else if (lp_twt_rk_tmr) {
        xTimerStop(lp_twt_rk_tmr, 0);
    }
    lp_twt_auto_start();
}

/* Guard entry with a teardown: the recovery watches from here */
static void lp_twt_rk_guard_start(struct lp_twt_rk *k)
{
    uint32_t now = lp_twt_now_ms();

    k->t_guard_ms = now;
    k->t_rs_ms = now;
    k->td_ack0 = lp_twt_td_acked();
    k->streak = 0u;
    k->rs_on = 1u;
    if (lp_twt_tdskip) {
        (void)macsw_twt_td_skip(lp_twt_tdskip);
    }
}

static void lp_twt_rk_cb(TimerHandle_t t)
{
    struct lp_twt_rk *k = &lp_twt_rk;
    uint8_t vif_idx;

    (void)t;
    if (k->start_pending) {
        k->start_pending = 0u;
        if (k->mode == LP_TWT_RK_LEARN || k->mode == LP_TWT_RK_GUARD) {
            lp_twt_rk_twt();
        } else if (k->mode == LP_TWT_RK_TWT) {
            /* Rekey caught inside an SP: re-arm from its time */
            uint32_t now = lp_twt_now_ms(), pre = lp_twt_rk_margin_ms(LP_TWT_RK_PRE_MS);
            k->t_exp_ms = lp_twt_rk_next(now, pre);
            lp_twt_rk_arm(k->t_exp_ms - pre - now);
        }
        return;
    }
    switch (k->mode) {
    case LP_TWT_RK_LEARN:
        /* No rekey within the learn time: TWT without a guard */
        lp_twt_rk_twt();
        break;
    case LP_TWT_RK_TWT:
        k->mode = LP_TWT_RK_GUARD;
        k->n_guard++;
        k->rs_on = 0u;
        if (!lp_twt_rktd) {
            uint32_t now = lp_twt_now_ms();

            (void)macsw_twt_td_skip(1u);
            (void)lp_twt_teardown();
            k->repeat_left = 0u;
            lp_twt_rk_arm(k->t_exp_ms + lp_twt_rk_margin_ms(LP_TWT_RK_POST_MS) - now);
            break;
        }
        lp_twt_rk_guard_start(k);
        (void)lp_twt_teardown();
        k->repeat_left = LP_TWT_RK_REPEAT;
        lp_twt_rk_arm(LP_TWT_RK_REPEAT_MS);
        break;
    case LP_TWT_RK_GUARD:
        if (k->repeat_left != 0u) {
            /* The AP misses a teardown now and then: send it again */
            k->repeat_left--;
            if (lp_twt_vif(&vif_idx) == 0) {
                (void)macsw_twt_teardown_frame(vif_idx, 0, 1);
            }
            if (k->repeat_left != 0u) {
                lp_twt_rk_arm(LP_TWT_RK_REPEAT_MS);
            } else {
                uint32_t now = lp_twt_now_ms();
                lp_twt_rk_arm(k->t_exp_ms + lp_twt_rk_margin_ms(LP_TWT_RK_POST_MS) - now);
            }
            break;
        }
        /* No rekey around the expected time: a miss kept aside is the
         * anchor, else the period is not known */
        k->n_guard_empty++;
        k->conf = 0u;
        if (k->cand) {
            k->t_last_ms = k->t_cand_ms;
            k->wide = 1u;
            k->cand = 0u;
        } else {
            k->period_ms = 0u;
        }
        lp_twt_rk_twt();
        break;
    default:
        break;
    }
}

static void lp_twt_rk_pend(void *p1, uint32_t start)
{
    struct lp_twt_rk *k = &lp_twt_rk;

    (void)p1;
    if (k->mode == LP_TWT_RK_OFF) {
        return;
    }
    if (start) {
        lp_twt_rk_note(lp_twt_now_ms(), 0);
        k->n_seen++;
        printf("twt: group rekey seen, mode %u period %lu ms conf %u\r\n", k->mode,
               (unsigned long)k->period_ms, k->conf);
        return;
    }
    /* Rekey done: TWT again, or re-arm the guard */
    k->start_pending = 1u;
    k->repeat_left = 0u;
    lp_twt_rk_arm(LP_TWT_RK_START_MS);
}

/* Timer task: standby armed (p2 1) or ended (0) */
static void lp_twt_standby_pend(void *p1, uint32_t armed)
{
    (void)p1;
    if (armed) {
        if (lp_twt_auto && lp_twt_rk.mode == LP_TWT_RK_TWT &&
            lp_twt_st.phase == LP_TWT_IDLE) {
            lp_twt_auto_start();
        }
        return;
    }
    if (lp_twt_st.phase == LP_TWT_ACTIVE || lp_twt_st.phase == LP_TWT_WAIT) {
        printf("twt: standby ended -> teardown\r\n");
        (void)lp_twt_teardown();
    }
}

void lp_twt_on_standby(int armed)
{
    if (xTimerPendFunctionCall(lp_twt_standby_pend, NULL, armed ? 1u : 0u, 0) != pdPASS) {
        lp_twt_rk.n_q_fail++;
    }
}

/* Slot of bssid, else the free or least recently used one */
static struct lp_twt_rk_ap *lp_twt_rk_ap_slot(const uint8_t *bssid, int *hit)
{
    struct lp_twt_rk_ap *a, *old = &lp_twt_rk_aps[0];

    for (a = lp_twt_rk_aps; a < lp_twt_rk_aps + LP_TWT_RK_APS; a++) {
        if (a->t_use_ms != 0u && memcmp(a->bssid, bssid, 6) == 0) {
            *hit = 1;
            return a;
        }
        if (a->t_use_ms == 0u || (old->t_use_ms != 0u && a->t_use_ms < old->t_use_ms)) {
            old = a;
        }
    }
    *hit = 0;
    return old;
}

/* Store the current AP's rekey timing, load the one of bssid */
static void lp_twt_rk_ap_switch(struct lp_twt_rk *k, const uint8_t *bssid)
{
    static const uint8_t none[6];
    struct lp_twt_rk_ap *a;
    int hit;

    if (memcmp(k->bssid, none, 6) != 0) {
        a = lp_twt_rk_ap_slot(k->bssid, &hit);
        memcpy(a->bssid, k->bssid, 6);
        a->valid = k->valid;
        a->conf = k->conf;
        a->wide = k->wide;
        a->t_last_ms = k->t_last_ms;
        a->period_ms = k->period_ms;
        a->t_use_ms = lp_twt_now_ms() | 1u;
    }
    memcpy(k->bssid, bssid, 6);
    a = lp_twt_rk_ap_slot(bssid, &hit);
    k->valid = hit ? a->valid : 0u;
    k->conf = hit ? a->conf : 0u;
    k->wide = hit ? a->wide : 0u;
    k->t_last_ms = hit ? a->t_last_ms : 0u;
    k->period_ms = hit ? a->period_ms : 0u;
    k->cand = 0u;
}

/* Timer task: `lp twt learn 0` while in LEARN */
static void lp_twt_rk_skip_learn(void *p1, uint32_t p2)
{
    (void)p1;
    (void)p2;
    if (lp_twt_rk.mode == LP_TWT_RK_LEARN) {
        lp_twt_rk_twt();
    }
}

/* Timer task: a standby wake while a teardown is owed */
static void lp_twt_owe_ev(struct lp_twt_rk *k, uint32_t ev)
{
    uint32_t now = lp_twt_now_ms();
    uint8_t vif_idx;

    if (lp_twt_td_acked() != k->owe_ack0) {
        k->owe = 0u;
        return;
    }
    if (ev != LP_TWT_GEV_WAKE || now - k->t_owe_ms < LP_TWT_RS_GAP_MS ||
        lp_twt_vif(&vif_idx) != 0) {
        return;
    }
    if (k->owe_left == 0u) {
        k->owe = 0u;
        k->n_owe_giveup++;
        printf("twt: teardown not acked after %u resends, given up\r\n",
               (unsigned)LP_TWT_OWE_MAX);
        return;
    }
    k->owe_left--;
    (void)macsw_twt_teardown_frame(vif_idx, k->owe_flow, k->owe_all);
    k->t_owe_ms = now;
    k->n_owe_rs++;
    printf("twt: teardown resend (no ack) at %lu ms, %u left\r\n",
           (unsigned long)now, k->owe_left);
}

/* Timer task: a standby event inside a guard (enum lp_twt_gev) */
static void lp_twt_guard_pend(void *p1, uint32_t ev)
{
    struct lp_twt_rk *k = &lp_twt_rk;
    uint32_t now;
    uint8_t vif_idx;
    int noack;

    (void)p1;
    if (k->owe && (k->mode != LP_TWT_RK_GUARD || !k->rs_on)) {
        lp_twt_owe_ev(k, ev);
        return;
    }
    if (k->mode != LP_TWT_RK_GUARD || !k->rs_on) {
        return;
    }
    if (ev == LP_TWT_GEV_DATA) {
        k->streak = 0u;
        return;
    }
    if (ev == LP_TWT_GEV_EMPTY) {
        if (k->streak != UINT8_MAX) {
            k->streak++;
        }
        return;
    }
    now = lp_twt_now_ms();
    if (now - k->t_rs_ms < LP_TWT_RS_GAP_MS) {
        return;
    }
    noack = lp_twt_td_acked() == k->td_ack0;
    if (!noack && k->streak < LP_TWT_RS_STREAK) {
        return;
    }
    if (lp_twt_vif(&vif_idx) != 0) {
        return;
    }
    (void)macsw_twt_teardown_frame(vif_idx, 0, 1);
    k->t_rs_ms = now;
    if (noack) {
        k->n_rs_ack++;
    } else {
        k->n_rs_stall++;
    }
    printf("twt: guard teardown resend (%s) at %lu ms, +%lu ms in guard, streak %u\r\n",
           noack ? "no ack" : "stall", (unsigned long)now,
           (unsigned long)(now - k->t_guard_ms), k->streak);
}

void lp_twt_guard_ev(int ev)
{
    if ((lp_twt_rk.mode != LP_TWT_RK_GUARD || !lp_twt_rk.rs_on) && !lp_twt_rk.owe) {
        return;
    }
    if (xTimerPendFunctionCall(lp_twt_guard_pend, NULL, (uint32_t)ev, 0) != pdPASS) {
        lp_twt_rk.n_q_fail++;
    }
}

void lp_twt_link_ok(void)
{
    macsw_bcnloss_link_ok();
}

/* A setup request waits for its answer: the standby stays awake */
int lp_twt_setup_hold(void)
{
    return lp_twt_st.phase == LP_TWT_WAIT &&
           lp_twt_now_ms() - lp_twt_st.t_req_ms < LP_TWT_SETUP_HOLD_MS;
}

int lp_twt_guard_hold(void)
{
    const struct lp_twt_rk *k = &lp_twt_rk;

    if (k->mode != LP_TWT_RK_GUARD || !k->rs_on ||
        lp_twt_now_ms() - k->t_guard_ms >= LP_TWT_RS_HOLD_MS) {
        return 0;
    }
    return lp_twt_td_acked() == k->td_ack0 || k->streak >= LP_TWT_RS_STREAK;
}

void wpas_twt_group_rekey_hook(int start)
{
    if (xTimerPendFunctionCall(lp_twt_rk_pend, NULL, start ? 1u : 0u, 0) != pdPASS) {
        lp_twt_rk.n_q_fail++;
    }
}

/* BSSID of the last association and the reason code of the last
 * disconnection, as kept by the Wi-Fi manager */
static int lp_twt_bssid(uint8_t *bssid)
{
    const wifi_mgmr_connect_ind_stat_info_t *s = &wifiMgmr.wifi_mgmr_stat_info;

    memcpy(bssid, s->bssid, 6);
    return (int)s->reason_code;
}

void lp_twt_on_got_ip(void)
{
    struct lp_twt_rk *k = &lp_twt_rk;
    uint8_t bssid[6];
    uint8_t vif_idx;

    /* A GTK rekey re-runs link up + DHCP: the guard owns TWT then */
    if (!lp_twt_auto || k->mode != LP_TWT_RK_OFF || lp_twt_st.phase == LP_TWT_WAIT ||
        lp_twt_st.phase == LP_TWT_ACTIVE) {
        return;
    }
    if (lp_twt_vif(&vif_idx) != 0 || macsw_twt_ap_responder(vif_idx) != 1) {
        lp_twt_auto_start();
        return;
    }
    if (!lp_twt_rk_tmr) {
        lp_twt_rk_tmr = xTimerCreate("twt_rk", pdMS_TO_TICKS(LP_TWT_RK_LEARN_MS), pdFALSE,
                                     NULL, lp_twt_rk_cb);
    }
    (void)lp_twt_bssid(bssid);
    if (memcmp(bssid, k->bssid, 6) != 0) {
        lp_twt_rk_ap_switch(k, bssid);
    }
    k->start_pending = 0u;
    k->repeat_left = 0u;
    if ((k->valid && k->period_ms) || !lp_twt_learn) {
        lp_twt_rk_twt();
        return;
    }
    k->mode = LP_TWT_RK_LEARN;
    lp_twt_rk_arm(LP_TWT_RK_LEARN_MS);
    printf("twt: DTIM until the first group rekey\r\n");
}

void lp_twt_on_disconnect(void)
{
    struct lp_twt_rk *k = &lp_twt_rk;
    uint8_t bssid[6];
    int reason = lp_twt_bssid(bssid);
    int lost = lp_twt_st.lost && (lp_twt_now_ms() - lp_twt_st.t_lost_ms) < LP_TWT_RK_LOST_MS;

    /* Deauth reason 2 right after the active agreement went away: the AP
     * gave up on a rekey whose message 1 came in the SP gap before it */
    printf("twt: disconnect reason %d rekey mode %u lost %d\r\n", reason, k->mode, lost);
    if (k->mode == LP_TWT_RK_TWT && reason == 2 && lost) {
        lp_twt_rk_note(lp_twt_now_ms() - LP_TWT_RK_GIVEUP_MS - lp_twt_rk_sp_gap_ms() / 2u, 1);
        k->n_miss++;
        printf("twt: group rekey missed, period %lu ms cand %u\r\n",
               (unsigned long)k->period_ms, k->cand);
    }
    k->mode = LP_TWT_RK_OFF;
    k->start_pending = 0u;
    k->owe = 0u;
    if (lp_twt_rk_tmr) {
        xTimerStop(lp_twt_rk_tmr, 0);
    }
    if (lp_twt_auto_tmr) {
        xTimerStop(lp_twt_auto_tmr, 0);
    }
    if (lp_twt_redo_tmr) {
        xTimerStop(lp_twt_redo_tmr, 0);
    }
    lp_twt_redo_n = 0u;
    lp_twt_redo_due = 0u;
    lp_twt_ka_left = 0u;
    lp_twt_auto_left = 0;
    lp_twt_st.lost = 0u;
    lp_twt_st.phase = LP_TWT_IDLE;
    lp_twt_sched(0);
}

int lp_twt_teardown_owed(void)
{
    int rc;

    lp_twt_owe(0u, 1u);
    rc = lp_twt_teardown();
    lp_twt_redo_ended();
    return rc;
}

int lp_twt_teardown(void)
{
    uint8_t vif_idx;

    if (lp_twt_vif(&vif_idx) != 0) {
        return -1;
    }
    if (lp_twt_redo_tmr) {
        xTimerStop(lp_twt_redo_tmr, 0);
    }
    lp_twt_redo_due = 0u;
    lp_twt_ka_left = 0u;
    lp_twt_st.phase = LP_TWT_IDLE;
    lp_twt_sched(0);
    return macsw_twt_teardown(vif_idx, 0, 1);
}

static void lp_twt_print_tsf(const char *tag, uint64_t v)
{
    printf("%s 0x%08lx%08lx", tag, (unsigned long)(v >> 32),
           (unsigned long)(v & 0xFFFFFFFFull));
}

static void lp_twt_status(void)
{
    static const char *const ph[] = {"idle", "wait", "active", "failed"};
    const struct macsw_twt_req *q = &lp_twt_st.req;
    const struct macsw_twt_result *r = &lp_twt_st.res;
    uint8_t vif_idx = 0;
    uint64_t tsf = 0;
    uint32_t bi_us = 0;
    int resp = -1, ok;

    if (lp_twt_vif(&vif_idx) == 0) {
        resp = macsw_twt_ap_responder(vif_idx);
        (void)lp_twt_peer_now(vif_idx, &tsf, &bi_us);
    }
    printf("twt: built %d ap_responder %d phase %s", macsw_twt_supported(), resp,
           ph[lp_twt_st.phase & 3u]);
    lp_twt_print_tsf(" peer_tsf", tsf);
    printf(" bi %lu us\r\n", (unsigned long)bi_us);
    printf("twt req: cmd %u unann %u trig %u int %lu us dur %u x256us",
           q->setup_cmd, q->unannounced, q->trigger,
           (unsigned long)lp_twt_interval_us(q->wake_int_mant, q->wake_int_exp),
           q->min_wake_dur);
    lp_twt_print_tsf(" target", q->target_tsf);
    printf(" token %u cfm %u t %lu ms\r\n", lp_twt_st.req_token, lp_twt_st.cfm_status,
           (unsigned long)lp_twt_st.t_req_ms);
    printf("twt res: resp %u flow %u unann %u trig %u impl %u int %lu us dur %u unit %u",
           r->resp_type, r->flow_id, r->unannounced, r->trigger, r->implicit,
           (unsigned long)lp_twt_interval_us(r->wake_int_mant, r->wake_int_exp),
           r->min_wake_dur, r->wake_dur_unit);
    lp_twt_print_tsf(" target", r->target_tsf);
    ok = lp_twt_accept_ok();
    printf(" token %u t %lu ms ok %d sp_phase %lu us dtim %u slot %u\r\n", r->dialog_token,
           (unsigned long)lp_twt_st.t_ind_ms, ok, (unsigned long)lp_twt_st.sp_phase_us,
           lp_twt_st.dtim_period, lp_twt_st.sp_dtim_slot);
    for (unsigned i = 0; i < 4u && i < lp_twt_st.n_ind; i++) {
        const struct macsw_twt_result *g = &lp_twt_st.log[i];
        printf("twt ind[%u]: t %lu ms resp %u token %u flow %u unann %u trig %u impl %u "
               "exp %u mant %u dur %u unit %u", i, (unsigned long)lp_twt_st.log_ms[i],
               g->resp_type, g->dialog_token, g->flow_id, g->unannounced, g->trigger,
               g->implicit, g->wake_int_exp, g->wake_int_mant, g->min_wake_dur,
               g->wake_dur_unit);
        lp_twt_print_tsf(" target", g->target_tsf);
        printf("\r\n");
    }
    printf("twt cnt: cfm %lu ind %lu token_mismatch %lu sp_start %lu sp_end %lu orphan %lu\r\n",
           (unsigned long)lp_twt_st.n_cfm, (unsigned long)lp_twt_st.n_ind,
           (unsigned long)lp_twt_st.n_token_mismatch, (unsigned long)lp_twt_st.n_sp_start,
           (unsigned long)lp_twt_st.n_sp_end, (unsigned long)lp_twt_st.n_orphan);
    {
        static const char *const rm[] = {"off", "learn", "twt", "guard"};
        const struct lp_twt_rk *k = &lp_twt_rk;
        uint32_t now = lp_twt_now_ms();

        printf("twt rekey: mode %s valid %u wide %u conf %u period %lu ms (set %lu) "
               "last -%lu ms next %ld ms seen %lu guard %lu empty %lu miss %lu qfail %lu cand %u\r\n",
               rm[k->mode & 3u], k->valid, k->wide, k->conf, (unsigned long)k->period_ms,
               (unsigned long)k->period_set_ms,
               (unsigned long)(k->valid ? now - k->t_last_ms : 0u),
               (long)(k->mode >= LP_TWT_RK_TWT ? (int32_t)(k->t_exp_ms - now) : 0),
               (unsigned long)k->n_seen, (unsigned long)k->n_guard,
               (unsigned long)k->n_guard_empty, (unsigned long)k->n_miss,
               (unsigned long)k->n_q_fail, k->cand);
    }
    {
        struct macsw_twt_td_stats t;

        if (macsw_twt_td_stats(&t) == 0) {
            printf("twt td: req %lu skip %lu nofrm %lu push %lu ack %lu fail %lu "
                   "last 0x%08lx rktd %u rs_ack %lu rs_stall %lu tdskip %u\r\n",
                   (unsigned long)t.req, (unsigned long)t.skipped,
                   (unsigned long)t.nofrm, (unsigned long)t.pushed,
                   (unsigned long)t.acked, (unsigned long)t.failed,
                   (unsigned long)t.last_status, lp_twt_rktd,
                   (unsigned long)lp_twt_rk.n_rs_ack,
                   (unsigned long)lp_twt_rk.n_rs_stall, lp_twt_tdskip);
            printf("twt owe: on %u n %lu rs %lu giveup %lu refuse %u\r\n",
                   lp_twt_rk.owe, (unsigned long)lp_twt_rk.n_owe,
                   (unsigned long)lp_twt_rk.n_owe_rs,
                   (unsigned long)lp_twt_rk.n_owe_giveup, lp_twt_refuse);
        }
    }
    printf("twt ext %u\r\n", lp_twt_ext);
    printf("twt redo: n %u count %lu ka tries %lu base %lu ms next %lu ms\r\n", lp_twt_redo_n,
           (unsigned long)lp_twt_n_redo, (unsigned long)lp_twt_n_ka_try,
           (unsigned long)lp_twt_redo_base_ms,
           (unsigned long)lp_twt_redo_delay());
    lp_tickless_twt_print();
}

/* lp twt                          status
 * lp twt setup [mant exp dur cmd trig unann tgt]
 *     defaults 30000 10 250 1 0 1 tbtt; tgt 0 = macsw default
 * lp twt setup ... grid ph mod rem  target TBTT i % mod == rem, + ph us
 * lp twt net                      lwIP link / ARP / ICMP counters
 * lp twt auto [0|1]               setup after GOT_IP (default 1)
 * lp twt ext [0|1]                standby schedules the SPs (default 1)
 * lp twt rktd [0|1]              teardown at guard entry (default 1)
 * lp twt tdskip [n]               drop n teardown frames per guard
 * lp twt refuse [n]               refuse the next n accepted agreements
 * lp twt learn [0|1]              0: TWT at once (default)
 * lp twt rekey [period_s]         assumed AP rekey period (0 = 3600)
 * lp twt redo [base_s]            base delay of a setup retry (300)
 * lp twt hop [n]                  longest beacon hop, 1..60; below
 *                                 60 a TIM hit is fetched at once
 * lp twt down                     teardown all flows
 * lp twt ps 1|0                   legacy PS on / off (no PDS) */
int lp_twt_cli(int argc, char **argv)
{
    if (argc < 2) {
        lp_twt_status();
        return 0;
    }
    if (strcmp(argv[1], "setup") == 0) {
        struct macsw_twt_req q;
        int rc;

        memset(&q, 0, sizeof(q));
        q.wake_int_mant = (uint16_t)(argc > 2 ? strtoul(argv[2], NULL, 0) : LP_TWT_DEF_MANT);
        q.wake_int_exp = (uint8_t)(argc > 3 ? strtoul(argv[3], NULL, 0) : LP_TWT_DEF_EXP);
        q.min_wake_dur = (uint8_t)(argc > 4 ? strtoul(argv[4], NULL, 0) : LP_TWT_DEF_DUR);
        q.setup_cmd = (uint8_t)(argc > 5 ? strtoul(argv[5], NULL, 0) : LP_TWT_SETUP_SUGGEST);
        q.trigger = (uint8_t)(argc > 6 ? strtoul(argv[6], NULL, 0) : 0u);
        q.unannounced = (uint8_t)(argc > 7 ? strtoul(argv[7], NULL, 0) : 1u);
        q.target_tsf = LP_TWT_TARGET_TBTT;
        q.ext_sched = lp_twt_ext;
        if (argc > 11 && strcmp(argv[8], "grid") == 0) {
            uint8_t vif_idx;
            if (lp_twt_vif(&vif_idx) != 0) {
                return -1;
            }
            q.target_tsf = lp_twt_target_grid(vif_idx, strtoul(argv[9], NULL, 0),
                                              strtoul(argv[10], NULL, 0),
                                              strtoul(argv[11], NULL, 0));
            if (q.target_tsf == 0ull) {
                return -2;
            }
        } else if (argc > 8 && strcmp(argv[8], "tbtt") != 0) {
            q.target_tsf = 0ull;
        }
        rc = lp_twt_setup(&q);
        printf("twt setup rc %d\r\n", rc);
        return rc;
    }
    if (strcmp(argv[1], "net") == 0) {
        printf("twt net: link rx %u tx %u drop %u arp rx %u tx %u icmp rx %u tx %u\r\n",
               lwip_stats.link.recv, lwip_stats.link.xmit, lwip_stats.link.drop,
               lwip_stats.etharp.recv, lwip_stats.etharp.xmit,
               lwip_stats.icmp.recv, lwip_stats.icmp.xmit);
        return 0;
    }
    if (strcmp(argv[1], "auto") == 0) {
        if (argc > 2) {
            lp_twt_auto = (uint8_t)(strtoul(argv[2], NULL, 0) ? 1u : 0u);
        }
        printf("twt auto %u\r\n", lp_twt_auto);
        return 0;
    }
    if (strcmp(argv[1], "learn") == 0) {
        if (argc > 2) {
            lp_twt_learn = (uint8_t)(strtoul(argv[2], NULL, 0) ? 1u : 0u);
            if (!lp_twt_learn &&
                xTimerPendFunctionCall(lp_twt_rk_skip_learn, NULL, 0u, 0) != pdPASS) {
                lp_twt_rk.n_q_fail++;
            }
        }
        printf("twt learn %u\r\n", lp_twt_learn);
        return 0;
    }
    if (strcmp(argv[1], "ext") == 0) {
        if (argc > 2) {
            lp_twt_ext = (uint8_t)(strtoul(argv[2], NULL, 0) ? 1u : 0u);
        }
        printf("twt ext %u\r\n", lp_twt_ext);
        return 0;
    }
    if (strcmp(argv[1], "rktd") == 0) {
        if (argc > 2) {
            lp_twt_rktd = (uint8_t)(strtoul(argv[2], NULL, 0) ? 1u : 0u);
        }
        printf("twt rktd %u\r\n", lp_twt_rktd);
        return 0;
    }
    if (strcmp(argv[1], "tdskip") == 0) {
        if (argc > 2) {
            lp_twt_tdskip = (uint8_t)strtoul(argv[2], NULL, 0);
        }
        printf("twt tdskip %u\r\n", lp_twt_tdskip);
        return 0;
    }
    if (strcmp(argv[1], "refuse") == 0) {
        if (argc > 2) {
            lp_twt_refuse = (uint8_t)strtoul(argv[2], NULL, 0);
        }
        printf("twt refuse %u\r\n", lp_twt_refuse);
        return 0;
    }
    if (strcmp(argv[1], "rekey") == 0) {
        if (argc > 2) {
            lp_twt_rk.period_set_ms = (uint32_t)strtoul(argv[2], NULL, 0) * 1000u;
        }
        printf("twt rekey period set %lu ms\r\n", (unsigned long)lp_twt_rk.period_set_ms);
        return 0;
    }
    if (strcmp(argv[1], "redo") == 0) {
        if (argc > 2 && strtoul(argv[2], NULL, 0) != 0u) {
            lp_twt_redo_base_ms = (uint32_t)strtoul(argv[2], NULL, 0) * 1000u;
        }
        printf("twt redo base %lu ms\r\n", (unsigned long)lp_twt_redo_base_ms);
        return 0;
    }
    if (strcmp(argv[1], "hop") == 0) {
        uint32_t hop = argc > 2 ? (uint32_t)strtoul(argv[2], NULL, 0) : 0u;

        printf("twt hop max %lu\r\n", (unsigned long)lp_tickless_twt_hop(hop));
        return 0;
    }
    if (strcmp(argv[1], "down") == 0) {
        int rc = lp_twt_teardown();
        printf("twt teardown rc %d\r\n", rc);
        return rc;
    }
    if (strcmp(argv[1], "ps") == 0 && argc > 2) {
        int rc = strtoul(argv[2], NULL, 0) ? wifi_mgmr_sta_ps_enter() :
                                             wifi_mgmr_sta_ps_exit();
        printf("twt ps rc %d\r\n", rc);
        return rc;
    }
    printf("usage: lp twt [setup [mant exp dur cmd trig unann tbtt|0|grid ph mod rem] | net |"
           " auto [0|1] | ext [0|1] | rktd [0|1] | tdskip [n] | refuse [n] | learn [0|1] |"
           " rekey [s] | redo [s] | hop [n] | down | ps 1|0]\r\n");
    return -1;
}
