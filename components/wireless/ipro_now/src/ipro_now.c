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
 * @file ipro_now.c
 * @brief IPRO NOW on the IPRO6 Wi-Fi stack (API in ipro_now.h, protocol core in ipro_now_frame.c).
 *
 * The station interface stays unconnected and is held on the channel by remain-on-channel (ROC),
 * claimed again before it runs out. Frames leave through fhost_send_80211_frame_raw() at the rate
 * asked for (no CCK) and arrive through the fhost vendor action hook. Power save is off: dozing
 * between frames doubled the time per frame.
 *
 * Measured between two IPRO6M EVKs (2026-11-26/27), and why each piece is here:
 *  - The unassociated front end stays at its highest gain; a peer at arm's length overloads it and
 *    high rates fail. AUTO gain drives the same ladder an associated station uses (bba_pd_loop) from
 *    the peers' RSSI; hellos at 6 Mbps give it a level even when the data rate does not get through.
 *  - Frames over 384 B need macsw's long-frame buffers (CONFIG_WIFI_RAW_LONG_CNT), one per frame in
 *    flight, and enough descriptors (CONFIG_WIFI_RAW_TXFRAME_CNT).
 *  - The office's channel 6 was busy 95 % of the time and capped the link at 3 Mbit/s; channel 1 gave
 *    24 Mbit/s. ipro_now_survey() measures this.
 */

#include <stdio.h>
#include <string.h>

#include <generated/autoconf.h>

#include <FreeRTOS.h>
#include <semphr.h>
#include <task.h>

#include "fhost_api.h"
#include "wifi_mgmr_ext.h"

#include "ipro_now.h"
#include "ipro_now_frame.h"

/* Wi-Fi stack symbols with no public header */
extern int fhost_search_itf(char *name);     /* fhost.c */
extern uint32_t txl_frame_cca_busy_us(void); /* macsw txl_frame.c: time the MAC saw the medium busy, us */
extern bool macif_hw_bssid_is_zero(void);    /* macsw macif_fhost.c: the MAC's BSSID filter is zero */
/* receiver gain ladder, ipro6_rf phy/bba.c: rung 0 = HG (highest gain) .. 3 = LG */
extern void bba_pd_loop(int8_t rssi, int8_t gainopt);
extern void bba_set_pd_gain(uint8_t state);
extern void bba_set_pd_signal(uint8_t on);
extern void bba_set_pd_state(uint8_t state);
extern uint8_t bba_get_pd_state(void);
extern int phy_set_narrowband(uint8_t mhz);  /* ipro6_rf phy.c: taken at the next channel set */
extern uint8_t phy_get_narrowband(void);     /* what the radio runs now: 20, 10 or 5 */
extern int phy_set_narrowband_tx_offset(uint8_t mhz, int8_t qdb);
extern int8_t phy_get_narrowband_tx_offset(uint8_t mhz);
extern const int fhost_wifi_priority; /* ipro_os_adapter rtos_al.c: the Wi-Fi task's priority */

#define NOW_ITF     "wl1"
#define NOW_GAIN_HG 0u
#define NOW_GAIN_LG 3u

/* frames in flight: each data frame over 384 B holds one of macsw's long-frame buffers */
#ifdef CONFIG_WIFI_RAW_LONG_CNT
#define NOW_INFLIGHT_MAX CONFIG_WIFI_RAW_LONG_CNT
#else
#define NOW_INFLIGHT_MAX 1
#endif

#ifdef CONFIG_IPRO_NOW_TASK_PRIORITY
#define NOW_TASK_PRIORITY CONFIG_IPRO_NOW_TASK_PRIORITY
#else
#define NOW_TASK_PRIORITY 10
#endif

/* The MAC keeps a ROC's length in microseconds and compares times as signed 32-bit: it has to stay
 * well under 2^31 us (35 min). Claimed again (cancel + new ROC) a little before it ends. */
#define NOW_ROC_MS       600000u
#define NOW_ROC_REARM_MS 590000u
#define NOW_TICK_MS      20u
#define NOW_AGC_MS       100u
/* nothing heard from any peer this long: let the ladder fall back to the most sensitive rung */
#define NOW_AGC_LOST_MS  1000u
#define NOW_RATE_HELLO   IPRO_NOW_RATE_6M

/* The digital TX gain step at the narrow widths, quarter dB, set by ipro_now_init(). The RF code's own
 * (-12 at 10 MHz, -24 at 5 MHz) assume the narrowband resampling raises the output by 3 dB per halving.
 * Measured between two IPRO6M EVKs by the RSSI at the other board (2026-11-27), 5 MHz at -24 came out
 * about 5 dB below 20 MHz and 10 MHz at -12 about 1.5 dB below; -6 / 0 match 20 MHz. With 0 at 5 MHz
 * a link 10 m away held HT MCS7 with 99 % acknowledged, and one through a wall went from 23 % to 62 %.
 * Not yet checked with a power meter; the power density at 5 MHz is then 6 dB above 20 MHz's. */
#ifdef CONFIG_IPRO_NOW_TX_OFFSET_10
#define NOW_TX_OFFSET_10 CONFIG_IPRO_NOW_TX_OFFSET_10
#else
#define NOW_TX_OFFSET_10 (-6)
#endif
#ifdef CONFIG_IPRO_NOW_TX_OFFSET_5
#define NOW_TX_OFFSET_5 CONFIG_IPRO_NOW_TX_OFFSET_5
#else
#define NOW_TX_OFFSET_5 0
#endif
/* how long a 5 MHz seek listens for the peer's hello once it has found it (hellos every 200 ms by
 * default) */
#define NOW_SEEK_CONFIRM_MS 600u

typedef struct {
    bool used;
    bool data;
    bool bcast; /* to ipro_now_broadcast_mac: no acknowledgement to count */
    bool seek; /* a hello of ipro_now_seek(): its outcome is waited for */
    uint32_t seek_gen; /* which try it belongs to: a late confirmation of an earlier one is ignored */
    uint8_t dst[6];
} now_rec_t;

static struct {
    volatile bool up;
    volatile bool stop;
    volatile bool task_alive;   /* the service task has not exited yet */
    volatile uint32_t rx_busy;  /* now_rx() running (the RX task) */
    volatile bool off_channel; /* survey / channel change: sends fail at once */
    volatile bool rx_bcast;    /* take broadcast frames */
    uint16_t bcast_seq;
    int fvif;
    uint8_t mac[6];
    uint8_t channel;
    ipro_now_config_t cfg;
    volatile int rate_code; /* (format_mod << 8) | index, see fhost_send_80211_frame_raw() */
    unsigned slots_held;    /* tokens kept out of play: NOW_INFLIGHT_MAX - max_inflight */

    SemaphoreHandle_t tx_mutex;   /* the frame buffer, one send at a time */
    SemaphoreHandle_t chan_mutex; /* ROC claims, survey, channel changes */
    SemaphoreHandle_t slots;      /* frames in flight */
    SemaphoreHandle_t task_done;
    SemaphoreHandle_t seek_done;
    volatile bool seek_acked;
    volatile uint32_t seek_gen;
    TaskHandle_t task;
    uint32_t roc_t0_ms;

    inow_table_t table; /* under a critical section: the RX task, the Wi-Fi task and callers use it */
    now_rec_t recs[NOW_INFLIGHT_MAX];
    ipro_now_stats_t stats;

    int32_t agc_sum;
    uint32_t agc_n, agc_last_ms;

    ipro_now_recv_cb_t recv_cb;
    void *recv_arg;
    ipro_now_send_cb_t send_cb;
    void *send_arg;

    uint8_t txbuf[INOW_FRAME_MAX] __attribute__((aligned(4)));
} s_now;

const uint8_t ipro_now_broadcast_mac[6] = { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF };

static uint32_t now_ms(void)
{
    return (uint32_t)(xTaskGetTickCount() * portTICK_PERIOD_MS);
}

static uint16_t chan_freq(uint8_t ch)
{
    return (uint16_t)(2407u + 5u * ch);
}

/* The channel a frame came in on, from the PHY's frequency: right after a channel change the radio
 * still hears the old channel for a few ms, so s_now.channel can already be the new one. */
static uint8_t freq_chan(uint16_t mhz)
{
    if (mhz >= 2412u && mhz <= 2472u && (mhz - 2407u) % 5u == 0u) {
        return (uint8_t)((mhz - 2407u) / 5u);
    }
    return mhz == 2484u ? 14u : s_now.channel;
}

static int rate_code(ipro_now_rate_t r)
{
    uint8_t fmt, idx;

    return inow_rate_hw(r, &fmt, &idx) ? (int)((fmt << 8) | idx) : -1;
}

/* ---- receiver gain --------------------------------------------------------------------------- */

static void gain_force(uint8_t rung)
{
    bba_set_pd_gain(rung);
    bba_set_pd_signal(rung == NOW_GAIN_HG);
    bba_set_pd_state(rung);
}

/* AUTO: one ladder step per call from the peers' mean RSSI. Fixed: put the rung back when something
 * else moved it (bba_reset() parks the front end in HG). */
static void gain_step(uint32_t now)
{
    int32_t sum;
    uint32_t n, last;

    if (s_now.cfg.gain == IPRO_NOW_GAIN_HIGH || s_now.cfg.gain == IPRO_NOW_GAIN_LOW) {
        uint8_t want = s_now.cfg.gain == IPRO_NOW_GAIN_LOW ? NOW_GAIN_LG : NOW_GAIN_HG;
        if (bba_get_pd_state() != want) {
            gain_force(want);
        }
        return;
    }
    taskENTER_CRITICAL();
    sum = s_now.agc_sum;
    n = s_now.agc_n;
    last = s_now.agc_last_ms;
    s_now.agc_sum = 0;
    s_now.agc_n = 0;
    taskEXIT_CRITICAL();
    if (n != 0u) {
        bba_pd_loop((int8_t)(sum / (int32_t)n), -1);
    } else if (now - last > NOW_AGC_LOST_MS && bba_get_pd_state() != NOW_GAIN_HG) {
        bba_pd_loop(-100, -1);
    }
}

/* ---- channel --------------------------------------------------------------------------------- */

/* Cancel whatever ROC runs and claim ch for ms. A new ROC can be refused while the old one is still
 * being torn down, so try a few times. */
static int roc_claim(uint8_t ch, uint32_t ms)
{
    (void)wifi_mgmr_cancel_remain_on_channel(NOW_ITF);
    for (int i = 0; i < 20; i++) {
        if (wifi_mgmr_remain_on_channel(NOW_ITF, chan_freq(ch), ms) == 0) {
            return 0;
        }
        vTaskDelay(pdMS_TO_TICKS(5));
    }
    return -1;
}

static int claim_channel(uint8_t ch)
{
    int rc = roc_claim(ch, NOW_ROC_MS);

    taskENTER_CRITICAL();
    if (rc == 0) {
        s_now.stats.roc_rearms++;
    } else {
        s_now.stats.roc_errors++;
    }
    taskEXIT_CRITICAL();
    if (rc == 0) {
        s_now.channel = ch;
        s_now.stats.channel = ch;
        s_now.roc_t0_ms = now_ms();
    } else {
        /* the radio may hold no ROC now (or a short survey / seek one): have the service task
         * claim s_now.channel again in 200 ms rather than at the next renewal */
        s_now.roc_t0_ms = now_ms() - NOW_ROC_REARM_MS + 200u;
    }
    return rc;
}

/* busy[i] for channel i + 1; leaves the radio on channel 11. chan_mutex held, off_channel set. */
static void survey_run(uint8_t busy[IPRO_NOW_SURVEY_CHANNELS], uint16_t dwell_ms)
{
    for (uint8_t ch = 1; ch <= IPRO_NOW_SURVEY_CHANNELS; ch++) {
        uint32_t b0, b, t0, t;

        if (roc_claim(ch, dwell_ms + 200u) != 0) {
            busy[ch - 1u] = 100;
            continue;
        }
        vTaskDelay(pdMS_TO_TICKS(10)); /* onto the channel */
        b0 = txl_frame_cca_busy_us();
        t0 = now_ms();
        vTaskDelay(pdMS_TO_TICKS(dwell_ms));
        b = txl_frame_cca_busy_us() - b0;
        t = now_ms() - t0;
        b = t != 0u ? b / (t * 10u) : 100u; /* us / (ms * 1000) * 100 */
        busy[ch - 1u] = (uint8_t)(b > 100u ? 100u : b);
    }
}

/* ---- transmit -------------------------------------------------------------------------------- */

static now_rec_t *rec_alloc(void)
{
    now_rec_t *r = NULL;

    taskENTER_CRITICAL();
    for (unsigned i = 0; i < NOW_INFLIGHT_MAX; i++) {
        if (!s_now.recs[i].used) {
            r = &s_now.recs[i];
            r->used = true;
            break;
        }
    }
    taskEXIT_CRITICAL();
    return r;
}

static void rec_free(now_rec_t *r)
{
    taskENTER_CRITICAL();
    r->used = false;
    taskEXIT_CRITICAL();
}

/* The MAC is done with a frame (Wi-Fi task) */
static void now_tx_cfm(uint32_t frame_id, bool acked, void *arg)
{
    now_rec_t *r = arg;
    ipro_now_send_cb_t cb = s_now.send_cb;
    uint8_t dst[6];
    bool data;

    (void)frame_id;
    memcpy(dst, r->dst, 6);
    data = r->data;
    if (r->seek && r->seek_gen == s_now.seek_gen) {
        s_now.seek_acked = acked;
        (void)xSemaphoreGive(s_now.seek_done);
    }
    if (data && !r->bcast) {
        taskENTER_CRITICAL();
        if (acked) {
            s_now.stats.tx_acked++;
        } else {
            s_now.stats.tx_failed++;
        }
        taskEXIT_CRITICAL();
    }
    rec_free(r);
    (void)xSemaphoreGive(s_now.slots);
    if (data && cb != NULL) {
        cb(dst, acked, s_now.send_arg);
    }
}

/* One frame to a peer; the caller holds a slot, which comes back by now_tx_cfm() or here on failure.
 * seek: a hello of ipro_now_seek(), sent while the link is off its channel. */
static int tx_frame(const uint8_t dst[6], uint8_t type, const void *data, size_t len, int rate, bool seek)
{
    inow_sta_t *sta;
    now_rec_t *rec;
    uint16_t seq = 0;
    size_t n;
    int rc = IPRO_NOW_OK;
    bool bcast = inow_mac_is_broadcast(dst);

    (void)xSemaphoreTake(s_now.tx_mutex, portMAX_DELAY);
    taskENTER_CRITICAL();
    if (bcast) {
        seq = s_now.bcast_seq++; /* no peer: a counter of its own */
    } else {
        sta = inow_table_find(&s_now.table, dst);
        if (sta != NULL && sta->peer) {
            seq = sta->tx_seq++;
        } else {
            rc = IPRO_NOW_ERR_NOT_FOUND;
        }
    }
    taskEXIT_CRITICAL();
    rec = rc == IPRO_NOW_OK ? rec_alloc() : NULL;
    if (rc == IPRO_NOW_OK && rec == NULL) {
        rc = IPRO_NOW_ERR_STATE; /* cannot happen: a slot is held for every record */
    }
    if (rc == IPRO_NOW_OK) {
        memcpy(rec->dst, dst, 6);
        rec->data = type == INOW_TYPE_DATA;
        rec->bcast = bcast;
        rec->seek = seek;
        rec->seek_gen = s_now.seek_gen;
        n = inow_frame_build(s_now.txbuf, sizeof(s_now.txbuf), dst, s_now.mac, type, seq, data, len);
        if (n == 0u || (s_now.off_channel && !seek) ||
            fhost_send_80211_frame_raw(s_now.fvif, s_now.txbuf, (uint32_t)n, rate, now_tx_cfm, rec) != 0) {
            rec_free(rec);
            rc = IPRO_NOW_ERR_SEND;
        }
    }
    if (type == INOW_TYPE_DATA) {
        taskENTER_CRITICAL();
        if (rc == IPRO_NOW_OK && bcast) {
            s_now.stats.tx_broadcasts++;
        } else if (rc == IPRO_NOW_OK) {
            s_now.stats.tx_frames++;
            s_now.stats.tx_bytes += (uint32_t)len;
        } else {
            s_now.stats.tx_errors++;
        }
        taskEXIT_CRITICAL();
    }
    (void)xSemaphoreGive(s_now.tx_mutex);
    if (rc != IPRO_NOW_OK) {
        (void)xSemaphoreGive(s_now.slots);
    }
    return rc;
}

static void send_hellos(void)
{
    uint8_t peers[IPRO_NOW_MAX_PEERS][6];
    unsigned n = 0;

    taskENTER_CRITICAL();
    for (size_t i = 0; i < INOW_TABLE_SIZE && n < IPRO_NOW_MAX_PEERS; i++) {
        if (s_now.table.e[i].used && s_now.table.e[i].peer) {
            memcpy(peers[n++], s_now.table.e[i].mac, 6);
        }
    }
    taskEXIT_CRITICAL();
    for (unsigned i = 0; i < n; i++) {
        /* only into a free slot: while data flows, the data frames measure the link */
        if (xSemaphoreTake(s_now.slots, 0) == pdTRUE) {
            (void)tx_frame(peers[i], INOW_TYPE_HELLO, &s_now.channel, 1, rate_code(NOW_RATE_HELLO), false);
        }
    }
}

/* ---- receive (Wi-Fi RX task) ----------------------------------------------------------------- */

static void now_rx(struct fhost_frame_info *info, void *arg)
{
    inow_frame_t f;
    inow_sta_t *sta;
    ipro_now_recv_cb_t cb = NULL;
    void *cb_arg = NULL;
    bool fresh = false, bcast;
    uint32_t now;

    (void)arg;
    s_now.rx_busy++;
    if (!s_now.up || info == NULL || inow_frame_parse(info->payload, info->length, &f) != 0) {
        s_now.rx_busy--;
        return;
    }
    bcast = inow_mac_is_broadcast(f.dst);
    if (bcast ? !s_now.rx_bcast : memcmp(f.dst, s_now.mac, 6) != 0) {
        s_now.rx_busy--;
        return;
    }
    now = now_ms();
    taskENTER_CRITICAL();
    sta = inow_table_find(&s_now.table, f.src);
    if (bcast) {
        /* From anyone. Its level moves the receiver gain even before there is a peer: while a board
         * looks for others, a near one at the highest gain gets through one time in three (measured
         * at -14 dBm). Tracked in the table only if it is a peer or accept_any is on. */
        s_now.agc_sum += info->rssi;
        s_now.agc_n++;
        s_now.agc_last_ms = now;
        if (sta == NULL && s_now.cfg.accept_any) {
            sta = inow_table_track(&s_now.table, f.src);
        }
        if (sta != NULL && (sta->peer || s_now.cfg.accept_any)) {
            inow_sta_heard(sta, info->rssi, now);
        }
        if (f.type == INOW_TYPE_DATA) {
            s_now.stats.rx_frames++;
            s_now.stats.rx_broadcasts++;
            s_now.stats.rx_bytes += (uint32_t)f.len;
            cb = s_now.recv_cb;
            cb_arg = s_now.recv_arg;
        }
        sta = NULL; /* done: skip the unicast path below */
    } else if ((sta == NULL || !sta->peer) && !s_now.cfg.accept_any) {
        s_now.stats.rx_filtered++;
        sta = NULL;
    } else if (sta == NULL) {
        sta = inow_table_track(&s_now.table, f.src);
    }
    if (sta != NULL) {
        fresh = inow_sta_rx(sta, f.seq, f.retry, info->rssi, now);
        s_now.agc_sum += info->rssi;
        s_now.agc_n++;
        s_now.agc_last_ms = now;
        if (!fresh) {
            s_now.stats.rx_dups++;
        } else if (f.type == INOW_TYPE_HELLO) {
            s_now.stats.rx_hellos++;
            inow_sta_hello(sta, f.data, f.len);
        } else {
            s_now.stats.rx_frames++;
            s_now.stats.rx_bytes += (uint32_t)f.len;
            cb = s_now.recv_cb;
            cb_arg = s_now.recv_arg;
        }
    }
    taskEXIT_CRITICAL();
    if (cb != NULL) {
        ipro_now_recv_info_t ri;
        memcpy(ri.src, f.src, 6);
        ri.rssi = info->rssi;
        ri.channel = freq_chan(info->freq);
        ri.broadcast = bcast;
        cb(&ri, f.data, f.len, cb_arg);
    }
    s_now.rx_busy--;
}

/* ---- service task: ROC renewal, hellos, gain ---------------------------------------------------- */

static void now_task(void *arg)
{
    uint32_t last_hello = now_ms(), last_gain = now_ms();

    (void)arg;
    while (!s_now.stop) {
        uint32_t now = now_ms();

        /* signed: a claim between reading now and here makes the difference negative, not huge */
        if ((int32_t)(now - s_now.roc_t0_ms) >= (int32_t)NOW_ROC_REARM_MS &&
            xSemaphoreTake(s_now.chan_mutex, 0) == pdTRUE) {
            s_now.off_channel = true;
            (void)claim_channel(s_now.channel);
            s_now.off_channel = false;
            (void)xSemaphoreGive(s_now.chan_mutex);
        }
        if (s_now.cfg.hello_ms != 0u && now - last_hello >= s_now.cfg.hello_ms && !s_now.off_channel) {
            last_hello = now;
            send_hellos();
        }
        if (now - last_gain >= NOW_AGC_MS) {
            last_gain = now;
            gain_step(now);
        }
        vTaskDelay(pdMS_TO_TICKS(NOW_TICK_MS));
    }
    s_now.task_alive = false;
    (void)xSemaphoreGive(s_now.task_done);
    vTaskDelete(NULL);
}

/* ---- API ------------------------------------------------------------------------------------- */

/* The calls that block or send must not run in a Wi-Fi task (the callbacks run there): the Wi-Fi
 * task is what hands slots back, and the raw send path relies on its caller being below it. */
static bool in_wifi_task(void)
{
    return uxTaskPriorityGet(NULL) >= (UBaseType_t)fhost_wifi_priority;
}

static bool records_idle(void)
{
    for (unsigned i = 0; i < NOW_INFLIGHT_MAX; i++) {
        if (s_now.recs[i].used) {
            return false;
        }
    }
    return true;
}

static bool sync_objects(void)
{
    /* created once and kept: a confirmation may still arrive after ipro_now_deinit() gave up waiting */
    if (s_now.tx_mutex == NULL) {
        s_now.tx_mutex = xSemaphoreCreateMutex();
        s_now.chan_mutex = xSemaphoreCreateMutex();
        s_now.slots = xSemaphoreCreateCounting(NOW_INFLIGHT_MAX, NOW_INFLIGHT_MAX);
        s_now.task_done = xSemaphoreCreateBinary();
        s_now.seek_done = xSemaphoreCreateBinary();
    }
    return s_now.tx_mutex != NULL && s_now.chan_mutex != NULL && s_now.slots != NULL && s_now.task_done != NULL &&
           s_now.seek_done != NULL;
}

int ipro_now_init(const ipro_now_config_t *cfg)
{
    uint8_t busy[IPRO_NOW_SURVEY_CHANNELS], ch;
    unsigned k;

    if (s_now.up) {
        return IPRO_NOW_ERR_STATE;
    }
    if (cfg == NULL || cfg->channel > 13u || rate_code(cfg->rate) < 0 || cfg->gain > IPRO_NOW_GAIN_LOW ||
        cfg->max_inflight > NOW_INFLIGHT_MAX || inow_bw_mhz(cfg->bandwidth) == 0u) {
        return IPRO_NOW_ERR_ARG;
    }
    if (!sync_objects()) {
        return IPRO_NOW_ERR_NO_MEM;
    }
    /* the last session's task or frames still out (its deinit gave up waiting): not yet */
    if (s_now.task_alive || !records_idle() || in_wifi_task()) {
        return IPRO_NOW_ERR_STATE;
    }
    s_now.fvif = fhost_search_itf(NOW_ITF);
    if (s_now.fvif < 0 || wifi_mgmr_sta_mac_get(s_now.mac) != 0) {
        return IPRO_NOW_ERR_WIFI;
    }
    s_now.cfg = *cfg;
    s_now.rate_code = rate_code(cfg->rate);
    inow_table_init(&s_now.table);
    memset(s_now.recs, 0, sizeof(s_now.recs));
    memset(&s_now.stats, 0, sizeof(s_now.stats));
    s_now.agc_sum = 0;
    s_now.agc_n = 0;
    s_now.agc_last_ms = now_ms();
    s_now.stop = false;
    s_now.rx_bcast = false;
    s_now.off_channel = false;

    /* only max_inflight of the slots in play */
    k = cfg->max_inflight != 0u ? cfg->max_inflight : NOW_INFLIGHT_MAX;
    s_now.slots_held = 0;
    for (unsigned i = k; i < NOW_INFLIGHT_MAX; i++) {
        s_now.slots_held += xSemaphoreTake(s_now.slots, 0) == pdTRUE ? 1u : 0u;
    }

    (void)wifi_mgmr_sta_ps_exit();
    gain_force(cfg->gain == IPRO_NOW_GAIN_LOW ? NOW_GAIN_LG : NOW_GAIN_HG);

    (void)xSemaphoreTake(s_now.chan_mutex, portMAX_DELAY);
    /* the first claim below reprograms the radio at this width, the survey runs at it already */
    (void)phy_set_narrowband_tx_offset(10, (int8_t)(NOW_TX_OFFSET_10));
    (void)phy_set_narrowband_tx_offset(5, (int8_t)(NOW_TX_OFFSET_5));
    (void)phy_set_narrowband(inow_bw_mhz(cfg->bandwidth));
    ch = cfg->channel;
    if (ch == 0u) {
        survey_run(busy, 200);
        ch = inow_pick_channel(busy);
    }
    if (claim_channel(ch) != 0) {
        (void)wifi_mgmr_cancel_remain_on_channel(NOW_ITF);
        (void)phy_set_narrowband(20);
        (void)xSemaphoreGive(s_now.chan_mutex);
        for (unsigned i = 0; i < s_now.slots_held; i++) {
            (void)xSemaphoreGive(s_now.slots);
        }
        return IPRO_NOW_ERR_WIFI;
    }
    (void)xSemaphoreGive(s_now.chan_mutex);

    fhost_rx_set_vendor_action_cb(inow_oui, now_rx, NULL);
    s_now.up = true;
    s_now.task_alive = true;
    if (xTaskCreate(now_task, "ipro_now", 768, NULL, NOW_TASK_PRIORITY, &s_now.task) != pdPASS) {
        s_now.task_alive = false;
        (void)ipro_now_deinit();
        return IPRO_NOW_ERR_NO_MEM;
    }
    return IPRO_NOW_OK;
}

int ipro_now_deinit(void)
{
    unsigned k, got = 0;
    uint32_t t0 = now_ms();

    if (!s_now.up) {
        return IPRO_NOW_ERR_STATE;
    }
    if (in_wifi_task()) {
        return IPRO_NOW_ERR_STATE;
    }
    /* no channel change, survey or seek in the middle of this */
    (void)xSemaphoreTake(s_now.chan_mutex, portMAX_DELAY);
    if (s_now.task != NULL) {
        /* if it does not stop in time, task_alive keeps the next ipro_now_init() out until it has */
        s_now.stop = true;
        (void)xSemaphoreTake(s_now.task_done, pdMS_TO_TICKS(1000));
        s_now.task = NULL;
    }
    /* wait for the frames in flight; a straggler keeps its record, which keeps the next init out */
    k = NOW_INFLIGHT_MAX - s_now.slots_held;
    while (got < k && now_ms() - t0 < 500u) {
        got += xSemaphoreTake(s_now.slots, pdMS_TO_TICKS(10)) == pdTRUE ? 1u : 0u;
    }
    fhost_rx_set_vendor_action_cb(NULL, NULL, NULL);
    s_now.up = false;
    /* a frame being delivered right now: let the receive callback finish before the caller frees
     * what it uses */
    for (int i = 0; i < 200 && s_now.rx_busy != 0u; i++) {
        vTaskDelay(1);
    }
    (void)wifi_mgmr_cancel_remain_on_channel(NOW_ITF);
    /* 20 MHz again from the next channel set on (a connection, a scan) */
    (void)phy_set_narrowband(20);
    (void)xSemaphoreGive(s_now.chan_mutex);
    for (unsigned i = 0; i < got + s_now.slots_held; i++) {
        (void)xSemaphoreGive(s_now.slots);
    }
    s_now.slots_held = 0;
    return IPRO_NOW_OK;
}

static bool mac_ok(const uint8_t mac[6])
{
    return mac != NULL && (mac[0] & 1u) == 0u;
}

int ipro_now_add_peer(const uint8_t mac[6])
{
    int rc;

    if (!s_now.up) {
        return IPRO_NOW_ERR_STATE;
    }
    if (!mac_ok(mac)) {
        return IPRO_NOW_ERR_ARG;
    }
    taskENTER_CRITICAL();
    rc = inow_table_add_peer(&s_now.table, mac, (uint16_t)xTaskGetTickCount());
    taskEXIT_CRITICAL();
    return rc;
}

int ipro_now_del_peer(const uint8_t mac[6])
{
    int rc;

    if (!s_now.up) {
        return IPRO_NOW_ERR_STATE;
    }
    if (mac == NULL) {
        return IPRO_NOW_ERR_ARG;
    }
    taskENTER_CRITICAL();
    rc = inow_table_del_peer(&s_now.table, mac);
    taskEXIT_CRITICAL();
    return rc;
}

int ipro_now_get_peer_info(const uint8_t mac[6], ipro_now_peer_info_t *info)
{
    inow_sta_t *sta;
    int rc = IPRO_NOW_ERR_NOT_FOUND;

    if (mac == NULL || info == NULL) {
        return IPRO_NOW_ERR_ARG;
    }
    taskENTER_CRITICAL();
    sta = inow_table_find(&s_now.table, mac);
    if (sta != NULL) {
        info->rssi = inow_sta_rssi(sta);
        info->rx_frames = sta->rx_frames;
        info->last_rx_ms = sta->last_rx_ms;
        info->channel = sta->hello_channel;
        rc = IPRO_NOW_OK;
    }
    taskEXIT_CRITICAL();
    return rc;
}

int ipro_now_register_recv_cb(ipro_now_recv_cb_t cb, void *arg)
{
    taskENTER_CRITICAL();
    s_now.recv_arg = arg;
    s_now.recv_cb = cb;
    taskEXIT_CRITICAL();
    return IPRO_NOW_OK;
}

int ipro_now_register_send_cb(ipro_now_send_cb_t cb, void *arg)
{
    taskENTER_CRITICAL();
    s_now.send_arg = arg;
    s_now.send_cb = cb;
    taskEXIT_CRITICAL();
    return IPRO_NOW_OK;
}

int ipro_now_send(const uint8_t dst[6], const void *data, size_t len, uint32_t timeout_ms)
{
    if (!s_now.up) {
        return IPRO_NOW_ERR_STATE;
    }
    if ((!mac_ok(dst) && !inow_mac_is_broadcast(dst)) || data == NULL || len == 0u || len > IPRO_NOW_MAX_DATA_LEN) {
        return IPRO_NOW_ERR_ARG;
    }
    if (in_wifi_task()) {
        return IPRO_NOW_ERR_STATE;
    }
    if (xSemaphoreTake(s_now.slots, pdMS_TO_TICKS(timeout_ms)) != pdTRUE) {
        return IPRO_NOW_ERR_TIMEOUT;
    }
    /* a broadcast goes once, unacknowledged: at the most robust rate */
    return tx_frame(dst, INOW_TYPE_DATA, data, len,
                    inow_mac_is_broadcast(dst) ? rate_code(NOW_RATE_HELLO) : s_now.rate_code, false);
}

int ipro_now_set_rx_broadcast(bool on)
{
    if (!s_now.up) {
        return IPRO_NOW_ERR_STATE;
    }
    /* broadcasts carry A3 = 0, which the MAC passes only while its BSSID is zero */
    if (on && !macif_hw_bssid_is_zero()) {
        return IPRO_NOW_ERR_WIFI;
    }
    s_now.rx_bcast = on;
    return IPRO_NOW_OK;
}

int ipro_now_set_channel(uint8_t channel)
{
    int rc;

    if (!s_now.up) {
        return IPRO_NOW_ERR_STATE;
    }
    if (channel < 1u || channel > 13u) {
        return IPRO_NOW_ERR_ARG;
    }
    if (in_wifi_task()) {
        return IPRO_NOW_ERR_STATE;
    }
    (void)xSemaphoreTake(s_now.chan_mutex, portMAX_DELAY);
    s_now.off_channel = true;
    rc = claim_channel(channel) == 0 ? IPRO_NOW_OK : IPRO_NOW_ERR_WIFI;
    if (rc != IPRO_NOW_OK) {
        (void)claim_channel(s_now.channel); /* back to where it was */
    }
    s_now.off_channel = false;
    (void)xSemaphoreGive(s_now.chan_mutex);
    return rc;
}

int ipro_now_get_channel(void)
{
    return s_now.up ? (int)s_now.channel : IPRO_NOW_ERR_STATE;
}

int ipro_now_survey(uint8_t busy[IPRO_NOW_SURVEY_CHANNELS], uint16_t dwell_ms)
{
    int rc;

    if (!s_now.up) {
        return IPRO_NOW_ERR_STATE;
    }
    if (busy == NULL || dwell_ms < 20u || dwell_ms > 5000u) {
        return IPRO_NOW_ERR_ARG;
    }
    if (in_wifi_task()) {
        return IPRO_NOW_ERR_STATE;
    }
    (void)xSemaphoreTake(s_now.chan_mutex, portMAX_DELAY);
    s_now.off_channel = true;
    survey_run(busy, dwell_ms);
    rc = claim_channel(s_now.channel) == 0 ? IPRO_NOW_OK : IPRO_NOW_ERR_WIFI;
    s_now.off_channel = false;
    (void)xSemaphoreGive(s_now.chan_mutex);
    return rc;
}

/* One hello to peer on channel ch, where the radio is now; true if its MAC acknowledged it */
static bool seek_try(const uint8_t peer[6], uint8_t ch)
{
    if (xSemaphoreTake(s_now.slots, pdMS_TO_TICKS(100)) != pdTRUE) {
        return false;
    }
    s_now.seek_gen++;
    (void)xSemaphoreTake(s_now.seek_done, 0);
    if (tx_frame(peer, INOW_TYPE_HELLO, &ch, 1, rate_code(NOW_RATE_HELLO), true) != IPRO_NOW_OK) {
        return false;
    }
    /* an absent peer: the MAC gives up after its retries, well within this */
    return xSemaphoreTake(s_now.seek_done, pdMS_TO_TICKS(100)) == pdTRUE && s_now.seek_acked;
}

/* At 5 MHz a board 40 MHz away (channel n +- 8) is heard too, some 36 dB down, and acknowledges:
 * an alias of the quarter-clocked receiver (two IPRO6M EVKs 10 cm apart, 2026-11-27: 91 of 100
 * frames from channel 11 arrived on channel 3 at -66 dBm instead of -30). So a seek can find the
 * peer on the wrong one of the two. The peer's own hellos name its channel: wait a little for one
 * and move there. A peer that sends none (hello_ms 0, or a version before this) leaves found. */
static uint8_t seek_confirm(const uint8_t peer[6], uint8_t found)
{
    uint32_t t0 = now_ms(), n0 = 0;
    uint8_t said = 0;
    inow_sta_t *sta;

    taskENTER_CRITICAL();
    sta = inow_table_find(&s_now.table, peer);
    n0 = sta != NULL ? sta->hellos : 0u;
    taskEXIT_CRITICAL();
    while (said == 0u && now_ms() - t0 < NOW_SEEK_CONFIRM_MS) {
        vTaskDelay(pdMS_TO_TICKS(20));
        taskENTER_CRITICAL();
        sta = inow_table_find(&s_now.table, peer);
        if (sta != NULL && sta->hellos != n0) {
            said = sta->hello_channel;
        }
        taskEXIT_CRITICAL();
    }
    if (said == 0u || said == found || roc_claim(said, 500u) != 0) {
        return found;
    }
    vTaskDelay(pdMS_TO_TICKS(5)); /* onto the channel */
    return (seek_try(peer, said) || seek_try(peer, said)) ? said : found;
}

int ipro_now_seek(const uint8_t peer[6], uint32_t timeout_ms)
{
    static const uint8_t order[] = { 1, 6, 11, 2, 3, 4, 5, 7, 8, 9, 10, 12, 13 };
    uint32_t t0 = now_ms();
    int found = 0;
    inow_sta_t *sta;

    if (!s_now.up) {
        return IPRO_NOW_ERR_STATE;
    }
    if (!mac_ok(peer)) {
        return IPRO_NOW_ERR_ARG;
    }
    if (in_wifi_task()) {
        return IPRO_NOW_ERR_STATE;
    }
    taskENTER_CRITICAL();
    sta = inow_table_find(&s_now.table, peer);
    found = (sta != NULL && sta->peer) ? 0 : IPRO_NOW_ERR_NOT_FOUND;
    taskEXIT_CRITICAL();
    if (found != 0) {
        return found;
    }
    (void)xSemaphoreTake(s_now.chan_mutex, portMAX_DELAY);
    s_now.off_channel = true;
    /* where we are first: it costs nothing if the peer is already there */
    if (seek_try(peer, s_now.channel) || seek_try(peer, s_now.channel)) {
        found = s_now.channel;
    }
    while (found == 0 && now_ms() - t0 < timeout_ms) {
        for (size_t i = 0; i < sizeof(order) && found == 0; i++) {
            /* long enough for seek_confirm() to listen on it */
            if (roc_claim(order[i], 500u + NOW_SEEK_CONFIRM_MS) != 0) {
                continue; /* not allowed here (country setting) */
            }
            vTaskDelay(pdMS_TO_TICKS(5)); /* onto the channel */
            if (seek_try(peer, order[i]) || seek_try(peer, order[i])) {
                found = order[i];
            }
        }
    }
    if (found != 0 && s_now.cfg.bandwidth == IPRO_NOW_BW_5MHZ) {
        found = seek_confirm(peer, (uint8_t)found);
    }
    if (claim_channel(found != 0 ? (uint8_t)found : s_now.channel) != 0 && found != 0) {
        found = 0;
    }
    s_now.off_channel = false;
    (void)xSemaphoreGive(s_now.chan_mutex);
    return found != 0 ? found : IPRO_NOW_ERR_TIMEOUT;
}

int ipro_now_set_rate(ipro_now_rate_t rate)
{
    int code = rate_code(rate);

    if (code < 0) {
        return IPRO_NOW_ERR_ARG;
    }
    s_now.cfg.rate = rate;
    s_now.rate_code = code;
    return IPRO_NOW_OK;
}

int ipro_now_set_gain(ipro_now_gain_t gain)
{
    if (gain > IPRO_NOW_GAIN_LOW) {
        return IPRO_NOW_ERR_ARG;
    }
    s_now.cfg.gain = gain;
    if (s_now.up && gain != IPRO_NOW_GAIN_AUTO) {
        gain_force(gain == IPRO_NOW_GAIN_LOW ? NOW_GAIN_LG : NOW_GAIN_HG);
    }
    return IPRO_NOW_OK;
}

int ipro_now_set_bandwidth(ipro_now_bw_t bw)
{
    int rc;

    if (!s_now.up) {
        return IPRO_NOW_ERR_STATE;
    }
    if (inow_bw_mhz(bw) == 0u) {
        return IPRO_NOW_ERR_ARG;
    }
    if (in_wifi_task()) {
        return IPRO_NOW_ERR_STATE;
    }
    (void)xSemaphoreTake(s_now.chan_mutex, portMAX_DELAY);
    s_now.off_channel = true;
    (void)phy_set_narrowband(inow_bw_mhz(bw));
    /* a new ROC on the same channel: the MAC goes idle and sets the channel, which the new width
     * makes a different one for the PHY */
    rc = claim_channel(s_now.channel) == 0 ? IPRO_NOW_OK : IPRO_NOW_ERR_WIFI;
    if (rc == IPRO_NOW_OK) {
        s_now.cfg.bandwidth = bw;
    } else {
        /* the radio kept the old width: ask for it again (the service task claims the channel soon) */
        (void)phy_set_narrowband(inow_bw_mhz(s_now.cfg.bandwidth));
    }
    s_now.off_channel = false;
    (void)xSemaphoreGive(s_now.chan_mutex);
    return rc;
}

int ipro_now_get_bandwidth(void)
{
    return s_now.up ? (int)s_now.cfg.bandwidth : IPRO_NOW_ERR_STATE;
}

int ipro_now_set_tx_offset(ipro_now_bw_t bw, int8_t qdb)
{
    uint8_t mhz = inow_bw_mhz(bw);

    if (mhz != 10u && mhz != 5u) {
        return IPRO_NOW_ERR_ARG;
    }
    return phy_set_narrowband_tx_offset(mhz, qdb) == 0 ? IPRO_NOW_OK : IPRO_NOW_ERR_ARG;
}

int8_t ipro_now_get_tx_offset(ipro_now_bw_t bw)
{
    uint8_t mhz = inow_bw_mhz(bw);

    return mhz == 10u || mhz == 5u ? phy_get_narrowband_tx_offset(mhz) : 0;
}

int ipro_now_get_mac(uint8_t mac[6])
{
    if (mac == NULL) {
        return IPRO_NOW_ERR_ARG;
    }
    return wifi_mgmr_sta_mac_get(mac) == 0 ? IPRO_NOW_OK : IPRO_NOW_ERR_WIFI;
}

void ipro_now_get_stats(ipro_now_stats_t *stats)
{
    if (stats == NULL) {
        return;
    }
    taskENTER_CRITICAL();
    *stats = s_now.stats;
    taskEXIT_CRITICAL();
    stats->gain_state = bba_get_pd_state();
    stats->bandwidth_mhz = phy_get_narrowband();
}

void ipro_now_reset_stats(void)
{
    taskENTER_CRITICAL();
    {
        uint8_t ch = s_now.stats.channel;
        memset(&s_now.stats, 0, sizeof(s_now.stats));
        s_now.stats.channel = ch;
    }
    taskEXIT_CRITICAL();
}
