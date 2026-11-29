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
 * @file bench_cmd.c
 * @brief The `bench` shell command.
 *
 *   bench [info]                     firmware, chip, MAC, sleep clock, Wi-Fi link
 *   bench join <ssid> [password]     join a 2.4 GHz network (DHCP); quote an SSID with spaces
 *   bench leave                      disconnect
 *   bench pwr                        list the power states
 *   bench pwr <state> [seconds]      hold one power state (see bench_parse.h)
 *   bench help
 *
 * iperf (iperf 2 compatible, port 5001) and the SDK's Wi-Fi commands are separate shell commands.
 */
#include <stdio.h>
#include <string.h>

#include <FreeRTOS.h>
#include <task.h>

#include "shell.h"

#include "evk_info.h"

#include "bench_app.h"
#include "bench_parse.h"
#include "bench_pwr.h"
#include "bench_wifi.h"

static void print_help(void)
{
    printf("bench [info]                  firmware, chip, MAC, Wi-Fi link\r\n");
    printf("bench join <ssid> [password]  join a 2.4 GHz network (DHCP); quote an SSID with spaces\r\n");
    printf("bench leave                   disconnect\r\n");
    printf("bench pwr                     list the power states\r\n");
    printf("bench pwr <state> [seconds]   hold one power state, default %u s\r\n", (unsigned)BENCH_PWR_DEFAULT_S);
    printf("iperf -s | -c <ip> [-u] [-b <Mbit/s>] [-t <s>] [-i <s>]   throughput (iperf 2, port 5001)\r\n");
}

static void print_info(void)
{
    evk_info_t info;
    char mac[20];

    memset(&info, 0, sizeof(info));
    (void)evk_info_read(&info);
    bench_wifi_mac_text(mac, sizeof(mac));
    printf("bench: %s %s\r\n", BENCH_FW_NAME, BENCH_FW_VERSION);
    printf("bench: chip %s package %s flash %s mac %s\r\n", evk_info_is_ipro6m(&info) ? "IPRO6M" : "IPRO6S",
           evk_info_package_name(info.device_info), evk_info_flash_name(info.flash_info), mac);
    printf("bench: sleep clock %s, cpu 240 MHz, free heap %u B\r\n", BENCH_SLEEP_CLOCK,
           (unsigned)xPortGetFreeHeapSize());
    if (!bench_wifi_ready()) {
        printf("bench: wifi starting\r\n");
        return;
    }
    bench_wifi_print_link();
}

static void cmd_join(int argc, char **argv)
{
    int rc;

    if (argc < 3 || argc > 4) {
        printf("usage: bench join <ssid> [password]\r\n");
        return;
    }
    printf("bench: joining %s\r\n", argv[2]);
    rc = bench_wifi_join(argv[2], argc == 4 ? argv[3] : NULL, BENCH_JOIN_TIMEOUT_MS);
    switch (rc) {
        case 0:
            bench_wifi_print_link();
            break;
        case -1:
            printf("bench: join failed: Wi-Fi is still starting, try again\r\n");
            break;
        case -2:
            printf("bench: join failed: connect refused (check the SSID and the password length)\r\n");
            break;
        default:
            printf("bench: join failed: no IP address in %u s (SSID, password, 2.4 GHz band?)\r\n",
                   (unsigned)(BENCH_JOIN_TIMEOUT_MS / 1000u));
            break;
    }
}

static void cmd_pwr(int argc, char **argv)
{
    bench_pwr_req_t req;
    const char *err = NULL;
    int rc;

    if (argc < 3) {
        bench_pwr_print_states();
        return;
    }
    if (bench_pwr_parse(argc - 2, &argv[2], &req, &err) != 0) {
        printf("bench: pwr: %s\r\n", err);
        return;
    }
    rc = bench_pwr_run(&req);
    if (rc == -2) {
        printf("bench: pwr: another state is still running\r\n");
    } else if (rc == -3) {
        printf("bench: pwr: the state did not end in time\r\n");
    }
}

static int cmd_bench(int argc, char **argv)
{
    if (argc < 2 || strcmp(argv[1], "info") == 0) {
        print_info();
    } else if (strcmp(argv[1], "join") == 0) {
        cmd_join(argc, argv);
    } else if (strcmp(argv[1], "leave") == 0) {
        printf("bench: %s\r\n", bench_wifi_leave(BENCH_LEAVE_TIMEOUT_MS) == 0 ? "link down" : "leave timed out");
    } else if (strcmp(argv[1], "pwr") == 0) {
        cmd_pwr(argc, argv);
    } else if (strcmp(argv[1], "help") == 0) {
        print_help();
    } else {
        printf("bench: unknown command %s\r\n", argv[1]);
        print_help();
    }
    return 0;
}
SHELL_CMD_EXPORT_ALIAS(cmd_bench, bench, IPRO6M EVK bench: info join leave pwr help);
