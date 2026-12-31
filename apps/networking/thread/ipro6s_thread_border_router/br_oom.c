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
 * @file br_oom.c
 * @brief Heap exhaustion: report, remember across the reboot, reboot (br_oom.h).
 */
#include <stdbool.h>
#include <stdio.h>
#include "FreeRTOS.h"
#include "task.h"
#include "br_oom.h"
#include "freertos_app_hooks.h"
#include "hal_hbnram_mgnt.h"
#include "hal_sys.h"
#include "drv_common.h"

/* reserved[0] (the sysinfo struct has three words; [1] and [2] are the RCP
 * and EM recovery counters): bits 31-24 tag, 23-16 heap exhaustions since
 * power-on, 15 set until a boot has printed the report, 14-0 the failed
 * request's size (saturated). The caller is printed before the reboot only. */
#define OOM_SLOT        0
#define OOM_TAG         0x4F000000u /* 'O' */
#define OOM_TAG_MASK    0xFF000000u
#define OOM_UNREPORTED  0x00008000u
#define OOM_SIZE_MASK   0x00007FFFu

extern volatile size_t g_last_malloc_failed_size;
extern void *volatile g_last_malloc_failed_caller;

/* The task inside xTaskCreate() (linked with --wrap=xTaskCreate): a stack or
 * TCB it cannot get makes xTaskCreate() return an error its callers handle
 * (the shell reports it, the Wi-Fi manager and the BR retry later), so that
 * failure is reported and returned instead of rebooting. Usually a request
 * for a large contiguous block in a fragmented heap. */
static TaskHandle_t volatile sCreating;

BaseType_t __real_xTaskCreate(TaskFunction_t code, const char *const name, const configSTACK_DEPTH_TYPE depth,
                              void *const parameters, UBaseType_t priority, TaskHandle_t *const created);

BaseType_t __wrap_xTaskCreate(TaskFunction_t code, const char *const name, const configSTACK_DEPTH_TYPE depth,
                              void *const parameters, UBaseType_t priority, TaskHandle_t *const created)
{
    const TaskHandle_t self = xTaskGetSchedulerState() == taskSCHEDULER_NOT_STARTED ? NULL : xTaskGetCurrentTaskHandle();
    const TaskHandle_t outer = sCreating;
    sCreating = self;
    const BaseType_t result = __real_xTaskCreate(code, name, depth, parameters, priority, created);
    sCreating = outer;
    if (result != pdPASS) printf("[BR-OOM] task %s (%u words) not created\r\n", name ? name : "?", (unsigned)depth);
    return result;
}

static uint32_t oom_word(void)
{
    const uint32_t word = hal_hbnram_sysinfo->reserved[OOM_SLOT];
    return (word & OOM_TAG_MASK) == OOM_TAG ? word : 0u;
}

void br_oom_boot_report(void)
{
    const uint32_t word = oom_word();
    if (!(word & OOM_UNREPORTED)) return;
    hal_hbnram_sysinfo->reserved[OOM_SLOT] = word & ~OOM_UNREPORTED;
    printf("[BR-OOM] the last reboot was a heap exhaustion: requested %lu B (%lu since power-on)\r\n",
           (unsigned long)(word & OOM_SIZE_MASK), (unsigned long)((word >> 16) & 0xFFu));
}

void vApplicationMallocFailedHook(void)
{
    const size_t size = g_last_malloc_failed_size;
    void *const caller = g_last_malloc_failed_caller;
    if (size == 0) {
        /* malloc(0) is not an exhaustion: the SDK hook continues too. */
        printf("[!] WARNING: pvPortMalloc(0) called; continuing\r\n");
        return;
    }
    const bool running = xTaskGetSchedulerState() == taskSCHEDULER_RUNNING && !xPortIsInsideInterrupt();
    HeapStats_t heap = {.xAvailableHeapSpaceInBytes = xPortGetFreeHeapSize()};
    if (running) vPortGetHeapStats(&heap); /* Suspends the scheduler: task context only. */
    if (running && sCreating != NULL && sCreating == xTaskGetCurrentTaskHandle()) {
        printf("[BR-OOM] no %u B block for a task (free %u, largest %u); creation fails\r\n", (unsigned)size,
               (unsigned)heap.xAvailableHeapSpaceInBytes, (unsigned)heap.xSizeOfLargestFreeBlockInBytes);
        return;
    }
    const char *task = running ? pcTaskGetName(NULL) : "<startup/suspended>";
    printf("[BR-OOM] heap exhausted: requested %u, free %u, largest %u, min_ever %u, caller %p, task %s; rebooting\r\n",
           (unsigned)size, (unsigned)heap.xAvailableHeapSpaceInBytes, (unsigned)heap.xSizeOfLargestFreeBlockInBytes,
           (unsigned)xPortGetMinimumEverFreeHeapSize(), caller, task);
    uint32_t count = ((oom_word() >> 16) & 0xFFu) + 1u;
    if (count > 0xFFu) count = 0xFFu;
    hal_hbnram_sysinfo->reserved[OOM_SLOT] = OOM_TAG | (count << 16) | OOM_UNREPORTED |
                                             (size > OOM_SIZE_MASK ? OOM_SIZE_MASK : (uint32_t)size);
    ipro_dump_task_stacks("at OOM");
    /* No BLE shutdown: it may need the heap, or be the failing task. A
     * controller left running is recovered at boot (br_em_recovery). */
    arch_delay_ms(200); /* Let the UART drain. */
    hal_reboot();
    for (;;) {
    }
}
