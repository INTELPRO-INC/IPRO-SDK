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
 * @file main.c
 * @brief IPRO7 802.15.4 sniffer: frames on the console UART for IPRO Workbench / Wireshark
 */
#include <stdio.h>

#include "FreeRTOS.h"
#include "task.h"
#include "freertos_app_hooks.h"
#ifdef CONFIG_NEWLIBC_CONSOLE_GUARD
#include "console_guard.h"
#endif

#include "sniffer.h"
#include "sniffer_proto.h"

int main(void)
{
    ipro_platform_init();
#ifdef CONFIG_NEWLIBC_CONSOLE_GUARD
    /* binary records and shell replies share the UART: whole records only */
    if (!newlibc_console_init()) {
        printf("console guard init failed\r\n");
    }
#endif
    printf("\r\nIPRO7 802.15.4 sniffer, protocol %u. Type `sniff` for commands.\r\n",
           (unsigned)SNIFFER_PROTO_VERSION);
    if (sniffer_init() != 0) {
        printf("sniffer init failed\r\n");
    }
    vTaskStartScheduler();
    return -1;
}
