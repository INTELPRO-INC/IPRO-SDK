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
#include "br_ble_management.h"
#include "br_ble_protocol.h"
#include "br_wifi_profile.h"
#include "br_wifi_storage.h"
#include "br_factory_record.h"
#include "br_onboarding_codec.h"
#include "br_bond_epoch.h"
#include "wifi_backhaul.h"
#include "FreeRTOS.h"
#include "task.h"
#include "queue.h"
#include "ipro_log.h"
#include "btdm_sdk.h"
#include "hci_driver_ipro_ble_ctlr.h"
#include "ipro_ble_ctlr_hcitl.h"
#include <zephyr/bluetooth/bluetooth.h>
#include <zephyr/bluetooth/conn.h>
#include <zephyr/bluetooth/gatt.h>
#include <zephyr/bluetooth/hci_types.h>
#include <zephyr/settings/settings.h>
#include <ipro_matter_wifi.h>
#include <ipro_matter_br_thread.h>
#include <openthread/thread.h>
#include <openthread/dataset_ftd.h>
#include <openthread/ip6.h>
#include "openthread_port.h"
#include <errno.h>
#include <stdio.h>
#include <string.h>
#ifdef CONFIG_SHELL
#include "shell.h"
#endif

#define TAG "BR-BLE"
#define SERVICE_UUID BT_UUID_128_ENCODE(0x8b07e100, 0x9de3, 0x4a53, 0x90a5, 0xf14e2c794601)
#define REQUEST_UUID BT_UUID_128_ENCODE(0x8b07e101, 0x9de3, 0x4a53, 0x90a5, 0xf14e2c794601)
#define RESPONSE_UUID BT_UUID_128_ENCODE(0x8b07e102, 0x9de3, 0x4a53, 0x90a5, 0xf14e2c794601)
/* Raw builds skip Kconfig defaults; keep them here (spec 2.2). */
#ifndef CONFIG_THREAD_BR_BLE_PAIR_ATTEMPTS
#define CONFIG_THREAD_BR_BLE_PAIR_ATTEMPTS 5
#endif
#ifndef CONFIG_THREAD_BR_BLE_AUTO_WINDOW_S
#define CONFIG_THREAD_BR_BLE_AUTO_WINDOW_S 600
#endif
#ifndef CONFIG_THREAD_BR_BLE_TAKEOVER_WINDOW_S
#define CONFIG_THREAD_BR_BLE_TAKEOVER_WINDOW_S 0
#endif
#ifndef CONFIG_THREAD_BR_BLE_REKEY_WINDOW_S
#define CONFIG_THREAD_BR_BLE_REKEY_WINDOW_S 300
#endif
#ifndef CONFIG_THREAD_BR_BLE_REKEY_LAN_WINDOW_S
#define CONFIG_THREAD_BR_BLE_REKEY_LAN_WINDOW_S 120
#endif
#define CONSOLE_WINDOW_MS 180000u
/* Spec 2.3: the Host starts at most this long after the Wi-Fi boot phase began. */
#define HOST_START_CAP_MS 30000u
/* Spec 2.1: advertised flags are re-sampled at least this often. */
#define ADV_REFRESH_MS 10000u
/* LAN REKEY_OPEN: the app scans right after the reply, so it waits (bounded)
 * until the Host took advertising data that carries the window. */
#define REKEY_ADVERTISED_WAIT_MS 1000u
#define LEGACY_NAME "IPRO6S Thread BR"
#define LEGACY_NAME_LENGTH 15 /* The historical 15 advertised bytes; apps match them. */

#include "br_management.h"
#include "br_factory_reset.h"
#ifdef CONFIG_THREAD_BR_LAN_MANAGEMENT
#include "br_lan_management.h"
#endif
struct queued_frame {
    struct bt_conn *connection;
    uint32_t epoch;
    uint16_t length;
    uint8_t bytes[BR_BLE_MAX_FRAME];
};
static QueueHandle_t sQueue;
static struct bt_conn *sConnection;
static uint32_t sEpoch;
static bool sReady, sBonded, sRestartAdvertising;
/* enum br_pairing_window; BR_WINDOW_NONE when closed. */
static uint8_t sWindow;
/* A bond was stored, overwritten or lost: the worker moves the bond epoch on
 * (no flash writes in Host callbacks). sBondCheck: the Host loaded its bonds;
 * the worker compares them with the epoch record (a bond the Host dropped at
 * load, a bump lost to a reboot). Advertising waits for both. */
static bool sBondChanged, sBondCheck;
static TickType_t sPairDeadline;
static unsigned sAttempts, sPasskey;
static bool sDisplayPasskey;
/* Set before the Host starts, then read-only: a factory record is in use. */
static bool sFactory;
static char sAdvName[BR_ADV_NAME_SIZE];
static uint8_t sAdvData[BR_ADV_MANUFACTURER_SIZE]; /* Last data the Host accepted. */
/* rekey_open asks for advertising data computed after its window opened
 * (sAdvWanted); sAdvTaken is the request the data the Host holds saw. */
static uint32_t sAdvWanted, sAdvTaken;
static TickType_t sAdvRefresh;
/* Worker-owned protocol/operation state. */
static struct br_ble_message sMessage;
static uint32_t sMessageEpoch;
static uint16_t sLastId;
static TickType_t sFragmentDeadline;
static TickType_t sAdvertiseRetry;

/* owner: the peer's identity address is the stored bond's (re-key windows). */
static bool pairing_open(bool owner)
{
    bool open;
    taskENTER_CRITICAL();
#ifdef CONFIG_THREAD_BR_BLE_DEMO_PAIRING
    /* No console at a demo: always pairable; a new bond replaces the old one. */
    (void)owner;
    open = sReady;
#else
    /* A takeover window also admits a new phone while bonded; the new bond
     * then overwrites the old one (BT_MAX_PAIRED=1, BT_KEYS_OVERWRITE_OLDEST).
     * A re-key window admits only the bonded phone, whose new keys replace its
     * own in the same slot. */
    open = br_pairing_admits((enum br_pairing_window)sWindow, sBonded, owner, sAttempts,
                             CONFIG_THREAD_BR_BLE_PAIR_ATTEMPTS, (int32_t)(sPairDeadline - xTaskGetTickCount()));
#endif
    taskEXIT_CRITICAL();
    return open;
}

/* Caller holds the critical section. */
static void open_window(uint32_t ms, enum br_pairing_window kind)
{
    sAttempts = 0; sWindow = (uint8_t)kind;
    sPairDeadline = xTaskGetTickCount() + pdMS_TO_TICKS(ms);
    sAdvRefresh = xTaskGetTickCount();
}

#ifndef CONFIG_THREAD_BR_BLE_DEMO_PAIRING
static const char *window_name(enum br_pairing_window kind)
{
    return kind == BR_WINDOW_TAKEOVER ? "takeover" : kind == BR_WINDOW_REKEY ? "re-key" : "pairing";
}
#endif

void br_ble_management_pairing(bool *window, bool *bonded)
{
    *window = pairing_open(true);
    taskENTER_CRITICAL(); *bonded = sBonded; taskEXIT_CRITICAL();
}

#ifdef CONFIG_THREAD_BR_PANEL
uint32_t br_ble_management_window_left_s(void)
{
    taskENTER_CRITICAL();
    const int32_t left = sWindow != BR_WINDOW_NONE ? (int32_t)(sPairDeadline - xTaskGetTickCount()) : 0;
    taskEXIT_CRITICAL();
    return left > 0 ? (uint32_t)left / configTICK_RATE_HZ : 0u;
}
#endif

static bool current(struct bt_conn *conn, uint32_t epoch)
{
    bool valid;
    taskENTER_CRITICAL();
    valid = conn == sConnection && epoch == sEpoch;
    taskEXIT_CRITICAL();
    return valid && bt_conn_get_security(conn) >= BT_SECURITY_L4;
}

struct bond_query { const bt_addr_le_t *peer; bool found; };
static void bonded_peer(const struct bt_bond_info *info, void *context)
{
    struct bond_query *query = context;
    if (!query->peer || bt_addr_le_eq(query->peer, &info->addr)) query->found = true;
}

/* peer NULL: any bond. A peer's RPA was resolved through the stored IRK at
 * connection, so bt_conn_get_dst() is the identity the bond was stored under. */
static bool bond_stored(const bt_addr_le_t *peer)
{
    struct bond_query query = {.peer = peer};
    bt_foreach_bond(BT_ID_DEFAULT, bonded_peer, &query);
    return query.found;
}

static void connected(struct bt_conn *conn, uint8_t error)
{
    IPRO_LOGI(TAG, "Connected error=%u", error);
    if (error) return;
    /* Only one bond is allowed; unknown peers are rejected outside local setup
     * (a re-key window admits only the bonded identity). */
    const bool known = bond_stored(bt_conn_get_dst(conn));
    taskENTER_CRITICAL();
    bool occupied = sConnection != NULL;
    taskEXIT_CRITICAL();
    if (occupied || (!known && !pairing_open(false))) {
        bt_conn_disconnect(conn, BT_HCI_ERR_PAIRING_NOT_ALLOWED);
        return;
    }
    taskENTER_CRITICAL();
    sConnection = bt_conn_ref(conn);
    ++sEpoch;
    taskEXIT_CRITICAL();
    if (bt_conn_set_security(conn, BT_SECURITY_L4) != 0)
        bt_conn_disconnect(conn, BT_HCI_ERR_AUTH_FAIL);
}

static void disconnected(struct bt_conn *conn, uint8_t reason)
{
    IPRO_LOGI(TAG, "Disconnected reason=0x%02x", reason);
    struct bt_conn *old = NULL;
    taskENTER_CRITICAL();
    if (conn == sConnection) {
        old = sConnection;
        sConnection = NULL;
        ++sEpoch;
        sDisplayPasskey = false;
        sPasskey = 0;
    }
    sRestartAdvertising = true;
    taskEXIT_CRITICAL();
    if (old) bt_conn_unref(old);
}

static void security_changed(struct bt_conn *conn, bt_security_t level, enum bt_security_err error)
{
    IPRO_LOGI(TAG, "Security level=%u error=%u", (unsigned)level, (unsigned)error);
    if (error || level < BT_SECURITY_L4) bt_conn_disconnect(conn, BT_HCI_ERR_AUTH_FAIL);
}
static struct bt_conn_cb sConnectionCallbacks = {
    .connected = connected, .disconnected = disconnected, .security_changed = security_changed,
};

static enum bt_security_err pairing_accept(struct bt_conn *conn, const struct bt_conn_pairing_feat *features)
{
    /* Bonding (auth_req bit 0) with Secure Connections (bit 3) and 16-byte
     * keys only: a non-bonding re-key would replace the stored keys in RAM only. */
    if (!features || !(features->auth_req & 0x01) || !(features->auth_req & 0x08) ||
        features->max_enc_key_size != 16 || !pairing_open(bond_stored(bt_conn_get_dst(conn))))
        return BT_SECURITY_ERR_PAIR_NOT_ALLOWED;
    taskENTER_CRITICAL();
    ++sAttempts;
    taskEXIT_CRITICAL();
    return BT_SECURITY_ERR_SUCCESS;
}
static void display_passkey(struct bt_conn *conn, unsigned passkey)
{
    (void)conn;
    if (sFactory) return; /* The label carries the factory passkey: never print it. */
    taskENTER_CRITICAL();
    sPasskey = passkey;
    sDisplayPasskey = true;
    taskEXIT_CRITICAL();
}
static void auth_cancel(struct bt_conn *conn)
{
    (void)conn;
    taskENTER_CRITICAL();
    sPasskey = 0; sDisplayPasskey = false;
    taskEXIT_CRITICAL();
}
#ifdef CONFIG_THREAD_BR_BLE_DEMO_PAIRING
/* Demo only: the presenter is told the passkey instead of reading the console. */
static uint32_t demo_passkey(struct bt_conn *conn)
{
    (void)conn;
    return CONFIG_THREAD_BR_BLE_DEMO_PASSKEY;
}
#elif defined(CONFIG_THREAD_BR_BLE_FACTORY_PAIRING)
/* The BR is the display side with the label's passkey; without a valid
 * record the Host draws a random one, shown on the UART as before. */
static uint32_t factory_passkey(struct bt_conn *conn)
{
    (void)conn;
    uint32_t passkey;
    return br_factory_passkey(&passkey) ? passkey : BT_PASSKEY_RAND;
}
#endif
static struct bt_conn_auth_cb sAuthCallbacks = {
    .pairing_accept = pairing_accept, .passkey_display = display_passkey, .cancel = auth_cancel,
#ifdef CONFIG_THREAD_BR_BLE_DEMO_PAIRING
    .app_passkey = demo_passkey,
#elif defined(CONFIG_THREAD_BR_BLE_FACTORY_PAIRING)
    .app_passkey = factory_passkey,
#endif
};
static void pairing_complete(struct bt_conn *conn, bool bonded)
{
    auth_cancel(conn);
    /* bonded: the Host stored a new bond, or a re-key overwrote the old one in
     * its slot. Either way the bond changed and the window closes. */
    const bool stored = bond_stored(NULL);
    taskENTER_CRITICAL();
    sBonded = stored; sWindow = BR_WINDOW_NONE;
    if (bonded) sBondChanged = true;
    sAdvRefresh = xTaskGetTickCount();
    taskEXIT_CRITICAL();
    if (!bonded) bt_conn_disconnect(conn, BT_HCI_ERR_AUTH_FAIL);
    IPRO_LOGI(TAG, "Pairing complete, bonded=%u", (unsigned)bonded);
}
/* A re-key failing during key distribution makes the Host clear the bond it
 * was replacing. Re-read the store: once it is empty the BR is unbonded and
 * opens its normal first-pairing window instead of refusing every phone. */
static void pairing_failed(struct bt_conn *conn, enum bt_security_err reason)
{
    (void)conn;
    const bool stored = bond_stored(NULL);
    uint32_t window_ms = 0;
    taskENTER_CRITICAL();
    const bool lost = br_pairing_bond_lost(sBonded, stored, sFactory ? CONFIG_THREAD_BR_BLE_AUTO_WINDOW_S : 0,
                                           &window_ms);
    if (lost) {
        sBonded = false; sBondChanged = true;
        if (window_ms) open_window(window_ms, BR_WINDOW_FIRST);
        else { sWindow = BR_WINDOW_NONE; sAdvRefresh = xTaskGetTickCount(); }
    }
    taskEXIT_CRITICAL();
    IPRO_LOGI(TAG, "Pairing failed reason=%u bonded=%u", (unsigned)reason, (unsigned)stored);
    if (lost) IPRO_LOGW(TAG, "Bond lost in a failed pairing; pairing window open for %u s",
                        (unsigned)(window_ms / 1000u));
}
static struct bt_conn_auth_info_cb sAuthInfo = {.pairing_complete = pairing_complete, .pairing_failed = pairing_failed};

static ssize_t receive(struct bt_conn *conn, const struct bt_gatt_attr *attr,
                       const void *data, uint16_t length, uint16_t offset, uint8_t flags)
{
    (void)attr;
    if (offset || flags || length < BR_BLE_HEADER_SIZE || length > BR_BLE_MAX_FRAME)
        return BT_GATT_ERR(BT_ATT_ERR_INVALID_ATTRIBUTE_LEN);
    if (bt_conn_get_security(conn) < BT_SECURITY_L4) return BT_GATT_ERR(BT_ATT_ERR_AUTHENTICATION);
    struct queued_frame *frame = pvPortMalloc(sizeof(*frame));
    if (!frame) return BT_GATT_ERR(BT_ATT_ERR_INSUFFICIENT_RESOURCES);
    memset(frame, 0, sizeof(*frame));
    frame->connection = bt_conn_ref(conn); frame->length = length;
    taskENTER_CRITICAL();
    frame->epoch = sEpoch;
    bool valid = sConnection == conn;
    taskEXIT_CRITICAL();
    memcpy(frame->bytes, data, length);
    bool queued = valid && sQueue && xQueueSend(sQueue, &frame, 0) == pdTRUE;
    if (!queued) {
        bt_conn_unref(frame->connection); br_wifi_profile_wipe(frame, sizeof(*frame)); vPortFree(frame);
        return BT_GATT_ERR(BT_ATT_ERR_INSUFFICIENT_RESOURCES);
    }
    return length;
}
static void subscription_changed(const struct bt_gatt_attr *attr, uint16_t value)
{
    (void)attr; (void)value;
}
BT_GATT_SERVICE_DEFINE(br_management,
    BT_GATT_PRIMARY_SERVICE(BT_UUID_DECLARE_128(SERVICE_UUID)),
    BT_GATT_CHARACTERISTIC(BT_UUID_DECLARE_128(REQUEST_UUID), BT_GATT_CHRC_WRITE,
        BT_GATT_PERM_WRITE_AUTHEN, NULL, receive, NULL),
    BT_GATT_CHARACTERISTIC(BT_UUID_DECLARE_128(RESPONSE_UUID), BT_GATT_CHRC_NOTIFY,
        BT_GATT_PERM_NONE, NULL, NULL, NULL),
    BT_GATT_CCC(subscription_changed, BT_GATT_PERM_READ_AUTHEN | BT_GATT_PERM_WRITE_AUTHEN)
);

/* The advertising PDU carries the manufacturer data with the flags and the
 * bond epoch (Flags 3 + UUID128 18 + manufacturer 10 = 31 bytes), so every
 * advertising event has current flags even for a scanner that never asks for
 * the scan response; the scan response carries only the name. start=false
 * only updates live advertising, and only when the manufacturer data moved.
 * The IPRO6S controller refuses new data while advertising (HCI error, -EIO
 * from the Host), so live data goes out by stopping and restarting it.
 * The Host copies the data into its HCI commands before returning. */
static int advertise(bool start)
{
    taskENTER_CRITICAL();
    const bool bonded = sBonded; const uint8_t window = sWindow; const uint32_t wanted = sAdvWanted;
    taskEXIT_CRITICAL();
    const uint8_t flags = br_adv_pairing_flags((enum br_pairing_window)window, pairing_open(true), bonded) |
                          br_management_network_flags();
    uint8_t manufacturer[BR_ADV_MANUFACTURER_SIZE];
    br_adv_manufacturer(br_factory_setup_id(), flags, br_bond_epoch_get(), manufacturer);
    int result = 0;
    if (start || memcmp(manufacturer, sAdvData, sizeof(sAdvData)) != 0) {
        const struct bt_data data[] = {
            BT_DATA_BYTES(BT_DATA_FLAGS, BT_LE_AD_GENERAL | BT_LE_AD_NO_BREDR),
            BT_DATA_BYTES(BT_DATA_UUID128_ALL, SERVICE_UUID),
            BT_DATA(BT_DATA_MANUFACTURER_DATA, manufacturer, sizeof(manufacturer)),
        };
        const struct bt_data scan[] = {
            BT_DATA(BT_DATA_NAME_COMPLETE, sFactory ? sAdvName : LEGACY_NAME, sFactory ? BR_ADV_NAME_SIZE - 1 : LEGACY_NAME_LENGTH),
        };
        result = start ? bt_le_adv_start(BT_LE_ADV_CONN_FAST_1, data, ARRAY_SIZE(data), scan, ARRAY_SIZE(scan)) : -EALREADY;
        /* The Host may have resumed advertising by itself with older data. */
        const bool live = result == -EALREADY;
        if (live) result = bt_le_adv_update_data(data, ARRAY_SIZE(data), scan, ARRAY_SIZE(scan));
        const int first = result;
        taskENTER_CRITICAL();
        const bool connected = sConnection != NULL; /* A connection stopped advertising: -EAGAIN, retried later. */
        taskEXIT_CRITICAL();
        if (live && result && !connected) {
            (void)bt_le_adv_stop();
            result = bt_le_adv_start(BT_LE_ADV_CONN_FAST_1, data, ARRAY_SIZE(data), scan, ARRAY_SIZE(scan));
        }
        IPRO_LOGI(TAG, "Advertising flags=0x%02X epoch=%u %s result=%d%s", (unsigned)flags, (unsigned)br_bond_epoch_get(),
                  live ? "update" : "start", first, live && first && !connected ? (result ? ", restart failed" : ", restarted") : "");
    }
    if (!result) {
        taskENTER_CRITICAL(); /* br_ble_management_rekey_open() reads both. */
        memcpy(sAdvData, manufacturer, sizeof(sAdvData));
        sAdvTaken = wanted;
        taskEXIT_CRITICAL();
    }
    return result;
}

/* Records the bond state with the epoch, moving it on after a bond change the
 * Host callbacks flagged or one the boot check found. */
static void settle_bond_epoch(void)
{
    taskENTER_CRITICAL();
    const bool changed = sBondChanged, check = sBondCheck, bonded = sBonded;
    sBondChanged = sBondCheck = false;
    taskEXIT_CRITICAL();
    if (!changed && !check) return;
    bool moved = false;
    const int error = br_bond_epoch_settle(changed, bonded, &moved);
    if (moved) { taskENTER_CRITICAL(); sAdvRefresh = xTaskGetTickCount(); taskEXIT_CRITICAL(); }
    if (moved || error)
        IPRO_LOGI(TAG, "Bond epoch %u bonded=%u%s result=%d", (unsigned)br_bond_epoch_get(), (unsigned)bonded,
                  changed ? "" : " (bond store changed unseen)", error);
}

static int respond(struct queued_frame *request, uint8_t *payload, size_t length)
{
    uint8_t frame[BR_BLE_MAX_FRAME];
    size_t offset = 0;
    int error = 0;
    do {
        if (!current(request->connection, request->epoch)) { error = -ENOTCONN; break; }
        size_t size = br_ble_frame_encode(sMessage.opcode | 0x80, sMessage.id, payload, length, offset,
            bt_gatt_get_mtu(request->connection), frame, sizeof(frame));
        if (!size) { error = -EINVAL; break; }
        error = bt_gatt_notify(request->connection, &br_management.attrs[4], frame, size);
        if (error) break;
        offset += size - BR_BLE_HEADER_SIZE;
    } while (offset < length);
    br_wifi_profile_wipe(frame, sizeof(frame));
    return error;
}

static void execute(struct queued_frame *request)
{
    uint8_t response[BR_BLE_MAX_PAYLOAD] = {0};
    bool reboot = false;
    size_t length;
    if (!br_ble_opcode_allowed(sMessage.opcode)) {
        response[0] = BR_BLE_STATUS_UNSUPPORTED; /* LAN only (REKEY_OPEN). */
        length = 1;
    }
#ifdef CONFIG_THREAD_BR_LAN_MANAGEMENT
    else if (sMessage.opcode == BR_BLE_LAN_CREDENTIALS && !sMessage.length) {
        /* The identity is erased by a committed factory reset; do not export it. */
        if (br_factory_reset_pending()) response[0] = BR_BLE_STATUS_BUSY;
        else response[0] = br_lan_credentials(response + 1) == 0 ? BR_BLE_STATUS_OK : BR_BLE_STATUS_NOT_READY;
        length = response[0] == BR_BLE_STATUS_OK ? 71 : 1;
    }
#endif
    else length = br_management_execute(sMessage.opcode, sMessage.payload, sMessage.length, response, &reboot);
    const int error = respond(request, response, length);
    if (error) {
        IPRO_LOGW(TAG, "Response failed epoch=%lu id=%u opcode=%u error=%d", (unsigned long)request->epoch, sMessage.id, sMessage.opcode, error);
        bt_conn_disconnect(request->connection, BT_HCI_ERR_REMOTE_USER_TERM_CONN);
    }
    br_wifi_profile_wipe(response, sizeof(response));
    br_ble_message_clear(&sMessage);
    /* A committed factory reset reboots even when its reply was lost. */
    if (reboot && (!error || br_factory_reset_pending())) {
        vTaskDelay(pdMS_TO_TICKS(1000));
        br_ble_management_quiesce();
        extern void hal_reboot(void);
        hal_reboot();
    }
}

static void host_ready(int error)
{
    if (error) { IPRO_LOGE(TAG, "Host initialization failed: %d", error); return; }
    ipro_ble_ctlr_hcitl_host_ready();
    error = settings_load_subtree("bt");
    if (error) { IPRO_LOGE(TAG, "Bond storage failed: %d", error); return; }
    const bool bonded = bond_stored(NULL);
    const unsigned epoch = br_bond_epoch_get();
    bt_set_bondable(true);
    uint32_t window_ms = 0;
    taskENTER_CRITICAL();
    sBonded = bonded; sReady = true; sRestartAdvertising = true; sBondCheck = true;
    /* Spec 2.2: a labelled unit opens a window by itself, counted from
     * power-on (the Host is up at most ~30 s after it, spec 2.3): first
     * pairing while unbonded; while bonded the takeover window when configured,
     * else the re-key window for the bonded phone, on every boot. */
    const enum br_pairing_window kind = sFactory ? br_pairing_boot_window(bonded, CONFIG_THREAD_BR_BLE_AUTO_WINDOW_S,
        CONFIG_THREAD_BR_BLE_TAKEOVER_WINDOW_S, CONFIG_THREAD_BR_BLE_REKEY_WINDOW_S,
        xTaskGetTickCount() * portTICK_PERIOD_MS, &window_ms) : BR_WINDOW_NONE;
    if (kind != BR_WINDOW_NONE) open_window(window_ms, kind);
    taskEXIT_CRITICAL();
#ifdef CONFIG_THREAD_BR_BLE_DEMO_PAIRING
    IPRO_LOGI(TAG, "Management ready; demo pairing always open, bonded=%u", (unsigned)bonded);
#else
    if (kind != BR_WINDOW_NONE) IPRO_LOGI(TAG, "Management ready; %s window open for %u s, bonded=%u epoch=%u",
                                          window_name(kind), (unsigned)(window_ms / 1000u), (unsigned)bonded, epoch);
    else if (bonded) IPRO_LOGI(TAG, "Management ready; bonded, pairing closed, epoch=%u", epoch);
    else IPRO_LOGI(TAG, "Management ready; use br_ble_open for first pairing, bonded=0 epoch=%u", epoch);
#endif
    IPRO_LOGI(TAG, "Heap after Host start free=%u min=%u", (unsigned)xPortGetFreeHeapSize(),
              (unsigned)xPortGetMinimumEverFreeHeapSize());
}

#ifndef CONFIG_THREAD_BR_BLE_STACK_WORDS
#define CONFIG_THREAD_BR_BLE_STACK_WORDS 2048
#endif

static void worker(void *unused)
{
    (void)unused;
    struct br_wifi_boot_status boot;
    sFactory = br_factory_record_load();
    if (sFactory) br_adv_name(br_factory_setup_id(), sAdvName);
    (void)br_bond_epoch_load();
    /* A saved WPA profile restores with a large temporary heap. First setup
     * (no profile) completes immediately; a saved profile usually finishes or
     * fails before the Host creates its RX/TX/workqueue stacks. A missing AP or
     * a wrong key keeps the restore going for up to the manager's 200 s, so
     * spec 2.3 caps this wait at 30 s and the restore continues beside the
     * Host. An AP that is not on the air (a demo away from the office Wi-Fi)
     * only costs scans, not the handshake heap: start at once then, so the
     * app finds the BR seconds after power-on. The heap low-water mark is
     * logged on both sides of the Host start for the bench. */
    const TickType_t waiting = xTaskGetTickCount();
    bool absent = false;
    do { vTaskDelay(pdMS_TO_TICKS(100)); br_wifi_boot_status_get(&boot); absent = br_wifi_boot_ap_absent(); }
    while (!boot.manager_ready || (boot.phase != BR_WIFI_BOOT_COMPLETE && boot.phase != BR_WIFI_BOOT_FAILED &&
           !absent && xTaskGetTickCount() - waiting < pdMS_TO_TICKS(HOST_START_CAP_MS)));
    IPRO_LOGI(TAG, "Starting Host after Wi-Fi boot phase=%u ap_absent=%u waited_ms=%u heap=%u min=%u",
              (unsigned)boot.phase, (unsigned)absent,
              (unsigned)((xTaskGetTickCount() - waiting) * portTICK_PERIOD_MS), (unsigned)xPortGetFreeHeapSize(),
              (unsigned)xPortGetMinimumEverFreeHeapSize());
    uint8_t mac[6];
    int error = ipro_wifi_get_station_mac(mac);
    if (!error) {
        /* BT address = Wi-Fi MAC + 1 (the factory numbering), used as a random
         * static identity: val[] is little-endian, so the +1 carries upward. */
        bt_addr_le_t identity = {.type = BT_ADDR_LE_RANDOM};
        unsigned carry = 1;
        for (unsigned i = 0; i < 6; ++i) {
            unsigned sum = mac[5 - i] + carry;
            identity.a.val[i] = (uint8_t)sum;
            carry = sum >> 8;
        }
        identity.a.val[5] |= 0xc0;
        error = bt_id_create(&identity, NULL);
        IPRO_LOGI(TAG, "BLE identity %02X:%02X:%02X:%02X:%02X:%02X (Wi-Fi MAC + 1) result=%d",
                  identity.a.val[5], identity.a.val[4], identity.a.val[3],
                  identity.a.val[2], identity.a.val[1], identity.a.val[0], error);
    }
    if (error == 0) error = bt_conn_auth_cb_register(&sAuthCallbacks);
    if (error == 0) error = bt_conn_auth_info_cb_register(&sAuthInfo);
    if (error == 0) { bt_conn_cb_register(&sConnectionCallbacks); error = hci_driver_ipro_ble_ctlr_init(); }
    if (error == 0) error = bt_enable(host_ready);
    if (error) { IPRO_LOGE(TAG, "Management start failed: %d", error); vTaskDelete(NULL); return; }
    struct queued_frame *frame;
    for (;;) {
        struct bt_conn *expired = NULL;
        br_management_process();
        settle_bond_epoch(); /* Before advertising restarts with the new epoch. */
        taskENTER_CRITICAL();
        const TickType_t now = xTaskGetTickCount();
        if (sWindow != BR_WINDOW_NONE && (int32_t)(sPairDeadline - now) <= 0) {
            /* Only an unfinished pairing is dropped: one of an unbonded BR, or
             * the one a takeover or re-key window admitted. */
            if (sConnection && (!sBonded || sWindow == BR_WINDOW_TAKEOVER || sWindow == BR_WINDOW_REKEY))
                expired = bt_conn_ref(sConnection);
            sWindow = BR_WINDOW_NONE; sPasskey = 0; sDisplayPasskey = false; sAdvRefresh = now;
        }
        const bool settled = !sBondChanged && !sBondCheck; /* The epoch to advertise is current. */
        bool advertise_now = settled && sReady && sRestartAdvertising && !sConnection &&
            (int32_t)(now - sAdvertiseRetry) >= 0;
        if (advertise_now) sRestartAdvertising = false;
        const bool refresh = settled && !advertise_now && sReady && !sConnection &&
                             (int32_t)(now - sAdvRefresh) >= 0;
        if (advertise_now || refresh) sAdvRefresh = now + pdMS_TO_TICKS(ADV_REFRESH_MS);
        bool display = sDisplayPasskey;
        uint32_t epoch = sEpoch;
        unsigned passkey = sPasskey;
        sDisplayPasskey = false; sPasskey = 0;
        taskEXIT_CRITICAL();
        if (expired) {
            /* A bonded phone (L4) stays; only an unfinished pairing is dropped. */
            if (bt_conn_get_security(expired) < BT_SECURITY_L4) bt_conn_disconnect(expired, BT_HCI_ERR_AUTH_FAIL);
            bt_conn_unref(expired);
        }
        if (epoch != sMessageEpoch) { br_ble_message_clear(&sMessage); sLastId = 0; sMessageEpoch = epoch; }
        if (refresh) (void)advertise(false); /* -EAGAIN while connected: retried later. */
        if (advertise_now) {
            int result = advertise(true);
            if (result && result != -EALREADY) {
                taskENTER_CRITICAL();
                sRestartAdvertising = true;
                sAdvertiseRetry = xTaskGetTickCount() + pdMS_TO_TICKS(1000);
                taskEXIT_CRITICAL();
            }
        }
        if (display) {
            /* Local out-of-band display, deliberately excluded from structured telemetry.
             * Demo UART must be private; production needs a device display/label flow. */
            char line[48];
            int size = snprintf(line, sizeof(line), "BR BLE pairing code: %06u\r\n", passkey);
            /* SDK puts() reaches the console directly; fwrite() requires VFS. */
            if (size > 0 && (size_t)size < sizeof(line)) puts(line);
            br_wifi_profile_wipe(line, sizeof(line));
        }
        if (sMessage.active && (int32_t)(sFragmentDeadline - xTaskGetTickCount()) <= 0) br_ble_message_clear(&sMessage);
        /* NULL: a wake-up (rekey_open), so the loop above runs again now. */
        if (xQueueReceive(sQueue, &frame, pdMS_TO_TICKS(100)) != pdTRUE || !frame) continue;
        if (current(frame->connection, frame->epoch)) {
            if (frame->epoch != sMessageEpoch) { br_ble_message_clear(&sMessage); sLastId = 0; sMessageEpoch = frame->epoch; }
            enum br_ble_parse_result result = br_ble_message_accept(&sMessage, frame->bytes, frame->length);
            sFragmentDeadline = xTaskGetTickCount() + pdMS_TO_TICKS(10000);
            if (result == BR_BLE_COMPLETE && sMessage.id > sLastId && sMessage.opcode < 0x80) {
                sLastId = sMessage.id; execute(frame);
            } else if (result != BR_BLE_MORE) {
                br_ble_message_clear(&sMessage); bt_conn_disconnect(frame->connection, BT_HCI_ERR_AUTH_FAIL);
            }
        } else br_ble_message_clear(&sMessage);
        bt_conn_unref(frame->connection);
        br_wifi_profile_wipe(frame, sizeof(*frame)); vPortFree(frame);
    }
}

int br_ble_management_ready(void)
{
    taskENTER_CRITICAL(); bool ready = sReady; taskEXIT_CRITICAL();
    return ready;
}
void br_ble_management_quiesce(void)
{
    /* Stop automatic advertising restarts before the Host resets the
     * controller. Warm reset changes MCU clocks; do not leave an active
     * BLE scheduler owning EM across that transition. Keep the next boot's
     * destructive EM self-test unchanged. */
    taskENTER_CRITICAL();
    bool ready = sReady;
    sReady = false; sRestartAdvertising = false; sWindow = BR_WINDOW_NONE;
    taskEXIT_CRITICAL();
    /* A bond stored just before a REBOOT must not keep the old epoch. */
    settle_bond_epoch();
    if (ready) {
        int error = bt_disable();
        IPRO_LOGI(TAG, "Reboot Host shutdown result=%d", error);
    }
}

bool br_ble_management_rekey_open(void)
{
#ifdef CONFIG_THREAD_BR_BLE_DEMO_PAIRING
    return br_ble_management_ready(); /* Demo pairing is always open. */
#else
    taskENTER_CRITICAL();
    const bool ready = sReady;
    bool bonded = sBonded;
    if (ready) open_window(CONFIG_THREAD_BR_BLE_REKEY_LAN_WINDOW_S * 1000u, bonded ? BR_WINDOW_REKEY : BR_WINDOW_FIRST);
    const uint32_t wanted = ++sAdvWanted;
    taskEXIT_CRITICAL();
    if (!ready) return false;
    /* The reply is the app's cue to scan: a report taken before the new data
     * reaches the air would still say the window is closed. Data computed
     * before the window opened does not count, even if it shows an older one. */
    struct queued_frame *wake = NULL;
    (void)xQueueSend(sQueue, &wake, 0);
    const TickType_t start = xTaskGetTickCount();
    bool advertised = false;
    for (;;) {
        taskENTER_CRITICAL();
        bonded = sBonded;
        advertised = (int32_t)(sAdvTaken - wanted) >= 0 && br_adv_window_advertised(sAdvData, bonded);
        const bool idle = sConnection != NULL || !sReady; /* No advertising to carry it. */
        taskEXIT_CRITICAL();
        if (advertised || idle || xTaskGetTickCount() - start >= pdMS_TO_TICKS(REKEY_ADVERTISED_WAIT_MS)) break;
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    IPRO_LOGI(TAG, "LAN request: %s window open for %u s, bonded=%u advertised=%u waited_ms=%u",
              window_name(bonded ? BR_WINDOW_REKEY : BR_WINDOW_FIRST), (unsigned)CONFIG_THREAD_BR_BLE_REKEY_LAN_WINDOW_S,
              (unsigned)bonded, (unsigned)advertised, (unsigned)((xTaskGetTickCount() - start) * portTICK_PERIOD_MS));
    return true;
#endif
}
int br_ble_controller_prepare(void) { return btdm_init(NULL); }
int br_ble_management_start(void)
{
    if (sQueue || br_management_init() != 0) return -1;
    sQueue = xQueueCreate(4, sizeof(struct queued_frame *));
    if (!sQueue) return -1;
    if (xTaskCreate(worker, "br_ble", CONFIG_THREAD_BR_BLE_STACK_WORDS, NULL, 6, NULL) == pdPASS) return 0;
    vQueueDelete(sQueue); sQueue = NULL; return -1;
}

#ifdef CONFIG_SHELL
static void open_pairing(int argc, char **argv)
{
    (void)argv;
#ifdef CONFIG_THREAD_BR_BLE_DEMO_PAIRING
    /* A timed window would only close demo pairing early when it expires. */
    (void)argc;
    IPRO_LOGI(TAG, "Demo pairing is always open; no window needed");
    return;
#endif
    taskENTER_CRITICAL();
    bool allowed = argc == 1 && sReady && !sConnection && !sBonded;
    if (allowed) open_window(CONSOLE_WINDOW_MS, BR_WINDOW_FIRST);
    taskEXIT_CRITICAL();
    IPRO_LOGI(TAG, "First-pairing window %s", allowed ? "open for 180 seconds" : "unavailable (not ready, connected or already owned)");
}
SHELL_CMD_EXPORT_ALIAS(open_pairing, br_ble_open, Open local BLE first-pairing window);
#endif
