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
 * IPRO6M EVK Wi-Fi performance and power measurement firmware.
 *
 * Boot: platform, heap, low-power framework, shell, Wi-Fi stack. Then the console takes
 *   bench join <ssid> [password]   iperf ...   bench pwr <state> [seconds]
 * README.md has the steps; the PC side is tools/ipro6m_evk_bench.
 */
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>

#include <generated/autoconf.h>

#include <lwip/tcpip.h>

#include "shell.h"

#include <FreeRTOS.h>
#include <task.h>

#include "ipro_event.h"

#include "drv_hbn.h"
#include "hal_sec_common.h"
#include "hal_sys.h"
#include "hal_uart.h"
#include "platform_common.h"

#include "lp_demo.h"

#include "bench_app.h"
#include "bench_pwr.h"
#include "bench_wifi.h"

#ifdef CONFIG_COMPONENTS_IPERF_ENABLE
extern void iperf_cli_register(void);
#endif
extern int wifi6_cli_init(void);

extern uint32_t __heap_start, __heap_size;
extern uint8_t _heap_wifi_start[], _heap_wifi_size[];

static HeapRegion_t xHeapRegions[] = {
    { (uint8_t *)&__heap_start, (size_t)&__heap_size }, /* TCM heap */
    { NULL, 0 },                                         /* WRAM heap from setup_heap() */
    { NULL, 0 },                                         /* terminator */
};

void __attribute__((weak)) vApplicationStackOverflowHook(TaskHandle_t xTask, char *pcTaskName)
{
    (void)xTask;
    printf("Stack overflow in %s\r\n", pcTaskName != NULL ? pcTaskName : "?");
    while (1) {
    }
}

void __attribute__((weak)) vApplicationMallocFailedHook(void)
{
    printf("Memory allocation failed, %u bytes left\r\n", (unsigned)xPortGetFreeHeapSize());
    while (1) {
    }
}

void __attribute__((weak)) vApplicationIdleHook(void)
{
    /* Replay tickless oversleep into the kernel clock (only legal with the scheduler live). */
    lp_tickless_tick_catchup();
}

void user_vAssertCalled(const char *const pcFileName, unsigned long ulLine) __attribute__((weak, alias("vAssertCalled")));
void __attribute__((weak)) vAssertCalled(const char *const pcFileName, unsigned long ulLine)
{
    (void)pcFileName;
    (void)ulLine;
    printf("Assert raised by task %s, called by %p\r\n", pcTaskGetName(xTaskGetCurrentTaskHandle()),
           __builtin_return_address(0));
    taskDISABLE_INTERRUPTS();
    while (1) {
    }
}

/* Adds the WRAM tail as a heap region through its cacheable alias (as the other IPRO6 Wi-Fi apps). */
static void wram_heap_region_add(void)
{
    uintptr_t start = (uintptr_t)_heap_wifi_start - (IPRO6_WRAM_BASE - IPRO6_WRAM_CACHEABLE_BASE);
    uintptr_t end = start + (uintptr_t)_heap_wifi_size;
    HeapRegion_t *slot = xHeapRegions;

    start = (start + 31) & ~(uintptr_t)31;
    if (end <= start + 256) {
        return;
    }
    while (slot->pucStartAddress != NULL) {
        slot++;
    }
    slot->pucStartAddress = (uint8_t *)start;
    slot->xSizeInBytes = end - start;
}

void setup_heap(void)
{
    wram_heap_region_add();
    vPortDefineHeapRegions(xHeapRegions);
}

void bench_app_banner(void)
{
    printf("\r\n%s %s (Wi-Fi performance and power measurement)\r\n", BENCH_FW_NAME, BENCH_FW_VERSION);
    printf("bench: boot reason %s\r\n", hal_rst_reason_str(hal_rst_reason_get()));
    printf("bench: type \"bench help\"\r\n");
}

static void main_loop_proc(void *arg)
{
    (void)arg;
    if (ipro_event_loop_create_default() != IPRO_OK || bench_wifi_init() != 0) {
        printf("bench: event loop setup failed\r\n");
    }
    if (bench_pwr_init() != 0) {
        printf("bench: bench task setup failed\r\n");
    }
    shell_init_with_task(UART0_INDEX);
    wifi6_cli_init();
#ifdef CONFIG_COMPONENTS_IPERF_ENABLE
    /* Also anchors iperf_cli.o so its shell command survives the archive garbage collection. */
    iperf_cli_register();
#endif
    bench_app_banner();
    bench_wifi_start();
    for (;;) {
        vTaskDelay(portMAX_DELAY);
    }
}

static StackType_t main_loop_proc_stack[512];
static StaticTask_t main_loop_proc_task;

int main(void)
{
    /* A hardware reset must always cold-boot, never fast-wake into a stale low-power image. */
    *(volatile uint32_t *)(HBN_BASE + HBN_RSV0_OFFSET) = 0;

    platform_init(0);
    uart_set_baudrate(UART0_INDEX, CONFIG_PLATFORM_UART_BAUDRATE);
    uart_init(UART0_INDEX, 0);
    setup_heap();
    /* TRNG for wpa_supplicant (SNonce). */
    hal_sec_common_init();
    bench_pwr_board_init();

    xTaskCreateStatic(main_loop_proc, "main_loop", sizeof(main_loop_proc_stack) / 4, NULL, 10,
                      main_loop_proc_stack, &main_loop_proc_task);
    tcpip_init(NULL, NULL);
    vTaskStartScheduler();
    return 0;
}
