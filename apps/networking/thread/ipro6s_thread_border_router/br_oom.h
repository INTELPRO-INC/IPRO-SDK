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
 * @file br_oom.h
 * @brief BR policy when the FreeRTOS heap is exhausted.
 *
 * The SDK's default vApplicationMallocFailedHook() prints and spins forever
 * in the failing task: a Wi-Fi, lwIP or BLE task at high priority then starves
 * everything below it, and the BR stays dead (no Wi-Fi reconnect, no LAN, no
 * BLE) until someone power-cycles it. The BR prints the same report, keeps
 * the request size and a count in HBN RAM (hal_hbnram_sysinfo->reserved[0];
 * [1] and [2] are the RCP and EM recovery counters) and reboots; the next
 * boot prints them again. A task stack or TCB that cannot be had is the
 * exception: xTaskCreate() reports it to callers that handle it, so the BR
 * only logs it (commonly a large contiguous block in a fragmented heap).
 */
#ifndef BR_OOM_H
#define BR_OOM_H

/* Prints the heap exhaustion that caused the last reboot, if any (once per boot). */
void br_oom_boot_report(void);

#endif
