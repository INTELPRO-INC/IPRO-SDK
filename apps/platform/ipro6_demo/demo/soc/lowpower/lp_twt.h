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
 */
#ifndef LP_TWT_H
#define LP_TWT_H

#include <stdint.h>

struct macsw_twt_req;

enum lp_twt_phase {
    LP_TWT_IDLE = 0,
    LP_TWT_WAIT,
    LP_TWT_ACTIVE,
    LP_TWT_FAILED,
};

/* req->target_tsf value: next TBTT + 15 ms, computed at send time */
#define LP_TWT_TARGET_TBTT  UINT64_MAX

void lp_twt_default_req(struct macsw_twt_req *q);
int lp_twt_setup(const struct macsw_twt_req *req);
/* Wi-Fi events: setup after GOT_IP when the AP is a TWT Responder */
void lp_twt_on_got_ip(void);
void lp_twt_on_disconnect(void);
int lp_twt_teardown(void);
/* Teardown resent on standby wakes until the AP acks one */
int lp_twt_teardown_owed(void);
int lp_twt_phase(void);
/* 1 when the stored answer is an ACCEPT inside the request limits */
int lp_twt_accept_ok(void);
int lp_twt_cli(int argc, char **argv);

/* Agreement as the tickless standby schedules it (AP TSF, us) */
struct lp_tl_twt {
    uint64_t sp0_tsf;       /* start of an SP */
    uint32_t int_us;        /* wake interval */
    uint32_t dur_us;        /* SP duration */
    uint32_t bi_us;         /* AP beacon interval */
};

/* Standby wakes for the SPs of s; NULL = DTIM schedule */
void lp_tickless_twt_set(const struct lp_tl_twt *s);
/* Standby armed (1) or ended (0): the agreement lives only while armed */
void lp_twt_on_standby(int armed);
void lp_tickless_twt_print(void);
/* Longest beacon hop between SPs, 1..60 beacons; 0 queries. Below 60
 * a TIM hit between SPs is fetched, at 60 it waits for the SP. */
uint32_t lp_tickless_twt_hop(uint32_t hop);

/* Standby events while a rekey guard waits for the AP to drop TWT */
enum lp_twt_gev {
    LP_TWT_GEV_WAKE = 0,    /* task woke: teardown again if needed */
    LP_TWT_GEV_DATA,        /* wake delivered data or a KA ack */
    LP_TWT_GEV_EMPTY,       /* WIFI wake without data */
};
void lp_twt_guard_ev(int ev);
/* 1 while the guard has no teardown ack or sees a DL stall */
int lp_twt_guard_hold(void);
/* 1 while a setup request waits for its answer: no PDS entry */
int lp_twt_setup_hold(void);
/* Acked keepalive, PM=0: sends a due setup. 1 = await its answer */
int lp_twt_on_ka(void);
/* Clears the macsw beacon-loss count. */
void lp_twt_link_ok(void);

#endif
