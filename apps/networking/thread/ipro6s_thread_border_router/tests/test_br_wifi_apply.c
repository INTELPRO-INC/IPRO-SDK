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

/* Host test of br_wifi_apply.c (WIFI_APPLY, spec 3.4; WIFI_SCAN refusals; the
 * Wi-Fi half of SETUP_STATE) against a fake Wi-Fi manager: the single
 * connect/stop slot of br_wifi_connect_operation.c, native connect workers the
 * BR does not own (boot restore, the manager's reconnect backstop), the cancel
 * task, profile storage and the connectivity snapshot. Time advances in 100 ms
 * BLE worker steps, as br_management_process() runs; the cancel task gets one
 * blocking call per step. Every log line is checked for the passphrases. */
#include "br_wifi_apply.h"
#include "br_management.h"
#include "br_wifi_storage.h"
#include "br_factory_reset.h"
#include "wifi_backhaul.h"
#include "task.h"
#include <ipro_matter_wifi.h>
#include <ipro_matter_wifi_connect.h>
#include <ipro_matter_wifi_scan.h>
#include <wifi_mgmr.h>
#include <wifi_mgmr_ext.h>
#include <fhost_wpa.h>
#include <lwip/netif.h>
#include <assert.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

wifi_mgmr_t wifiMgmr;
static TickType_t sNow = 1000;
static struct br_wifi_boot_status sBoot;
static struct br_wifi_profile sSaved;
static bool sHasSaved, sAssociated, sIpv4;
static int sRaw = FHOST_VIF_DISCONNECTED;
static enum fhost_wpa_state sWpa = FHOST_WPA_STATE_STOPPED;
static struct netif sNetif = {.ip_addr = {.addr = 0x0A01A8C0u}}; /* 192.168.1.10 in network order */
static const char *const kSecrets[] = {"old-passphrase", "new-passphrase", "other-passphrase", "cafe-passphrase"};

/* The shared connect/stop slot. A stop completes once no native worker is left. */
static struct {
    uint32_t sequence, id, result, timeout_ms;
    bool stop, pending, ready;
    uint8_t ssid[32], ssid_length;
} sSlot;
static int sStartError, sStopError;
static unsigned sConnects, sStops;
/* A native CONNECT worker exists. Mine: it is the slot's connect. Boot: the
 * boot restore. Deaf: still preparing, so the WPA interface removal misses it. */
static bool sNative, sNativeMine, sNativeBoot, sNativeDeaf;
static unsigned sKills;

/* The cancel task, run up to its next blocking call once per step. */
static void (*sTask)(void *);
static jmp_buf sYield;
static bool sInTask;
static unsigned sTasksCreated;

static uint8_t sStore = BR_BLE_STATUS_OK; /* What the next commit store returns. */
static unsigned sStores;

void test_log(const char *tag, const char *format, ...)
{
    char line[256];
    va_list args;
    va_start(args, format);
    vsnprintf(line, sizeof(line), format, args);
    va_end(args);
    for (size_t i = 0; i < sizeof(kSecrets) / sizeof(kSecrets[0]); ++i) assert(!strstr(line, kSecrets[i]));
    if (getenv("VERBOSE")) printf("[%7u] %s: %s\n", (unsigned)sNow, tag, line);
}

size_t xPortGetFreeHeapSize(void) { return 100000; }
TickType_t xTaskGetTickCount(void) { return sNow; }
unsigned uxTaskGetStackHighWaterMark(void *task) { (void)task; return 256; }
void vTaskDelay(TickType_t ticks)
{
    if (sInTask) longjmp(sYield, 1);
    sNow += ticks;
}
BaseType_t xTaskCreate(void (*task)(void *), const char *name, uint32_t stack_words, void *argument,
                       unsigned priority, void *handle)
{
    assert(!sTask && !strcmp(name, "br_wifi_cancel") && stack_words >= 512 && !argument && priority > 0 && !handle);
    sTask = task; ++sTasksCreated;
    return pdPASS;
}
void vTaskDelete(void *task)
{
    assert(!task && sInTask);
    sTask = NULL;
    longjmp(sYield, 1);
}
static void run_task(void)
{
    if (!sTask) return;
    sInTask = true;
    if (!setjmp(sYield)) sTask(NULL);
    sInTask = false;
}

static void native_exit(uint32_t result)
{
    assert(sNative);
    sNative = sNativeDeaf = false;
    if (sNativeMine) { sSlot.pending = false; sSlot.ready = true; sSlot.result = result; }
    if (sNativeBoot) { sBoot.phase = BR_WIFI_BOOT_COMPLETE; sBoot.result_valid = true; sBoot.result = result; }
    sNativeMine = sNativeBoot = false;
}
static void foreign_worker(bool boot)
{
    assert(!sNative);
    sNative = true; sNativeMine = false; sNativeBoot = boot;
}
int fhost_ipc_connect_task_end(int vif, uint32_t timeout_ms);
int fhost_ipc_connect_task_end(int vif, uint32_t timeout_ms)
{
    assert(vif == MGMR_VIF_STA && timeout_ms > 0 && sInTask);
    ++sKills;
    if (sNative && sNativeDeaf) longjmp(sYield, 1); /* Waited timeout_ms; the worker is still there. */
    if (sNative) { sWpa = FHOST_WPA_STATE_STOPPED; native_exit(IPRO_WIFI_CONNECT_NOT_CONNECTED); }
    return 0;
}

int ipro_wifi_connect_start(const ipro_wifi_connect_request *request, uint32_t size, uint32_t *operation)
{
    *operation = 0;
    assert(request && size == sizeof(*request) && !sInTask);
    if (sStartError) return sStartError;
    if (sSlot.pending || sSlot.ready) return 1;
    if (sNative) return -1; /* The manager admits one CONNECT worker per VIF. */
    sSlot.id = ++sSlot.sequence; sSlot.stop = false; sSlot.pending = true; sSlot.ready = false;
    sSlot.timeout_ms = request->timeout_ms; sSlot.ssid_length = request->ssid_length;
    memcpy(sSlot.ssid, request->ssid, sizeof(sSlot.ssid));
    sNative = sNativeMine = true;
    sWpa = FHOST_WPA_STATE_NOT_CONNECTED; wifiMgmr.disable_autoreconnect = 0; /* Managed connect. */
    ++sConnects; *operation = sSlot.id;
    return 0;
}
static int take(uint32_t operation, uint32_t *result, bool stop)
{
    *result = 0;
    assert(!sInTask);
    if (!operation || operation != sSlot.id || sSlot.stop != stop) return -1;
    if (stop && sSlot.pending && !sNative) {
        /* The stop disables reconnection and the network: the station is off. */
        sSlot.pending = false; sSlot.ready = true; sSlot.result = IPRO_WIFI_DISCONNECT_SUCCEEDED;
        wifiMgmr.disable_autoreconnect = 1; sAssociated = sIpv4 = false; sRaw = FHOST_VIF_DISCONNECTED;
    }
    if (sSlot.pending) return 1;
    if (!sSlot.ready) return -1;
    *result = sSlot.result; sSlot.ready = false; sSlot.id = 0;
    return 0;
}
int ipro_wifi_connect_take(uint32_t operation, uint32_t *result) { return take(operation, result, false); }
int ipro_wifi_disconnect_start(uint32_t *operation)
{
    *operation = 0;
    assert(!sInTask);
    if (sStopError) return sStopError;
    if (sSlot.pending || sSlot.ready) return 1;
    sSlot.id = ++sSlot.sequence; sSlot.stop = true; sSlot.pending = true; sSlot.ready = false;
    ++sStops; *operation = sSlot.id;
    return 0;
}
int ipro_wifi_disconnect_take(uint32_t operation, uint32_t *result) { return take(operation, result, true); }

int br_wifi_boot_status_get(struct br_wifi_boot_status *status) { *status = sBoot; return 0; }
static bool sResetPending;
bool br_factory_reset_pending(void) { return sResetPending; }
static bool sResetIncomplete;
bool br_factory_reset_incomplete(void) { return sResetIncomplete; }
int br_wifi_storage_load(struct br_wifi_profile *profile, bool *present)
{
    *present = sHasSaved;
    memset(profile, 0, sizeof(*profile));
    if (sHasSaved) *profile = sSaved;
    return 0;
}
int ipro_wifi_connectivity_read(ipro_wifi_connectivity_snapshot *output)
{
    memset(output, 0, sizeof(*output));
    output->ready = output->enabled = 1;
    output->associated = sAssociated; output->ipv4_assigned = sAssociated && sIpv4;
    return 0;
}
int wifi_mgmr_sta_state_get_ext(void) { return sRaw; }
int wifi_mgmr_sta_rssi_get(int *rssi) { *rssi = -48; return 0; }
int wifi_mgmr_sta_channel_get(int *channel) { *channel = 6; return 0; }
void *fhost_to_net_if(uint8_t fhost_vif_idx) { assert(fhost_vif_idx == MGMR_VIF_STA); return &sNetif; }
enum fhost_wpa_state fhost_wpa_get_state(int fhost_vif_idx) { assert(fhost_vif_idx == MGMR_VIF_STA); return sWpa; }

static ipro_wifi_scan_snapshot sScan;
int ipro_wifi_scan_start(const uint8_t *ssid, uint32_t length, uint32_t timeout_ms, uint32_t *operation)
{
    assert(!ssid && !length && timeout_ms && timeout_ms <= 8000);
    *operation = 77;
    return 0;
}
int ipro_wifi_scan_take_results(uint32_t operation, uint32_t *result, ipro_wifi_scan_snapshot *out, uint32_t size)
{
    assert(operation == 77 && size == sizeof(*out));
    *out = sScan; *result = IPRO_WIFI_SCAN_SUCCESS;
    return 0;
}

/* One BLE worker step (br_management_process), then the cancel task's turn. */
static void step(void)
{
    sNow += 100;
    if (br_wifi_apply_pending()) {
        const struct br_wifi_profile *tested = br_wifi_apply_process();
        if (tested) {
            ++sStores;
            if (sStore == BR_BLE_STATUS_OK) { sSaved = *tested; sHasSaved = true; }
            br_wifi_apply_committed(sStore);
        }
    }
    run_task();
}
static void steps(unsigned ms) { for (unsigned t = 0; t < ms; t += 100) step(); }
/* Steps until cond holds, failing after max_ms. */
#define STEP_UNTIL(cond, max_ms) do { const TickType_t t0_ = sNow; \
    while (!(cond)) { assert(sNow - t0_ < (TickType_t)(max_ms)); step(); } } while (0)

static struct br_wifi_profile profile(const char *ssid, const char *key)
{
    struct br_wifi_profile p = {.magic = {'B', 'W', '0', '1'}, .ssid_len = (uint8_t)strlen(ssid),
                                .key_len = (uint8_t)strlen(key), .pmf = 1, .akm = 1};
    memcpy(p.ssid, ssid, p.ssid_len); memcpy(p.key, key, p.key_len);
    return p;
}
static struct br_setup_state state(void)
{
    struct br_setup_state st = {0};
    br_wifi_apply_state(&st, sHasSaved);
    return st;
}
static bool connecting_to(const char *ssid)
{
    return sSlot.pending && !sSlot.stop && sSlot.ssid_length == strlen(ssid) && !memcmp(sSlot.ssid, ssid, sSlot.ssid_length);
}
static uint8_t sSeq;
static void apply_ok(const struct br_wifi_profile *p)
{
    uint8_t seq = 0;
    assert(br_wifi_apply_start(p, &seq) == BR_BLE_STATUS_OK);
    assert(seq == (sSeq == 255 ? 1 : sSeq + 1));
    sSeq = seq;
    const struct br_setup_state st = state();
    assert(st.wifi_state == BR_WIFI_TESTING && st.op_kind == BR_OP_WIFI_APPLY && st.op_state == BR_OP_RUNNING &&
           st.op_seq == seq);
    assert(br_wifi_apply_busy());
}
/* Tests the saved profile again (a success leaves it saved). */
static void apply_saved(void)
{
    const struct br_wifi_profile again = sSaved;
    assert(sSaved.ssid_len);
    apply_ok(&again);
}
/* The test's association succeeds and DHCP answers. */
static void join(void)
{
    sRaw = FHOST_VIF_COMPLETED; sWpa = FHOST_WPA_STATE_CONNECTED;
    native_exit(IPRO_WIFI_CONNECT_CONNECTED);
    sAssociated = sIpv4 = true;
}
static void expect_op(uint8_t op_state, uint8_t result)
{
    const struct br_setup_state st = state();
    assert(st.op_state == op_state && st.op_result == result && st.op_seq == sSeq);
}
/* Nothing left: no apply, rollback, cancel task or slot result. */
static void settled(void)
{
    STEP_UNTIL(!br_wifi_apply_busy() && !sTask && !sSlot.pending && !sSlot.ready, 3000);
}

/* Boot restore of a saved profile whose AP refuses the old key: it would hold
 * the manager's connect worker for 200 s. The apply's stop ends it at 1.5 s. */
static void test_boot_restore_cancelled(void)
{
    const struct br_wifi_profile old = profile("HomeNet", "old-passphrase"), next = profile("HomeNet", "new-passphrase");
    sSaved = old; sHasSaved = true;
    sBoot = (struct br_wifi_boot_status){.phase = BR_WIFI_BOOT_RESTORING, .manager_ready = true, .profile_present = true};
    foreign_worker(true);
    sWpa = FHOST_WPA_STATE_NOT_CONNECTED; sRaw = FHOST_VIF_SCANNING;
    steps(300);
    assert(state().wifi_state == BR_WIFI_CONNECTING && !br_wifi_apply_busy());
    const TickType_t started = sNow;
    apply_ok(&next);
    STEP_UNTIL(connecting_to("HomeNet"), 3000);
    assert(sNow - started >= 1500 && sKills >= 1 && sStops == 1 && sTasksCreated == 1);
    assert(sSlot.timeout_ms == 25000 && sBoot.phase == BR_WIFI_BOOT_COMPLETE);
    assert(state().wifi_state == BR_WIFI_TESTING);
    step(); step();
    join();
    STEP_UNTIL(state().op_state != BR_OP_RUNNING, 1000);
    expect_op(BR_OP_SUCCEEDED, BR_WIFI_REASON_NONE);
    assert(sHasSaved && !memcmp(&sSaved, &next, sizeof(next)));
    /* The superseded boot result does not become a failure reason. */
    const struct br_setup_state st = state();
    assert(st.wifi_state == BR_WIFI_CONNECTED && st.wifi_reason == BR_WIFI_REASON_NONE && st.wifi_rssi == -48 &&
           st.wifi_channel == 6 && st.ipv4[0] == 0xC0 && st.ipv4[3] == 0x0A);
    settled();
}

/* The manager's own reconnect backstop (not started by the BR) after the
 * router's password changed: the apply must not wait for its 200 s. */
static void test_backstop_cancelled(void)
{
    sAssociated = sIpv4 = false; sRaw = FHOST_VIF_SCANNING; sWpa = FHOST_WPA_STATE_NOT_CONNECTED;
    foreign_worker(false);
    assert(state().wifi_state == BR_WIFI_CONNECTING); /* Spec 3.2: reconnect */
    const struct br_wifi_profile next = profile("HomeNet", "other-passphrase");
    const unsigned kills = sKills;
    apply_ok(&next);
    STEP_UNTIL(connecting_to("HomeNet"), 3000);
    assert(sKills > kills && !sNativeBoot);
    join();
    STEP_UNTIL(state().op_state != BR_OP_RUNNING, 1000);
    expect_op(BR_OP_SUCCEEDED, BR_WIFI_REASON_NONE);
    settled();
}

/* A worker the removal cannot reach: STOPPING ends at 10 s with FAILED
 * (the app polls for 45 s); the stop and the cancel task continue in the
 * background, then the saved network is restored. */
static void test_stop_bounded(void)
{
    const struct br_wifi_profile saved = sSaved;
    sAssociated = sIpv4 = false;
    foreign_worker(false); sNativeDeaf = true;
    const unsigned connects = sConnects;
    const TickType_t started = sNow;
    apply_saved();
    STEP_UNTIL(state().op_state != BR_OP_RUNNING, 10300);
    assert(sNow - started >= 10000);
    expect_op(BR_OP_FAILED, BR_WIFI_REASON_INTERNAL);
    assert(state().wifi_state == BR_WIFI_CONNECTING && state().wifi_reason == BR_WIFI_REASON_INTERNAL);
    steps(5000);
    assert(sTask && sConnects == connects && br_wifi_apply_busy());
    sNativeDeaf = false; /* The worker reaches its association wait: the next removal ends it. */
    STEP_UNTIL(connecting_to("HomeNet"), 3000);
    assert(sSlot.timeout_ms == 200000 && !sTask);
    join();
    STEP_UNTIL(state().wifi_state == BR_WIFI_CONNECTED, 1500);
    assert(state().wifi_reason == BR_WIFI_REASON_NONE && !memcmp(&sSaved, &saved, sizeof(saved)));
    settled();
}

/* Unknown network: FAILED NOT_FOUND, flash untouched, back to the saved one. */
static void test_failure_restores(void)
{
    const struct br_wifi_profile saved = sSaved, wrong = profile("Neighbour", "other-passphrase");
    apply_ok(&wrong);
    STEP_UNTIL(connecting_to("Neighbour"), 1000);
    assert(!sAssociated && sTasksCreated == 3); /* The stop needed no cancel task. */
    sRaw = FHOST_VIF_SCANNING;
    wifiMgmr.wifi_mgmr_stat_info.status_code = wifiMgmr.wifi_mgmr_stat_info.reason_code = 0xFFFF;
    step();
    native_exit(IPRO_WIFI_CONNECT_NOT_CONNECTED);
    step();
    expect_op(BR_OP_FAILED, BR_WIFI_REASON_NOT_FOUND);
    assert(connecting_to("HomeNet") && sSlot.timeout_ms == 200000 && !memcmp(&sSaved, &saved, sizeof(saved)));
    struct br_setup_state st = state();
    assert(st.wifi_state == BR_WIFI_CONNECTING && st.wifi_reason == BR_WIFI_REASON_NOT_FOUND);
    join();
    steps(1100);
    st = state();
    assert(st.wifi_state == BR_WIFI_CONNECTED && st.wifi_reason == BR_WIFI_REASON_NONE);
    expect_op(BR_OP_FAILED, BR_WIFI_REASON_NOT_FOUND); /* The result stays readable. */
    settled();
}

/* Association completes 28 s after the request: DHCP still gets 5 s. */
static void test_ip_grace(void)
{
    apply_saved();
    STEP_UNTIL(sSlot.pending && !sSlot.stop, 1000);
    steps(28000);
    expect_op(BR_OP_RUNNING, BR_WIFI_REASON_NONE);
    sRaw = FHOST_VIF_COMPLETED;
    native_exit(IPRO_WIFI_CONNECT_CONNECTED);
    sAssociated = true;
    steps(4500);
    expect_op(BR_OP_RUNNING, BR_WIFI_REASON_NONE);
    sIpv4 = true;
    step();
    expect_op(BR_OP_SUCCEEDED, BR_WIFI_REASON_NONE);
    settled();
}

/* Associated without an address: NO_IP once the grace is over, then restore. */
static void test_no_ip(void)
{
    apply_saved();
    STEP_UNTIL(sSlot.pending && !sSlot.stop, 1000);
    steps(28000);
    sRaw = FHOST_VIF_COMPLETED;
    native_exit(IPRO_WIFI_CONNECT_CONNECTED);
    sAssociated = true;
    STEP_UNTIL(state().op_state != BR_OP_RUNNING, 5200);
    expect_op(BR_OP_FAILED, BR_WIFI_REASON_NO_IP);
    assert(connecting_to("HomeNet"));
    join();
    settled();
}

/* A new apply while the restore after a failed one still runs: the restore
 * is ended and superseded, the new test starts. */
static void test_apply_during_rollback(void)
{
    apply_saved();
    STEP_UNTIL(sSlot.pending && !sSlot.stop, 1000);
    sRaw = FHOST_VIF_AUTHENTICATING; wifiMgmr.wifi_mgmr_stat_info.status_code = 1;
    step();
    native_exit(IPRO_WIFI_CONNECT_NOT_CONNECTED);
    step();
    expect_op(BR_OP_FAILED, BR_WIFI_REASON_REJECTED);
    assert(connecting_to("HomeNet"));
    wifiMgmr.wifi_mgmr_stat_info.status_code = 0xFFFF;
    const unsigned connects = sConnects, stops = sStops;
    const struct br_wifi_profile office = profile("Office", "new-passphrase");
    apply_ok(&office);
    steps(1300);
    assert(connecting_to("HomeNet") && sStops == stops); /* Waits; no cancel task before 1.5 s */
    STEP_UNTIL(connecting_to("Office"), 2000);
    assert(sConnects == connects + 1 && sStops == stops + 1); /* No restore in between */
    join();
    STEP_UNTIL(state().op_state != BR_OP_RUNNING, 1000);
    expect_op(BR_OP_SUCCEEDED, BR_WIFI_REASON_NONE);
    assert(sSaved.ssid_len == 6 && !memcmp(sSaved.ssid, "Office", 6));
    settled();
}

/* A test worker that never reports (stuck preparation): TIMEOUT 5 s after
 * APPLY_MS; it is ended, then the saved network comes back. */
static void test_connect_overrun(void)
{
    apply_saved();
    STEP_UNTIL(sSlot.pending && !sSlot.stop, 1000);
    const TickType_t submitted = sNow;
    const unsigned connects = sConnects;
    sNativeDeaf = true;
    STEP_UNTIL(state().op_state != BR_OP_RUNNING, 35300);
    assert(sNow - submitted >= 35000);
    expect_op(BR_OP_FAILED, BR_WIFI_REASON_TIMEOUT);
    steps(2000);
    assert(sTask && br_wifi_apply_busy() && sConnects == connects);
    sNativeDeaf = false;
    STEP_UNTIL(sConnects == connects + 1 && connecting_to("Office"), 3000); /* The restore, not the test */
    join();
    settled();
}

/* Commit: storage BUSY is retried; a failed save restores the saved network. */
static void test_commit(void)
{
    sStore = BR_BLE_STATUS_BUSY;
    unsigned stores = sStores;
    apply_saved();
    STEP_UNTIL(sSlot.pending && !sSlot.stop, 1000);
    join();
    STEP_UNTIL(sStores == stores + 3, 1000);
    expect_op(BR_OP_RUNNING, BR_WIFI_REASON_NONE);
    sStore = BR_BLE_STATUS_OK;
    step();
    expect_op(BR_OP_SUCCEEDED, BR_WIFI_REASON_NONE);
    assert(sStores == stores + 4);
    settled();

    const struct br_wifi_profile saved = sSaved, unsaved = profile("Unsaved", "new-passphrase");
    for (unsigned round = 0; round < 2; ++round) {
        sStore = round ? BR_BLE_STATUS_STORAGE_ERROR : BR_BLE_STATUS_BUSY;
        stores = sStores;
        apply_ok(&unsaved);
        STEP_UNTIL(connecting_to("Unsaved"), 1000);
        join();
        STEP_UNTIL(state().op_state != BR_OP_RUNNING, 1000);
        assert(sStores == stores + (round ? 1 : 5));
        expect_op(BR_OP_FAILED, BR_WIFI_REASON_INTERNAL);
        /* Spec 3.4 step 5: not left on the unsaved network. */
        assert(connecting_to("Office") && !memcmp(&sSaved, &saved, sizeof(saved)));
        assert(state().wifi_state == BR_WIFI_CONNECTED); /* Still on "Unsaved" until the restore joins. */
        join();
        settled();
    }
    sStore = BR_BLE_STATUS_OK;
}

/* No saved profile: a failure stops the rejected credentials from retrying. */
static void test_failure_without_profile(void)
{
    sHasSaved = false;
    apply_saved();
    STEP_UNTIL(sSlot.pending && !sSlot.stop, 1000);
    native_exit(IPRO_WIFI_CONNECT_FAILED);
    const unsigned stops = sStops;
    step();
    assert(state().op_state == BR_OP_FAILED && sStops == stops + 1 && sSlot.stop);
    assert(state().wifi_state == BR_WIFI_NOT_CONFIGURED);
    settled();
    assert(wifiMgmr.disable_autoreconnect == 1);
}

/* wifi_state outside an apply (spec 3.2). */
static void test_wifi_state(void)
{
    /* The last failure's reason ends once the station is online again. */
    sHasSaved = true; sAssociated = sIpv4 = true;
    assert(state().wifi_state == BR_WIFI_CONNECTED && state().wifi_reason == BR_WIFI_REASON_NONE);
    steps(1100);
    sAssociated = sIpv4 = false;
    sWpa = FHOST_WPA_STATE_NOT_CONNECTED; wifiMgmr.disable_autoreconnect = 0; sRaw = FHOST_VIF_DISCONNECTED;
    assert(state().wifi_state == BR_WIFI_CONNECTING);      /* The supplicant reconnects by itself. */
    wifiMgmr.disable_autoreconnect = 1;
    assert(state().wifi_state == BR_WIFI_SAVED_IDLE);
    sRaw = FHOST_VIF_SCANNING;
    assert(state().wifi_state == BR_WIFI_CONNECTING);      /* A backstop or DHCP recovery attempt */
    sWpa = FHOST_WPA_STATE_STOPPED;                         /* A worker timeout removed the interface. */
    assert(state().wifi_state == BR_WIFI_SAVED_IDLE);
    sAssociated = true;
    assert(state().wifi_state == BR_WIFI_CONNECTING);      /* Associated, waiting for DHCP */
    sIpv4 = true;
    assert(state().wifi_state == BR_WIFI_CONNECTED);
    sHasSaved = false; sAssociated = false;
    assert(state().wifi_state == BR_WIFI_NOT_CONFIGURED);
    sHasSaved = true; sBoot.phase = BR_WIFI_BOOT_RESTORING;
    assert(state().wifi_state == BR_WIFI_CONNECTING);
    sBoot.phase = BR_WIFI_BOOT_COMPLETE;
}

/* SETUP_STATE names the network in use (connect parameters, SSID only), not
 * when nothing is configured, and never an over-long SSID. */
static void test_wifi_ssid(void)
{
    const bool saved = sHasSaved, associated = sAssociated, ipv4 = sIpv4;
    sHasSaved = true; sAssociated = sIpv4 = true;
    memcpy(wifiMgmr.sta_connect_param.ssid, "IPRO-LAB", 8); wifiMgmr.sta_connect_param.ssid_len = 8;
    struct br_setup_state st = state();
    assert(st.wifi_state == BR_WIFI_CONNECTED && st.ssid_len == 8 && memcmp(st.ssid, "IPRO-LAB", 8) == 0);
    wifiMgmr.sta_connect_param.ssid_len = 33;
    assert(state().ssid_len == 0);
    wifiMgmr.sta_connect_param.ssid_len = 8;
    sHasSaved = false; sAssociated = sIpv4 = false;
    st = state();
    assert(st.wifi_state == BR_WIFI_NOT_CONFIGURED && st.ssid_len == 0);
    memset(&wifiMgmr.sta_connect_param, 0, sizeof(wifiMgmr.sta_connect_param));
    sHasSaved = saved; sAssociated = associated; sIpv4 = ipv4;
}

/* op_seq increments per operation, wraps 255 -> 1, never 0. */
static void test_seq_wrap(void)
{
    sStartError = sStopError = -1; /* Each apply then fails at its first step. */
    for (unsigned i = 0; i < 300; ++i) {
        apply_saved();
        assert(sSeq != 0);
        step();
        expect_op(BR_OP_FAILED, BR_WIFI_REASON_INTERNAL);
    }
    sStartError = sStopError = 0;
    /* No profile: SAVED_IDLE stays FAILED with the last reason until connected. */
    sAssociated = sIpv4 = false; sWpa = FHOST_WPA_STATE_STOPPED;
    assert(state().wifi_state == BR_WIFI_FAILED && state().wifi_reason == BR_WIFI_REASON_INTERNAL);
}

/* WIFI_SCAN: refused while an apply runs; open and enterprise networks of the
 * last scan are refused by WIFI_APPLY; nothing works before the manager. */
static void test_scan_refusals(void)
{
    static const struct { const char *ssid; uint8_t auth; int8_t rssi; } nets[] = {
        {"Cafe", 0, -40}, {"Corp", 5, -50}, {"HomeNet", 3, -60}, {"", 3, -30}};
    memset(&sScan, 0, sizeof(sScan));
    for (unsigned i = 0; i < 4; ++i) {
        ipro_wifi_scan_entry *e = &sScan.entries[sScan.count++];
        e->ssid_length = (uint8_t)strlen(nets[i].ssid); memcpy(e->ssid, nets[i].ssid, e->ssid_length);
        e->auth = nets[i].auth; e->rssi = nets[i].rssi; e->channel = 6; e->bssid[5] = (uint8_t)i;
    }
    uint8_t response[512];
    assert(br_wifi_scan_run(response) > 1 && response[0] == BR_BLE_STATUS_OK && response[1] == 3);
    uint8_t seq = 0;
    struct br_wifi_profile cafe = profile("Cafe", "cafe-passphrase"), corp = profile("Corp", "cafe-passphrase");
    assert(br_wifi_apply_start(&cafe, &seq) == BR_BLE_STATUS_UNSUPPORTED && seq == 0);
    assert(br_wifi_apply_start(&corp, &seq) == BR_BLE_STATUS_UNSUPPORTED);
    assert(!br_wifi_apply_busy());
    apply_saved();
    assert(br_wifi_scan_run(response) == 1 && response[0] == BR_BLE_STATUS_BUSY);
    assert(br_wifi_apply_start(&cafe, &seq) == BR_BLE_STATUS_BUSY);
    STEP_UNTIL(sSlot.pending && !sSlot.stop, 1000);
    join();
    STEP_UNTIL(state().op_state != BR_OP_RUNNING, 1000);
    settled();
    sBoot.manager_ready = false;
    assert(br_wifi_scan_run(response) == 1 && response[0] == BR_BLE_STATUS_NOT_READY);
    assert(br_wifi_apply_start(&cafe, &seq) == BR_BLE_STATUS_BUSY);
    sBoot.manager_ready = true;
}


/* The saved network is never given up. A connect worker that timed out (the
 * AP gone for over 200 s, at boot or later) removes the WPA interface and the
 * manager stops retrying: two 15 s checks later the BR connects to the saved
 * network for 200 s, again after each timeout, and stops once it is back.
 * While the supplicant or a boot restore still owns the station, without a
 * saved profile and with a factory reset committed, it does nothing. */
static void test_supervisor(void)
{
    settled();
    sSaved = profile("HomeNet", "old-passphrase"); sHasSaved = true;
    sBoot = (struct br_wifi_boot_status){.phase = BR_WIFI_BOOT_COMPLETE, .manager_ready = true, .profile_present = true,
                                         .result_valid = true, .result = IPRO_WIFI_CONNECT_CONNECTED};
    sAssociated = sIpv4 = true; sRaw = FHOST_VIF_COMPLETED; sWpa = FHOST_WPA_STATE_CONNECTED;
    wifiMgmr.disable_autoreconnect = 0;
    const unsigned connects = sConnects;
    steps(60000);
    assert(sConnects == connects);
    /* The AP is gone; the supplicant rescans by itself. */
    sAssociated = sIpv4 = false; sRaw = FHOST_VIF_SCANNING; sWpa = FHOST_WPA_STATE_NOT_CONNECTED;
    steps(120000);
    assert(sConnects == connects && state().wifi_state == BR_WIFI_CONNECTING);
    /* The backstop's worker timed out: no interface, no retry. */
    sWpa = FHOST_WPA_STATE_STOPPED; sRaw = FHOST_VIF_DISCONNECTED;
    assert(state().wifi_state == BR_WIFI_SAVED_IDLE);
    const TickType_t lost = sNow;
    STEP_UNTIL(connecting_to("HomeNet"), 31000);
    assert(sNow - lost >= 15000 && sConnects == connects + 1 && sSlot.timeout_ms == 200000);
    assert(state().wifi_state == BR_WIFI_CONNECTING && br_wifi_apply_busy());
    /* 200 s without the AP: that worker times out too. */
    steps(200000);
    sWpa = FHOST_WPA_STATE_STOPPED; sRaw = FHOST_VIF_DISCONNECTED; native_exit(IPRO_WIFI_CONNECT_NOT_CONNECTED);
    STEP_UNTIL(connecting_to("HomeNet"), 46000);
    assert(sConnects == connects + 2);
    /* The AP is back. */
    join();
    STEP_UNTIL(!br_wifi_apply_busy(), 2000);
    steps(120000);
    assert(sConnects == connects + 2 && state().wifi_state == BR_WIFI_CONNECTED);
    settled();

    /* A boot restore still running (its worker preparing: no interface yet). */
    sAssociated = sIpv4 = false; sRaw = FHOST_VIF_DISCONNECTED; sWpa = FHOST_WPA_STATE_STOPPED;
    sBoot.phase = BR_WIFI_BOOT_RESTORING;
    steps(60000);
    assert(sConnects == connects + 2);
    sBoot.phase = BR_WIFI_BOOT_COMPLETE;
    /* A factory reset committed, or its erase failed: the profile is to go. */
    sResetPending = true;
    steps(60000);
    assert(sConnects == connects + 2);
    sResetPending = false;
    sResetIncomplete = true;
    steps(60000);
    assert(sConnects == connects + 2);
    sResetIncomplete = false;
    /* A connect worker that gave up in preparation: the interface is there,
     * reconnection is on, but the network it disabled stays INACTIVE. */
    sWpa = FHOST_WPA_STATE_NOT_CONNECTED; sRaw = FHOST_VIF_INACTIVE; wifiMgmr.disable_autoreconnect = 0;
    STEP_UNTIL(connecting_to("HomeNet"), 31000);
    assert(sConnects == connects + 3 && state().wifi_state == BR_WIFI_CONNECTING);
    join();
    settled();
    /* Between the supplicant's own rescans: it is reconnecting. */
    sAssociated = sIpv4 = false; sRaw = FHOST_VIF_DISCONNECTED; sWpa = FHOST_WPA_STATE_NOT_CONNECTED;
    steps(60000);
    assert(sConnects == connects + 3 && state().wifi_state == BR_WIFI_CONNECTING);
    sWpa = FHOST_WPA_STATE_STOPPED;
    /* No saved profile: nothing to go back to. */
    sHasSaved = false;
    steps(60000);
    assert(sConnects == connects + 3 && !sSlot.pending);
    sHasSaved = true;
    STEP_UNTIL(connecting_to("HomeNet"), 31000);
    join();
    settled();
}

int main(void)
{
    test_boot_restore_cancelled();
    test_backstop_cancelled();
    test_stop_bounded();
    test_failure_restores();
    test_ip_grace();
    test_no_ip();
    test_apply_during_rollback();
    test_connect_overrun();
    test_commit();
    test_failure_without_profile();
    test_wifi_state();
    test_wifi_ssid();
    test_seq_wrap();
    test_scan_refusals();
    test_supervisor();
    puts("BR WIFI_APPLY: boot restore and reconnect backstop cancelled, bounded stop, rollback to the saved "
         "network or stop, IPv4 grace, NO_IP, apply during a rollback, connect overrun, commit retry and "
         "failure, wifi_state, SSID, op_seq wrap, scan refusals and the saved-network supervisor PASS");
    return 0;
}
