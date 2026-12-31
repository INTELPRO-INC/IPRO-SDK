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

/* Debug only (CONFIG_THREAD_BR_HEAP_TRACE): tags every FreeRTOS heap block
 * with its caller, through linker --wrap of the heap and newlib malloc entry
 * points (CMakeLists.txt). The tag lives in the block header's free-list link,
 * which heap_5 keeps NULL while a block is allocated, and is cleared again
 * before the block is freed, so the trace costs no RAM: the heap fills all of
 * the TCM left after .bss, and a table would shrink it. A malloc() caller is
 * kept across the newlib layers, so the tag names the code that asked for the
 * memory, not the allocator glue.
 *
 * Shell `br_heap`: live blocks grouped by caller; `br_heap blocks`: every
 * live block; `br_heap oom`: allocate until the heap is exhausted, to test
 * the exhaustion handler (br_oom.c reboots); `br_heap taskfail`: fill the
 * heap below one task stack, create a task (expected to fail without a
 * reboot) and free it all again. Diff two dumps on the host to
 * see what an operation left allocated; resolve callers with
 * riscv64-unknown-elf-addr2line -fe <elf>. */
#include <generated/autoconf.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "FreeRTOS.h"
#include "task.h"
#ifdef CONFIG_SHELL
#include "shell.h"
#endif

/* heap_5's BlockLink_t, immediately before every block it returns. */
struct heap_link {
    void *next; /* NULL while allocated: holds the caller tag here. */
    size_t size; /* Top bit set while allocated. */
};
#ifdef configHEAP_SANITY_CHECK
#error "heap_5's sanity check adds a checksum to its block header: struct heap_link no longer matches"
#endif
#define HEAP_HEADER ((sizeof(struct heap_link) + portBYTE_ALIGNMENT - 1u) & ~(size_t)portBYTE_ALIGNMENT_MASK)
#define HEAP_ALLOCATED ((size_t)1 << (sizeof(size_t) * 8u - 1u))

extern char __heap_start[], __heap_end[];

void *__real_pvPortMalloc(size_t size);
void *__real_pvPortCalloc(size_t count, size_t size);
void *__real_pvPortRealloc(void *ptr, size_t size);
void __real_vPortFree(void *ptr);
void *__real_malloc(size_t size);
void *__real_calloc(size_t count, size_t size);
void *__real_realloc(void *ptr, size_t size);
void vPortGetHeapFragmentation(size_t *free_total, size_t *largest, size_t *blocks, size_t hist[5]);

/* malloc()/calloc()/realloc() note their caller for the heap call they make. */
static void *sPendingCaller;
static TaskHandle_t sPendingTask;

static inline struct heap_link *link_of(void *ptr) { return (struct heap_link *)((uint8_t *)ptr - HEAP_HEADER); }

static TaskHandle_t current_task(void)
{
    return xTaskGetSchedulerState() == taskSCHEDULER_NOT_STARTED ? NULL : xTaskGetCurrentTaskHandle();
}

/* Usable from tasks and interrupts alike. */
static inline uint32_t irq_save(void)
{
    uint32_t status;
    __asm volatile("csrrci %0, mstatus, 8" : "=r"(status));
    return status;
}
static inline void irq_restore(uint32_t status) { __asm volatile("csrs mstatus, %0" ::"r"(status & 8u)); }

static void note_caller(void *caller)
{
    const TaskHandle_t task = current_task();
    const uint32_t status = irq_save();
    sPendingCaller = caller; sPendingTask = task;
    irq_restore(status);
}

static void clear_caller(void)
{
    const TaskHandle_t task = current_task();
    const uint32_t status = irq_save();
    if (sPendingTask == task) sPendingCaller = NULL;
    irq_restore(status);
}

static void tag(void *ptr, void *caller)
{
    if (!ptr) return;
    const TaskHandle_t task = current_task();
    const uint32_t status = irq_save();
    if (sPendingCaller && sPendingTask == task) { caller = sPendingCaller; sPendingCaller = NULL; }
    link_of(ptr)->next = caller ? caller : (void *)1; /* Never NULL: tagged. */
    irq_restore(status);
}

/* heap_5 asserts the link is NULL when a block is freed. */
static void untag(void *ptr)
{
    if (ptr) link_of(ptr)->next = NULL;
}

void *__wrap_pvPortMalloc(size_t size)
{
    void *ptr = __real_pvPortMalloc(size);
    tag(ptr, __builtin_return_address(0));
    return ptr;
}

void *__wrap_pvPortCalloc(size_t count, size_t size)
{
    void *ptr = __real_pvPortCalloc(count, size);
    tag(ptr, __builtin_return_address(0));
    return ptr;
}

/* heap_5's realloc allocates and frees inside its own object, unwrapped. */
void *__wrap_pvPortRealloc(void *old, size_t size)
{
    void *const caller = old ? link_of(old)->next : NULL;
    untag(old);
    void *ptr = __real_pvPortRealloc(old, size);
    if (ptr) tag(ptr, __builtin_return_address(0));
    else if (size && old) link_of(old)->next = caller; /* Failed: the old block stays. */
    return ptr;
}

void __wrap_vPortFree(void *ptr)
{
    untag(ptr);
    __real_vPortFree(ptr);
}

void *__wrap_malloc(size_t size)
{
    note_caller(__builtin_return_address(0));
    void *ptr = __real_malloc(size);
    clear_caller();
    return ptr;
}

void *__wrap_calloc(size_t count, size_t size)
{
    note_caller(__builtin_return_address(0));
    void *ptr = __real_calloc(count, size);
    clear_caller();
    return ptr;
}

void *__wrap_realloc(void *old, size_t size)
{
    note_caller(__builtin_return_address(0));
    void *ptr = __real_realloc(old, size);
    clear_caller();
    return ptr;
}

#ifdef CONFIG_SHELL
static void unused_task(void *argument)
{
    (void)argument;
    vTaskDelete(NULL);
}

#define GROUPS 64u
#define CHUNK 24u
struct heap_group { void *caller; uint32_t blocks, bytes; };
struct heap_block { uintptr_t at; uint32_t size; void *caller; };

/* Walks the allocated blocks with the scheduler suspended (nothing may print
 * then): every block tiles the region, a header and then its size, header
 * included, up to the size-0 end marker. Groups them by caller, and copies
 * the allocated blocks numbered [first, first + CHUNK) when chunk is set. */
static void walk(struct heap_group *groups, uint32_t *used, uint32_t *overflow, uint32_t *blocks, uint32_t *bytes,
                 uint32_t *untagged, uint32_t first, struct heap_block *chunk, uint32_t *taken)
{
    uintptr_t at = ((uintptr_t)__heap_start + portBYTE_ALIGNMENT_MASK) & ~(uintptr_t)portBYTE_ALIGNMENT_MASK;
    const uintptr_t end = (uintptr_t)__heap_end;
    uint32_t index = 0;
    vTaskSuspendAll();
    while (at + HEAP_HEADER <= end) {
        const struct heap_link *link = (const struct heap_link *)at;
        const size_t size = link->size & ~HEAP_ALLOCATED;
        if (!size || at + size > end) break;
        if (link->size & HEAP_ALLOCATED) {
            void *const caller = link->next;
            if (groups) {
                ++*blocks; *bytes += (uint32_t)size;
                if (!caller) ++*untagged;
                uint32_t i = 0;
                while (i < *used && groups[i].caller != caller) ++i;
                if (i == *used && *used < GROUPS) groups[(*used)++].caller = caller;
                if (i < *used) { ++groups[i].blocks; groups[i].bytes += (uint32_t)size; }
                else ++*overflow;
            }
            if (chunk && index >= first && *taken < CHUNK)
                chunk[(*taken)++] = (struct heap_block){at + HEAP_HEADER, (uint32_t)size, caller};
            ++index;
        }
        at += size;
    }
    (void)xTaskResumeAll();
}

static void cmd_br_heap(int argc, char **argv)
{
    if (argc == 2 && strcmp(argv[1], "oom") == 0) {
        printf("br_heap: exhausting the heap (free %u)\r\n", (unsigned)xPortGetFreeHeapSize());
        while (pvPortMalloc(512) != NULL) {
        }
        printf("br_heap: the exhaustion handler returned\r\n");
        return;
    }
    if (argc == 2 && strcmp(argv[1], "taskfail") == 0) {
        void *chain = NULL;
        unsigned held = 0;
        /* Chunks link through their first word; stop one stack short. */
        while (xPortGetFreeHeapSize() > 3000u) {
            void **chunk = pvPortMalloc(256);
            if (!chunk) break;
            *chunk = chain; chain = chunk; ++held;
        }
        TaskHandle_t task = NULL;
        const BaseType_t result = xTaskCreate(unused_task, "br_heap_tf", 1024, NULL, tskIDLE_PRIORITY + 1, &task);
        while (chain) { void *next = *(void **)chain; vPortFree(chain); chain = next; }
        printf("br_heap taskfail: held %u chunks, xTaskCreate=%ld (expect %ld), free now %u\r\n", held,
               (long)result, (long)errCOULD_NOT_ALLOCATE_REQUIRED_MEMORY, (unsigned)xPortGetFreeHeapSize());
        return;
    }
    if (argc == 2 && strcmp(argv[1], "blocks") == 0) {
        struct heap_block chunk[CHUNK];
        for (uint32_t first = 0;; first += CHUNK) {
            uint32_t taken = 0;
            walk(NULL, NULL, NULL, NULL, NULL, NULL, first, chunk, &taken);
            for (uint32_t i = 0; i < taken; ++i)
                printf("  block=%08lx size=%lu caller=%08lx\r\n", (unsigned long)chunk[i].at,
                       (unsigned long)chunk[i].size, (unsigned long)(uintptr_t)chunk[i].caller);
            if (taken < CHUNK) break;
        }
    }
    struct heap_group groups[GROUPS];
    uint32_t used = 0, overflow = 0, blocks = 0, bytes = 0, untagged = 0;
    memset(groups, 0, sizeof(groups));
    walk(groups, &used, &overflow, &blocks, &bytes, &untagged, 0, NULL, NULL);
    for (uint32_t i = 0; i < used; ++i)
        printf("  caller=%08lx blocks=%lu bytes=%lu\r\n", (unsigned long)(uintptr_t)groups[i].caller,
               (unsigned long)groups[i].blocks, (unsigned long)groups[i].bytes);
    size_t free_total = 0, largest = 0, free_blocks = 0, hist[5] = {0};
    vPortGetHeapFragmentation(&free_total, &largest, &free_blocks, hist);
    printf("br_heap: region %lu bytes, live %lu blocks %lu bytes (untagged %lu, groups %lu, overflow %lu), "
           "free %u min %u largest %u free_blocks %u\r\n", (unsigned long)((uintptr_t)__heap_end - (uintptr_t)__heap_start),
           (unsigned long)blocks, (unsigned long)bytes, (unsigned long)untagged, (unsigned long)used,
           (unsigned long)overflow, (unsigned)xPortGetFreeHeapSize(), (unsigned)xPortGetMinimumEverFreeHeapSize(),
           (unsigned)largest, (unsigned)free_blocks);
}
SHELL_CMD_EXPORT_ALIAS(cmd_br_heap, br_heap, Heap blocks by caller: br_heap [blocks|oom|taskfail]);
#endif
