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
 * @file bench_app.h
 * @brief Name, version and fixed settings of the IPRO6M EVK bench firmware.
 */
#ifndef BENCH_APP_H
#define BENCH_APP_H

#define BENCH_FW_NAME    "IPRO6M EVK bench firmware"
#define BENCH_FW_VERSION "1.0.0"

/* The IPRO6M EVK has no 32.768 kHz crystal (.config: CONFIG_LP_FORCE_RC32K=y). */
#define BENCH_SLEEP_CLOCK "RC32K"

/** Prints the banner and "bench: boot reason <reason>". */
void bench_app_banner(void);

#endif /* BENCH_APP_H */
