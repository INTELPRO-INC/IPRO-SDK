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
 * Host test for the eFuse 0x18 decode (evk_info.c, EVK_INFO_HOST_TEST), with the words read on real
 * boards: an unburned IPRO6M sample (QFN40 by mistake) and the IPRO6M EVK after the device-info burn.
 */
#include <stdio.h>
#include <string.h>

#include "evk_info.h"

static int s_fail;

#define CHECK(c, ...)                         \
    do {                                      \
        if (!(c)) {                           \
            printf("FAIL %d: ", __LINE__);    \
            printf(__VA_ARGS__);              \
            printf("\n");                     \
            s_fail++;                         \
        }                                     \
    } while (0)

int main(void)
{
    evk_info_t in;

    /* 2026-11-25 sample, device_info never burned: reads as QFN40, no flash info */
    memset(&in, 0, sizeof(in));
    evk_info_decode(0x00001301u, &in);
    CHECK(in.device_info == 0 && !evk_info_is_ipro6m(&in), "unburned sample is QFN40");
    CHECK(strcmp(evk_info_package_name(in.device_info), "QFN40") == 0, "name QFN40");
    CHECK(strcmp(evk_info_flash_name(in.flash_info), "none") == 0, "flash none");

    /* 2026-11-26 after the burn: 0x08801301 = flash_info 2 (4 MB), device_info 2 (QFN56) */
    evk_info_decode(0x08801301u, &in);
    CHECK(in.word18 == 0x08801301u, "word kept");
    CHECK(in.flash_info == 2 && strcmp(evk_info_flash_name(in.flash_info), "4MB") == 0, "4MB flash");
    CHECK(in.device_info == 2 && evk_info_is_ipro6m(&in), "QFN56");
    CHECK(strcmp(evk_info_package_name(in.device_info), "QFN56") == 0, "name QFN56");
    CHECK(in.chip_rev == 0 && in.psram_info == 0 && strcmp(evk_info_psram_name(0), "none") == 0, "rev 0, no PSRAM");

    /* every field at its maximum */
    evk_info_decode(0xFFC00000u, &in);
    CHECK(in.chip_rev == 7 && in.flash_info == 7 && in.psram_info == 3 && in.device_info == 3, "field masks");
    CHECK(strcmp(evk_info_package_name(3), "?") == 0 && strcmp(evk_info_flash_name(7), "?") == 0, "unknowns");

    printf("%s: info host test\n", s_fail ? "FAILED" : "OK");
    return s_fail != 0;
}
