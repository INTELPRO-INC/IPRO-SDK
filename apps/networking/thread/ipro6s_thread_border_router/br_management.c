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
#include "br_management.h"
#include "br_ble_protocol.h"
#include "br_ble_management.h"
#include "br_wifi_profile.h"
#include "br_wifi_storage.h"
#include "br_wifi_apply.h"
#include "br_factory_reset.h"
#include "br_factory_record.h"
#include "br_onboarding_codec.h"
#include "br_rcp_recovery.h"
#include "br_build_info.h"
#include "wifi_backhaul.h"
#ifdef CONFIG_THREAD_BR_LAN_MANAGEMENT
#include "br_lan_management.h"
#endif
#include "FreeRTOS.h"
#include "task.h"
#include "semphr.h"
#include "ipro_log.h"
#include <ipro_matter_wifi.h>
#include <ipro_matter_br_thread.h>
#include <openthread/thread.h>
#include <openthread/link.h>
#include <openthread/dataset_ftd.h>
#include <openthread/ip6.h>
#include "openthread_port.h"
#include <string.h>
static SemaphoreHandle_t sLock;
/* sWifiSaved: a profile was stored this boot. sWifiRebootPending: the stored
 * profile only takes effect after a reboot (WIFI_CONFIGURE); a committed
 * WIFI_APPLY is already live and clears it. */
static bool sStorageUncertain, sWifiSaved, sWifiRebootPending;
/* Last Thread sample, kept when the OT mutex stays busy. */
static uint8_t sThreadState = BR_THREAD_UNAVAILABLE, sThreadChannel;
static bool sThreadSampled;
int br_management_init(void) { sLock = xSemaphoreCreateMutex(); return sLock ? 0 : -1; }
static uint8_t ensure_thread(const uint8_t *input, size_t size)
{
#ifdef CONFIG_MATTER_ENABLE
    (void)input; (void)size;
    return BR_BLE_STATUS_BUSY; /* The local Matter server owns its network transaction. */
#else
    /* Before the OT mutex: the Wi-Fi bridge must not be entered holding it. */
    const uint8_t wifi_channel = size ? 0 : br_wifi_apply_channel();
    otInstance *instance = otrGetInstanceIfReady();
    /* Spec 3.5: the create reports OpenThread or its RCP not running; a dataset
     * write keeps its revision 1 BUSY. */
    if (!instance) return size ? BR_BLE_STATUS_BUSY : BR_BLE_STATUS_NOT_READY;
    if (!otrTryLock()) return BR_BLE_STATUS_BUSY;
    otError error = OT_ERROR_NONE;
    otOperationalDataset dataset = {0};
    otOperationalDatasetTlvs tlvs = {0};
    bool commissioned = otDatasetIsCommissioned(instance);
    if (size && commissioned) error = OT_ERROR_ALREADY;
    else if (!commissioned) {
        error = otDatasetGetPendingTlvs(instance, &tlvs);
        if (error == OT_ERROR_NOT_FOUND) {
            if (!size) {
                error = otDatasetCreateNewNetwork(instance, &dataset);
                /* Spec 3.5: a fixed preference clear of the Wi-Fi channel, not the
                 * random pick. No energy scan: through the Spinel RCP it is neither
                 * cheap nor possible while Thread is down, and this stays synchronous. */
                const uint8_t channel = br_thread_channel(wifi_channel, dataset.mChannelMask);
                if (error == OT_ERROR_NONE && channel) dataset.mChannel = channel;
                if (error == OT_ERROR_NONE)
                    IPRO_LOGI("BR-MGMT", "New Thread network on channel %u (Wi-Fi channel %u)", dataset.mChannel, wifi_channel);
            } else if (size <= sizeof(tlvs.mTlvs)) {
                tlvs.mLength = size; memcpy(tlvs.mTlvs, input, size);
                error = otDatasetParseTlvs(&tlvs, &dataset);
                if (error == OT_ERROR_NONE && (!dataset.mComponents.mIsActiveTimestampPresent ||
                    !dataset.mComponents.mIsChannelPresent || !dataset.mComponents.mIsExtendedPanIdPresent ||
                    !dataset.mComponents.mIsNetworkKeyPresent || !dataset.mComponents.mIsNetworkNamePresent ||
                    !dataset.mComponents.mIsMeshLocalPrefixPresent || !dataset.mComponents.mIsPanIdPresent ||
                    !dataset.mComponents.mIsSecurityPolicyPresent || dataset.mChannel < 11 || dataset.mChannel > 26))
                    error = OT_ERROR_INVALID_ARGS;
            } else error = OT_ERROR_INVALID_ARGS;
            if (error == OT_ERROR_NONE) error = otDatasetSetActive(instance, &dataset);
        } else if (error == OT_ERROR_NONE) error = OT_ERROR_BUSY;
    }
    if (error == OT_ERROR_NONE && !otIp6IsEnabled(instance))
        error = otIp6SetEnabled(instance, true);
    /* MLE Start() detaches even an enabled node. Preserve an existing attachment
     * (or an in-progress attachment) when this idempotent operation is repeated. */
    if (error == OT_ERROR_NONE && otThreadGetDeviceRole(instance) == OT_DEVICE_ROLE_DISABLED)
        error = otThreadSetEnabled(instance, true);
    br_wifi_profile_wipe(&dataset, sizeof(dataset)); br_wifi_profile_wipe(&tlvs, sizeof(tlvs));
    otrUnlock();
    return error == OT_ERROR_NONE ? BR_BLE_STATUS_OK : error == OT_ERROR_BUSY ? BR_BLE_STATUS_BUSY :
           otrIsStopped() && !size ? BR_BLE_STATUS_NOT_READY : BR_BLE_STATUS_INVALID;
#endif
}

/* Checked write plus read-back; a failure marks storage uncertain. */
static uint8_t store_profile(const struct br_wifi_profile *profile, bool live)
{
    struct br_wifi_profile verified = {0};
    bool present = false;
    int result = br_wifi_storage_save(profile, sizeof(*profile));
    uint8_t status = BR_BLE_STATUS_OK;
    if (result == -1) status = BR_BLE_STATUS_BUSY;
    else if (result || br_wifi_storage_load(&verified, &present) || !present || memcmp(profile, &verified, sizeof(*profile))) {
        sStorageUncertain = true; status = BR_BLE_STATUS_STORAGE_ERROR;
    } else { sWifiSaved = true; sWifiRebootPending = !live; }
    br_wifi_profile_wipe(&verified, sizeof(verified));
    return status;
}

/* Reads of the Thread state try the OT mutex this many times, 10 ms apart. */
#define THREAD_LOCK_TRIES 6

/* The OT task holds its mutex only briefly: up to `tries` attempts 10 ms apart. */
static bool lock_thread(unsigned tries)
{
    bool locked = otrTryLock();
    for (unsigned i = 1; !locked && i < tries; ++i) { vTaskDelay(pdMS_TO_TICKS(10)); locked = otrTryLock(); }
    return locked;
}

/* One sample of the running instance; false while the OT mutex is busy after
 * `tries` attempts. */
static bool sample_thread(otInstance *instance, unsigned tries, uint8_t *state, uint8_t *channel)
{
    if (!lock_thread(tries)) return false;
    const otDeviceRole role = otThreadGetDeviceRole(instance);
    const bool commissioned = otDatasetIsCommissioned(instance);
    *channel = commissioned ? otLinkGetChannel(instance) : 0;
    otrUnlock();
    *state = !commissioned ? BR_THREAD_NOT_CONFIGURED : role == OT_DEVICE_ROLE_DISABLED ? BR_THREAD_DISABLED :
             role == OT_DEVICE_ROLE_DETACHED ? BR_THREAD_DETACHED : role == OT_DEVICE_ROLE_CHILD ? BR_THREAD_CHILD :
             role == OT_DEVICE_ROLE_ROUTER ? BR_THREAD_ROUTER : BR_THREAD_LEADER;
    return true;
}

static void read_thread(void)
{
    otInstance *instance = otrGetInstanceIfReady();
    if (!instance) { sThreadState = BR_THREAD_UNAVAILABLE; sThreadChannel = 0; sThreadSampled = false; return; }
    /* The OT task holds its mutex only briefly. Without any sample yet, report
     * the running instance as attaching rather than as not running. */
    if (sample_thread(instance, THREAD_LOCK_TRIES, &sThreadState, &sThreadChannel)) sThreadSampled = true;
    else if (!sThreadSampled) { sThreadState = BR_THREAD_DETACHED; sThreadChannel = 0; }
}

/* STATUS bytes 6-7: the raw otDeviceRole and whether a dataset is active,
 * kept when the OT mutex stays busy. One missed try-lock used to answer 0/0
 * (the transports zero the reply buffer), which the app shows as "Thread not
 * enabled" while the BR is the leader; it happened most while a phone browsed
 * _meshcop._udp and the OT task was answering mDNS. */
static uint8_t sStatusRole, sStatusCommissioned;
static bool sStatusSampled;
static void status_thread(uint8_t *role, uint8_t *commissioned)
{
    otInstance *instance = otrGetInstanceIfReady();
    if (!instance) {
        sStatusSampled = false;
        sStatusRole = OT_DEVICE_ROLE_DISABLED;
        sStatusCommissioned = 0;
    } else if (lock_thread(THREAD_LOCK_TRIES)) {
        sStatusRole = (uint8_t)otThreadGetDeviceRole(instance);
        sStatusCommissioned = otDatasetIsCommissioned(instance);
        otrUnlock();
        sStatusSampled = true;
    } else if (!sStatusSampled) {
        /* Running but never sampled: attaching, as SETUP_STATE reports it. */
        sStatusRole = OT_DEVICE_ROLE_DETACHED;
        sStatusCommissioned = 1;
    }
    *role = sStatusRole;
    *commissioned = sStatusCommissioned;
}

static uint8_t rcp_state(void)
{
    if (otrIsStopped()) return br_rcp_recovery_incompatible() ? BR_RCP_INCOMPATIBLE :
                               br_rcp_recovery_reboot_pending(NULL) ? BR_RCP_RECOVERING : BR_RCP_NOT_RESPONDING;
    return otrGetInstanceIfReady() ? BR_RCP_OK : BR_RCP_UNKNOWN;
}

static void fill_setup_state(struct br_setup_state *state_out, bool reset_incomplete,
                             uint8_t thread_state, uint8_t thread_channel)
{
    struct br_setup_state state = {0};
    struct br_wifi_boot_status boot = {0};
    bool window = false, bonded = false;
    uint32_t reboot_s = 0;
    br_wifi_boot_status_get(&boot);
    br_ble_management_pairing(&window, &bonded);
    const bool reboot = br_rcp_recovery_reboot_pending(&reboot_s) && reboot_s <= 5;
    state.flags = (window ? BR_SETUP_PAIRING : 0) | (bonded ? BR_SETUP_BONDED : 0) |
                  (sStorageUncertain || reset_incomplete ? BR_SETUP_STORAGE_UNCERTAIN : 0) |
                  (br_factory_reset_pending() ? BR_SETUP_RESET_PENDING | BR_SETUP_REBOOT_PENDING : 0) |
                  (reboot ? BR_SETUP_REBOOT_PENDING : 0);
    br_wifi_apply_state(&state, sWifiSaved || boot.profile_present);
    state.thread_state = thread_state; state.thread_channel = thread_channel;
    state.rcp_state = rcp_state();
#ifdef CONFIG_THREAD_BR_LAN_MANAGEMENT
    state.lan_state = br_lan_ready();
#endif
    state.uptime_s = xTaskGetTickCount() / configTICK_RATE_HZ;
    *state_out = state;
}

static size_t setup_state(uint8_t *out, bool reset_incomplete)
{
    struct br_setup_state state;
    read_thread();
    fill_setup_state(&state, reset_incomplete, sThreadState, sThreadChannel);
    return br_setup_state_encode(&state, out, BR_SETUP_STATE_MAX);
}

#ifdef CONFIG_THREAD_BR_PANEL
/* Status panel: the SETUP_STATE snapshot the app reads, built WITHOUT the
 * management mutex. Commands take that mutex with no wait and answer BUSY
 * when it is held, so a panel holding it once a second made the app report
 * "BR busy". The sources are flags and per-module snapshots; a value torn by
 * a concurrent command only shows for one second. The Thread role gets one
 * OT try-lock per call and keeps the panel's own last sample on a miss. */
bool br_management_status(struct br_setup_state *state)
{
    static uint8_t thread = BR_THREAD_UNAVAILABLE, channel;
    otInstance *instance = otrGetInstanceIfReady();

    if (!state || !sLock) return false;
    if (!instance) { thread = BR_THREAD_UNAVAILABLE; channel = 0; }
    else if (!sample_thread(instance, 1, &thread, &channel) && thread == BR_THREAD_UNAVAILABLE) thread = BR_THREAD_DETACHED;
    fill_setup_state(state, br_factory_reset_incomplete(), thread, channel);
    return true;
}
#endif

static size_t get_info(uint8_t *out)
{
    uint32_t capabilities = BR_CAP_SETUP_STATE;
#ifndef CONFIG_MATTER_ENABLE
    capabilities |= BR_CAP_WIFI_SCAN | BR_CAP_WIFI_APPLY | BR_CAP_THREAD_CHANNEL_SELECT;
#endif
#ifdef CONFIG_THREAD_BR_LAN_MANAGEMENT
    capabilities |= BR_CAP_LAN_UNSUPPORTED_REPLY;
#endif
    const uint16_t setup_id = br_factory_setup_id();
    if (setup_id) capabilities |= BR_CAP_FACTORY_PAIRING;
    return br_info_encode(capabilities, setup_id, BR_FW_VERSION, BR_BUILD_PROFILE, out, BR_BLE_MAX_PAYLOAD - 1);
}

void br_management_process(void)
{
#ifndef CONFIG_MATTER_ENABLE
    /* An idle apply never takes the mutex, so LAN commands do not see BUSY for it. */
    if (!br_wifi_apply_pending() || !sLock || xSemaphoreTake(sLock, 0) != pdTRUE) return;
    const struct br_wifi_profile *tested = br_wifi_apply_process();
    if (tested) br_wifi_apply_committed((br_factory_reset_pending() || br_factory_reset_incomplete() ||
                                         sStorageUncertain) ? BR_BLE_STATUS_STORAGE_ERROR : store_profile(tested, true));
    xSemaphoreGive(sLock);
#endif
}

/* BLE worker only, without the management mutex (no BUSY for LAN commands). */
uint8_t br_management_network_flags(void)
{
    static uint8_t thread; /* Last sample while the OT mutex is busy. */
    ipro_wifi_connectivity_snapshot wifi;
    const bool online = ipro_wifi_connectivity_read(&wifi) == 0 && wifi.associated && wifi.ipv4_assigned;
    otInstance *instance = otrGetInstanceIfReady();
    if (!instance) thread = 0;
    else if (otrTryLock()) {
        const otDeviceRole role = otThreadGetDeviceRole(instance);
        otrUnlock();
        thread = role == OT_DEVICE_ROLE_CHILD || role == OT_DEVICE_ROLE_ROUTER || role == OT_DEVICE_ROLE_LEADER ? BR_ADV_THREAD : 0;
    }
    return (online ? BR_ADV_WIFI : 0) | thread;
}

size_t br_management_execute(uint8_t opcode, const uint8_t *input, size_t size, uint8_t *response, bool *reboot)
{
    *reboot = false;
    if (!sLock || xSemaphoreTake(sLock, 0) != pdTRUE) { response[0] = BR_BLE_STATUS_BUSY; return 1; }
    response[0] = BR_BLE_STATUS_OK;
    size_t length = 1;
    *reboot = false;
    /* A committed factory reset is terminal: refuse everything until the reboot,
     * except the two read-only snapshots, which report that reboot. */
    if (br_factory_reset_pending() && opcode != BR_BLE_GET_INFO && opcode != BR_BLE_SETUP_STATE) {
        response[0] = BR_BLE_STATUS_BUSY; xSemaphoreGive(sLock); return length;
    }
    /* A failed boot erase is retried on the next boot and would discard new
     * settings: report storage as uncertain and refuse writes. REBOOT and
     * FACTORY_RESET stay available to retry it. */
    const bool reset_incomplete = br_factory_reset_incomplete();
    switch (opcode) {
    case BR_BLE_STATUS: {
        if (size) { response[0] = BR_BLE_STATUS_INVALID; break; }
        ipro_wifi_connectivity_snapshot wifi = {0};
        response[1] = ipro_wifi_connectivity_read(&wifi) == 0;
        response[2] = wifi.associated; response[3] = wifi.ipv4_assigned;
        response[4] = wifi.ipv6_assigned; response[5] = sWifiRebootPending;
        status_thread(&response[6], &response[7]);
        response[8] = sStorageUncertain || reset_incomplete; length = 9;
        break;
    }
#ifndef CONFIG_MATTER_ENABLE
    case BR_BLE_WIFI_SCAN:
        if (size) response[0] = BR_BLE_STATUS_INVALID;
        else length = br_wifi_scan_run(response);
        break;
#endif
    case BR_BLE_WIFI_CONFIGURE:
    case BR_BLE_WIFI_APPLY: {
        struct br_wifi_profile profile = {0};
#ifdef CONFIG_MATTER_ENABLE
        if (opcode == BR_BLE_WIFI_APPLY) { response[0] = BR_BLE_STATUS_UNSUPPORTED; break; }
#endif
        if (size != sizeof(profile)) { response[0] = BR_BLE_STATUS_INVALID; break; }
        memcpy(&profile, input, sizeof(profile));
        if (!br_wifi_profile_valid(&profile, sizeof(profile))) response[0] = BR_BLE_STATUS_INVALID;
        else if (sStorageUncertain || reset_incomplete) response[0] = BR_BLE_STATUS_STORAGE_ERROR;
#ifndef CONFIG_MATTER_ENABLE
        else if (opcode == BR_BLE_WIFI_APPLY) {
            response[0] = br_wifi_apply_start(&profile, &response[1]);
            if (response[0] == BR_BLE_STATUS_OK) length = 2;
        }
#endif
        else if ((response[0] = store_profile(&profile, false)) == BR_BLE_STATUS_OK) { response[1] = 1; length = 2; }
        br_wifi_profile_wipe(&profile, sizeof(profile));
        break;
    }
    case BR_BLE_THREAD_DATASET_READ: {
        otOperationalDatasetTlvs dataset = {0};
        otError error = size ? OT_ERROR_INVALID_ARGS : ipro_matter_br_thread_dataset_read(false, &dataset);
        if (error == OT_ERROR_NONE) { memcpy(response + 1, dataset.mTlvs, dataset.mLength); length += dataset.mLength; }
        else response[0] = error == OT_ERROR_BUSY ? BR_BLE_STATUS_BUSY : BR_BLE_STATUS_NOT_READY;
        br_wifi_profile_wipe(&dataset, sizeof(dataset));
        break;
    }
    case BR_BLE_THREAD_DATASET_WRITE:
        response[0] = reset_incomplete ? BR_BLE_STATUS_STORAGE_ERROR : ensure_thread(input, size);
        break;
    case BR_BLE_REBOOT:
        if (size) response[0] = BR_BLE_STATUS_INVALID;
        else *reboot = true;
        break;
    case BR_BLE_FACTORY_RESET:
#ifdef CONFIG_MATTER_ENABLE
        response[0] = BR_BLE_STATUS_UNSUPPORTED; /* The Matter BR owns its reset flow. */
#else
        /* Also the way out of sStorageUncertain, so that state does not block it. */
        if (size) response[0] = BR_BLE_STATUS_INVALID;
        else if (br_factory_reset_request() != 0) response[0] = BR_BLE_STATUS_STORAGE_ERROR;
        else *reboot = true;
#endif
        break;
    case BR_BLE_GET_INFO:
        if (size) response[0] = BR_BLE_STATUS_INVALID;
        else length += get_info(response + 1);
        break;
    case BR_BLE_SETUP_STATE:
        if (size) response[0] = BR_BLE_STATUS_INVALID;
        else length += setup_state(response + 1, reset_incomplete);
        break;
    case BR_BLE_REKEY_OPEN: /* LAN only: the BLE transport answers it UNSUPPORTED before this. */
        if (size) response[0] = BR_BLE_STATUS_INVALID;
        else if (!br_ble_management_rekey_open()) response[0] = BR_BLE_STATUS_NOT_READY;
        break;
    default: response[0] = BR_BLE_STATUS_UNSUPPORTED; break;
    }
    xSemaphoreGive(sLock);
    return length;
}
