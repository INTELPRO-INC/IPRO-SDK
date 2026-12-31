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
#include "br_wifi_apply.h"
#include "br_management.h"
#include "br_factory_reset.h"
#include "br_wifi_storage.h"
#include "wifi_backhaul.h"
#include "FreeRTOS.h"
#include "task.h"
#include "ipro_log.h"
#include <ipro_matter_wifi.h>
#include <ipro_matter_wifi_connect.h>
#include <ipro_matter_wifi_scan.h>
#include <wifi_mgmr.h>
#include <wifi_mgmr_ext.h>
#include <fhost.h>
#include <fhost_wpa.h>
#include <lwip/netif.h>
#include <lwip/tcpip.h>
#include <string.h>

_Static_assert((int)FHOST_VIF_SCANNING == BR_WIFI_RAW_SCANNING && (int)FHOST_VIF_AUTHENTICATING == BR_WIFI_RAW_AUTHENTICATING &&
               (int)FHOST_VIF_ASSOCIATING == BR_WIFI_RAW_ASSOCIATING && (int)FHOST_VIF_ASSOCIATED == BR_WIFI_RAW_ASSOCIATED &&
               (int)FHOST_VIF_COMPLETED == BR_WIFI_RAW_COMPLETED, "supplicant state numbering");

/* fhost_connect.h, private to ipro_fhost: ends the VIF's native CONNECT worker
 * as the manager's 20 MHz reconnect does (removing the WPA interface wakes its
 * association wait) and waits up to timeout_ms for it to exit. 0 when no
 * worker is left; a no-op when none exists. */
extern int fhost_ipc_connect_task_end(int vif, uint32_t timeout_ms);

#define TAG "BR-WIFI"
#define APPLY_MS 30000u    /* Association plus IPv4 (spec 3.4), from the connect request. */
#define CONNECT_MS 25000u  /* The worker's association wait, which starts after its preparation. */
#define IP_GRACE_MS 5000u  /* DHCP after an association that ends near APPLY_MS. */
/* Stopping the current station. With the test this fits the app's 45 s
 * SETUP_STATE poll: 10 + 30 s, plus 5 s only after a late association. */
#define STOP_MS 10000u
#define CANCEL_AFTER_MS 1500u /* A stop without a connect worker to wait for ends well before. */
#define ROLLBACK_MS 200000u /* The manager's default, as the boot restore. */
#define COMMIT_TRIES 5u     /* Storage BUSY: retried once per step. */
#define SCAN_BUDGET_MS 7000u
#define SCAN_WAIT_MS 8000u /* WIFI_SCAN answers within 8 s (spec 3.3). */
#define UNSUPPORTED_SLOTS 16u
/* The saved-network supervisor's check period; it reconnects after two checks
 * in a row found nothing bringing the station back. */
#define SUPERVISE_MS 15000u

enum { IDLE, STOPPING, CONNECTING, WAIT_IP, COMMIT };
/* What rollback_op is: a connect back to the saved network, or a stop (also
 * the apply's own stop while STOPPING). */
enum { NO_ROLLBACK, ROLLBACK_CONNECT, ROLLBACK_STOP };
static struct {
    struct br_wifi_profile profile; /* Under test; wiped when the operation ends. */
    uint32_t operation, rollback_op;
    TickType_t deadline, cancel_at, recheck, supervise_at;
    int max_state;
    uint8_t phase, rollback, kind, state, result, seq, reason, tries;
    bool boot_checked, stop_started;
    bool restore; /* A failed apply: once rollback_op and the cancel task end, back to the saved network. */
    uint8_t orphaned; /* Supervisor checks in a row with nothing reconnecting. */
    uint16_t reconnects; /* Supervisor reconnects since boot. */
} s; /* .bss: max_state is set to UNKNOWN when each attempt starts. */
/* Written by the BLE worker only, except that the cancel task clears
 * sCancelRunning as it exits. */
static volatile bool sCancelWanted, sCancelRunning;
/* FNV-1a of the open/enterprise SSIDs in the last scan: WIFI_APPLY refuses them. */
static uint32_t sUnsupported[UNSUPPORTED_SLOTS];

static uint32_t ssid_hash(const uint8_t *ssid, size_t length)
{
    uint32_t hash = 2166136261u;
    while (length--) hash = (hash ^ *ssid++) * 16777619u;
    return hash;
}

/* The managed connect behind the Matter path: it replaces the STA network and
 * re-enables automatic reconnection after a later link loss (the spec's
 * re-enable). A worker timeout removes the WPA interface: no retries after it. */
static int start_connect(const struct br_wifi_profile *profile, uint32_t timeout_ms, uint32_t *operation)
{
    ipro_wifi_connect_request request = {.timeout_ms = timeout_ms, .ssid_length = profile->ssid_len,
        .key_length = profile->key_len, .security = profile->akm, .pmf = profile->pmf};
    memcpy(request.ssid, profile->ssid, sizeof(request.ssid));
    memcpy(request.key, profile->key, sizeof(request.key));
    const int error = ipro_wifi_connect_start(&request, sizeof(request), operation);
    br_wifi_profile_wipe(&request, sizeof(request));
    return error;
}

static struct br_wifi_attempt attempt(uint32_t result, int max_state)
{
    struct br_wifi_attempt a = {.result = result, .max_state = max_state, .sae = s.profile.akm == 2};
    taskENTER_CRITICAL();
    a.status = wifiMgmr.wifi_mgmr_stat_info.status_code;
    a.reason = wifiMgmr.wifi_mgmr_stat_info.reason_code;
    taskEXIT_CRITICAL();
    return a;
}

static bool connected(void)
{
    ipro_wifi_connectivity_snapshot wifi;
    return ipro_wifi_connectivity_read(&wifi) == 0 && wifi.associated && wifi.ipv4_assigned;
}

/* The stop operation waits for every native connect worker: the boot restore,
 * a rollback, the manager's reconnect backstop or DHCP recovery (each up to
 * 200 s), or a test that outlived its budget. This task ends them while it is
 * wanted. A worker still preparing is not woken: waiting for a scan it has no
 * WPA interface yet, hence the loop; waiting for the old network's teardown,
 * the removal makes its fhost_wpa_get_supplicant_state() fail with an
 * undefined result (SDK). That wait is normally short, so the task starts
 * only after CANCEL_AFTER_MS, and STOP_MS bounds the apply in any case.
 * Blocking WPA commands: its own task. */
static void cancel_connect(void *unused)
{
    (void)unused;
    while (sCancelWanted)
        if (fhost_ipc_connect_task_end(MGMR_VIF_STA, 500) == 0) vTaskDelay(pdMS_TO_TICKS(200));
    sCancelRunning = false;
    vTaskDelete(NULL);
}

/* Asks for the cancel task, or for its end. True once no cancel task runs. */
static bool cancel(bool wanted)
{
    sCancelWanted = wanted;
    if (wanted && !sCancelRunning) {
        sCancelRunning = true; /* Before the task exists: it clears the flag when done. */
        if (xTaskCreate(cancel_connect, "br_wifi_cancel", 1024, NULL, tskIDLE_PRIORITY + 2, NULL) != pdPASS)
            sCancelRunning = false; /* Asked again on a later step. */
    }
    return !sCancelRunning;
}

/* Flash is untouched: go back to the saved network, or stop the rejected
 * credentials from retrying when there is none. */
static void restore_saved(void)
{
    struct br_wifi_profile previous = {0};
    bool present = false;
    if (br_wifi_storage_load(&previous, &present) == 0 && present &&
        start_connect(&previous, ROLLBACK_MS, &s.rollback_op) == 0) s.rollback = ROLLBACK_CONNECT;
    else if (ipro_wifi_disconnect_start(&s.rollback_op) == 0) s.rollback = ROLLBACK_STOP;
    br_wifi_profile_wipe(&previous, sizeof(previous));
}

/* The rollback shares the single connect slot: consume its result first. After
 * a failed apply (restore), keep ending what is still pending, then restore
 * once the cancel task has gone (it would end that connect too). True when
 * nothing is left. */
static bool rollback_done(void)
{
    uint32_t result = 0;
    const int taken = s.rollback == ROLLBACK_CONNECT ? ipro_wifi_connect_take(s.rollback_op, &result) :
                      s.rollback == ROLLBACK_STOP ? ipro_wifi_disconnect_take(s.rollback_op, &result) : 0;
    if (taken == 1) {
        if (s.restore) (void)cancel(true);
        return false;
    }
    s.rollback = NO_ROLLBACK;
    if (!s.restore) return true;
    if (!cancel(false)) return false;
    s.restore = false;
    restore_saved();
    return s.rollback == NO_ROLLBACK;
}

static void fail(uint8_t reason)
{
    IPRO_LOGW(TAG, "Apply %u failed reason=%u state=%d stack_free_words=%u", s.seq, reason, s.max_state,
              (unsigned)uxTaskGetStackHighWaterMark(NULL));
    s.phase = IDLE; s.state = BR_OP_FAILED; s.result = s.reason = reason;
    br_wifi_profile_wipe(&s.profile, sizeof(s.profile));
    s.restore = true; /* Spec 3.4 step 5, after whatever is still pending. */
    (void)rollback_done();
}

uint8_t br_wifi_apply_start(const struct br_wifi_profile *profile, uint8_t *op_seq)
{
    struct br_wifi_boot_status boot = {0};
    br_wifi_boot_status_get(&boot);
    if (s.phase != IDLE || !boot.manager_ready) return BR_BLE_STATUS_BUSY;
    const uint32_t hash = ssid_hash(profile->ssid, profile->ssid_len);
    for (unsigned i = 0; i < UNSUPPORTED_SLOTS; ++i)
        if (sUnsupported[i] && sUnsupported[i] == hash) return BR_BLE_STATUS_UNSUPPORTED;
    const TickType_t now = xTaskGetTickCount();
    /* STOPPING first waits for (and ends) a pending rollback; this test
     * supersedes its restore and the boot restore's outcome. */
    s.restore = s.stop_started = false;
    s.boot_checked = true;
    s.profile = *profile;
    s.deadline = now + pdMS_TO_TICKS(STOP_MS);
    s.cancel_at = now + pdMS_TO_TICKS(CANCEL_AFTER_MS);
    s.phase = STOPPING; s.kind = BR_OP_WIFI_APPLY; s.state = BR_OP_RUNNING; s.result = 0;
    s.seq = s.seq == 255 ? 1 : s.seq + 1;
    *op_seq = s.seq;
    IPRO_LOGI(TAG, "Apply %u started", s.seq);
    return BR_BLE_STATUS_OK;
}

static void track_state(void)
{
    /* Count only states of this attempt: start after it was seen scanning. */
    const int raw = wifi_mgmr_sta_state_get_ext();
    if (raw < 0 || raw > BR_WIFI_RAW_COMPLETED) return;
    if (s.max_state == BR_WIFI_RAW_UNKNOWN) { if (raw <= BR_WIFI_RAW_SCANNING) s.max_state = raw; }
    else if (raw > s.max_state) s.max_state = raw;
}

/* Stop the current station and its automatic reconnection, then start the
 * test. From CANCEL_AFTER_MS on the cancel task ends the connect worker the
 * stop waits for; after STOP_MS the apply fails and what is still pending
 * ends in the background before the restore. */
static void stopping(TickType_t now)
{
    bool waiting = s.rollback && !rollback_done();
    if (!waiting && !s.stop_started) {
        const int started = ipro_wifi_disconnect_start(&s.rollback_op);
        if (started < 0) { fail(BR_WIFI_REASON_INTERNAL); return; }
        if (started == 0) { s.rollback = ROLLBACK_STOP; s.stop_started = true; }
        waiting = true; /* 1: the slot is busy, retried on the next step. */
    }
    /* The cancel task would end the test connect too: it must be gone first. */
    if (!waiting && cancel(false)) {
        s.max_state = BR_WIFI_RAW_UNKNOWN;
        if (start_connect(&s.profile, CONNECT_MS, &s.operation) != 0) { fail(BR_WIFI_REASON_INTERNAL); return; }
        s.phase = CONNECTING;
        s.deadline = now + pdMS_TO_TICKS(APPLY_MS);
        return;
    }
    if ((int32_t)(now - s.deadline) >= 0) {
        IPRO_LOGW(TAG, "Apply %u: the station did not stop within %u ms", s.seq, STOP_MS);
        fail(BR_WIFI_REASON_INTERNAL);
    } else if (waiting) (void)cancel((int32_t)(now - s.cancel_at) >= 0);
}

bool br_wifi_apply_pending(void)
{
    const TickType_t now = xTaskGetTickCount();
    return s.phase != IDLE || !s.boot_checked ||
           ((s.rollback || s.restore || s.reason) && (int32_t)(now - s.recheck) >= 0) ||
           (int32_t)(now - s.supervise_at) >= 0;
}

bool br_wifi_apply_busy(void)
{
    return s.phase != IDLE || s.restore || s.rollback == ROLLBACK_CONNECT;
}

static bool reconnecting(void);

/* The saved network is the BR's backhaul: it is never given up. The manager's
 * own retries end for good when a connect worker times out (200 s without
 * the AP: the boot restore, the reconnect backstop, a rollback), because the
 * timeout removes the WPA interface and only a disconnect re-arms the
 * backstop. An AP that is replaced or off for longer than that left the BR
 * offline until a reboot. Each check finding the station offline with
 * nothing reconnecting it counts; two in a row start a 200 s connect to the
 * saved network, which scans for the AP all along, on any channel. Not while
 * a factory reset is committed or its erase failed (the profile is to go). */
static void supervise(void)
{
    struct br_wifi_boot_status boot = {0};
    br_wifi_boot_status_get(&boot);
    const bool waiting = s.phase != IDLE || s.rollback || s.restore || !boot.manager_ready ||
                         boot.phase == BR_WIFI_BOOT_WAIT_MANAGER || boot.phase == BR_WIFI_BOOT_RESTORING ||
                         br_factory_reset_pending() || br_factory_reset_incomplete();
    if (waiting || connected() || reconnecting()) { s.orphaned = 0; return; }
    if (++s.orphaned < 2) return;
    s.orphaned = 0;
    struct br_wifi_profile saved = {0};
    bool present = false;
    if (br_wifi_storage_load(&saved, &present) == 0 && present &&
        start_connect(&saved, ROLLBACK_MS, &s.rollback_op) == 0) {
        s.rollback = ROLLBACK_CONNECT;
        ++s.reconnects;
        IPRO_LOGW(TAG, "Station offline with no reconnect in progress: reconnecting to the saved network "
                  "(attempt %u, heap=%u)", (unsigned)s.reconnects, (unsigned)xPortGetFreeHeapSize());
    }
    br_wifi_profile_wipe(&saved, sizeof(saved));
}

const struct br_wifi_profile *br_wifi_apply_process(void)
{
    uint32_t result = 0;
    if (!s.boot_checked) {
        struct br_wifi_boot_status boot = {0};
        br_wifi_boot_status_get(&boot);
        if (boot.phase == BR_WIFI_BOOT_COMPLETE || boot.phase == BR_WIFI_BOOT_FAILED) {
            s.boot_checked = true;
            if (boot.profile_present && (boot.phase == BR_WIFI_BOOT_FAILED || !boot.result_valid ||
                boot.result != IPRO_WIFI_CONNECT_CONNECTED) && !s.reason) {
                struct br_wifi_attempt a = attempt(boot.result_valid ? boot.result : BR_WIFI_RESULT_UNKNOWN,
                                                   BR_WIFI_RAW_UNKNOWN);
                a.sae = false;
                s.reason = boot.phase == BR_WIFI_BOOT_FAILED ? BR_WIFI_REASON_INTERNAL : br_wifi_failure_reason(&a);
            }
        }
    }
    const TickType_t now = xTaskGetTickCount();
    switch (s.phase) {
    case STOPPING:
        stopping(now);
        break;
    case CONNECTING: {
        track_state();
        const int taken = ipro_wifi_connect_take(s.operation, &result);
        if (taken == 1) {
            /* Past its own budget (a stuck preparation): adopt the worker as
             * the rollback, which the cancel task ends before the restore. */
            if ((int32_t)(now - s.deadline) >= (int32_t)pdMS_TO_TICKS(IP_GRACE_MS)) {
                s.rollback = ROLLBACK_CONNECT; s.rollback_op = s.operation;
                fail(BR_WIFI_REASON_TIMEOUT);
            }
            break;
        }
        if (taken != 0) fail(BR_WIFI_REASON_INTERNAL);
        else if (result == IPRO_WIFI_CONNECT_CONNECTED) {
            s.phase = WAIT_IP;
            /* The worker's association wait began after its preparation: leave DHCP its time. */
            if ((int32_t)(s.deadline - now) < (int32_t)pdMS_TO_TICKS(IP_GRACE_MS))
                s.deadline = now + pdMS_TO_TICKS(IP_GRACE_MS);
        } else { struct br_wifi_attempt a = attempt(result, s.max_state); fail(br_wifi_failure_reason(&a)); }
        break;
    }
    case WAIT_IP:
        if (connected()) { s.phase = COMMIT; s.tries = 0; return &s.profile; }
        if ((int32_t)(now - s.deadline) >= 0) {
            ipro_wifi_connectivity_snapshot wifi;
            const bool associated = ipro_wifi_connectivity_read(&wifi) == 0 && wifi.associated;
            struct br_wifi_attempt a = attempt(associated ? IPRO_WIFI_CONNECT_CONNECTED : IPRO_WIFI_CONNECT_NOT_CONNECTED,
                                               s.max_state);
            fail(br_wifi_failure_reason(&a));
        }
        break;
    case COMMIT:
        return &s.profile;
    default:
        /* Idle: the rollback and a recorded failure are polled once a second;
         * the failure ends once the station is connected again. */
        if ((int32_t)(now - s.recheck) >= 0) {
            s.recheck = now + pdMS_TO_TICKS(1000);
            if (s.rollback || s.restore) (void)rollback_done();
            if (s.reason && connected()) s.reason = BR_WIFI_REASON_NONE;
        }
        if ((int32_t)(now - s.supervise_at) >= 0) {
            s.supervise_at = now + pdMS_TO_TICKS(SUPERVISE_MS);
            supervise();
        }
        break;
    }
    return NULL;
}

void br_wifi_apply_committed(uint8_t status)
{
    if (s.phase != COMMIT) return;
    /* BUSY: another storage reader or writer (shell); the next steps retry. */
    if (status == BR_BLE_STATUS_BUSY && ++s.tries < COMMIT_TRIES) return;
    if (status != BR_BLE_STATUS_OK) {
        /* Spec 3.4 step 5: not left on an unsaved network; back to the saved one. */
        IPRO_LOGW(TAG, "Apply %u connected, save failed status=%u", s.seq, status);
        fail(BR_WIFI_REASON_INTERNAL);
        return;
    }
    s.phase = IDLE; s.state = BR_OP_SUCCEEDED; s.result = s.reason = BR_WIFI_REASON_NONE;
    br_wifi_profile_wipe(&s.profile, sizeof(s.profile));
    IPRO_LOGI(TAG, "Apply %u connected and saved heap=%u stack_free_words=%u", s.seq,
              (unsigned)xPortGetFreeHeapSize(), (unsigned)uxTaskGetStackHighWaterMark(NULL));
}

uint8_t br_wifi_apply_channel(void)
{
    ipro_wifi_connectivity_snapshot wifi;
    int channel = 0;
    /* The manager prints when there is no operating channel: ask only when associated. */
    if (ipro_wifi_connectivity_read(&wifi) != 0 || !wifi.associated || wifi_mgmr_sta_channel_get(&channel) != 0 ||
        channel < 1 || channel > 14) return 0;
    return (uint8_t)channel;
}

/* The manager reconnects by itself: a join is under way (scanning to the key
 * handshake, or associated waiting for DHCP), or the supplicant is between
 * its rescans with automatic reconnection on. A worker timeout or a stop
 * removes the interface or turns reconnection off; a connect worker that
 * disabled the network and gave up leaves it INACTIVE, which rescans never. */
static bool reconnecting(void)
{
    if (fhost_wpa_get_state(MGMR_VIF_STA) == FHOST_WPA_STATE_STOPPED) return false;
    const int raw = wifi_mgmr_sta_state_get_ext();
    return raw >= BR_WIFI_RAW_SCANNING || (raw == FHOST_VIF_DISCONNECTED && !wifiMgmr.disable_autoreconnect);
}

void br_wifi_apply_state(struct br_setup_state *out, bool saved)
{
    struct br_wifi_boot_status boot = {0};
    br_wifi_boot_status_get(&boot);
    ipro_wifi_connectivity_snapshot wifi;
    const bool ready = ipro_wifi_connectivity_read(&wifi) == 0;
    const bool associated = ready && wifi.associated, online = associated && wifi.ipv4_assigned;
    out->op_kind = s.kind; out->op_state = s.state; out->op_result = s.result; out->op_seq = s.seq;
    if (associated) {
        int rssi = 0;
        if (wifi_mgmr_sta_rssi_get(&rssi) == 0 && rssi < 0 && rssi >= -128) out->wifi_rssi = (int8_t)rssi;
        out->wifi_channel = br_wifi_apply_channel();
        LOCK_TCPIP_CORE();
        struct netif *sta = fhost_to_net_if(MGMR_VIF_STA);
        if (sta) memcpy(out->ipv4, &netif_ip4_addr(sta)->addr, 4); /* lwIP keeps network order. */
        UNLOCK_TCPIP_CORE();
    }
    if (s.phase != IDLE) out->wifi_state = BR_WIFI_TESTING;
    else if (online) out->wifi_state = BR_WIFI_CONNECTED;
    else if (!saved) out->wifi_state = BR_WIFI_NOT_CONFIGURED;
    else if (boot.phase == BR_WIFI_BOOT_WAIT_MANAGER || boot.phase == BR_WIFI_BOOT_RESTORING ||
             s.rollback == ROLLBACK_CONNECT || s.restore || associated || reconnecting())
        out->wifi_state = BR_WIFI_CONNECTING;
    else out->wifi_state = s.reason ? BR_WIFI_FAILED : BR_WIFI_SAVED_IDLE;
    out->wifi_reason = online ? BR_WIFI_REASON_NONE : s.reason;
    /* The network in use or being tried, from the manager's connect parameters:
     * the SSID only, copied like br_wifi_save's snapshot. */
    if (out->wifi_state == BR_WIFI_NOT_CONFIGURED) return;
    taskENTER_CRITICAL();
    const uint8_t len = wifiMgmr.sta_connect_param.ssid_len;
    if (len <= sizeof(out->ssid) && len <= sizeof(wifiMgmr.sta_connect_param.ssid)) {
        memcpy(out->ssid, wifiMgmr.sta_connect_param.ssid, len);
        out->ssid_len = len;
    }
    taskEXIT_CRITICAL();
}

size_t br_wifi_scan_run(uint8_t *response)
{
    struct br_wifi_boot_status boot = {0};
    br_wifi_boot_status_get(&boot);
    response[0] = BR_BLE_STATUS_BUSY;
    if (!boot.manager_ready) { response[0] = BR_BLE_STATUS_NOT_READY; return 1; }
    if (s.phase != IDLE) return 1;
    /* 2.7 KB snapshot: heap for the request only, not the BLE worker stack. */
    ipro_wifi_scan_snapshot *scan = pvPortMalloc(sizeof(*scan));
    uint32_t operation = 0, result = IPRO_WIFI_SCAN_FAILED;
    if (!scan) return 1;
    int taken = ipro_wifi_scan_start(NULL, 0, SCAN_BUDGET_MS, &operation) == 0 ? 1 : -1;
    const TickType_t end = xTaskGetTickCount() + pdMS_TO_TICKS(SCAN_WAIT_MS);
    while (taken == 1 && (taken = ipro_wifi_scan_take_results(operation, &result, scan, sizeof(*scan))) == 1 &&
           (int32_t)(xTaskGetTickCount() - end) < 0) vTaskDelay(pdMS_TO_TICKS(100));
    size_t length = 1;
    /* A failed or timed-out scan is BUSY: the app retries; an empty list would read as "no networks". */
    if (taken == 0 && result == IPRO_WIFI_SCAN_SUCCESS) {
        response[0] = BR_BLE_STATUS_OK;
        length += br_wifi_scan_list(scan, response + 1, BR_WIFI_SCAN_BODY_MAX);
        memset(sUnsupported, 0, sizeof(sUnsupported));
        unsigned slots = 0;
        for (size_t at = 2; at < length && slots < UNSUPPORTED_SLOTS; at += 4u + response[at]) {
            const uint8_t security = response[at + 3u + response[at]];
            if (security == BR_SEC_OPEN || security == BR_SEC_ENTERPRISE)
                sUnsupported[slots++] = ssid_hash(response + at + 1, response[at]);
        }
    }
    IPRO_LOGI(TAG, "Scan status=%u result=%lu networks=%u bytes=%u", response[0], (unsigned long)result,
              response[0] == BR_BLE_STATUS_OK ? response[1] : 0, (unsigned)length);
    vPortFree(scan);
    return length;
}
