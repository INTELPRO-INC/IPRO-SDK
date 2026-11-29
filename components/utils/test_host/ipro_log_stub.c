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

/* The parts of ipro_log.c the host test needs: no RTOS, every level on. */
#include "ipro_log.h"

bool ipro_log_init(const ipro_log_config_t *config)
{
    (void)config;
    return true;
}

bool ipro_log_level_enabled(ipro_log_level_t level)
{
    return level > IPRO_LOG_LEVEL_NONE && level < IPRO_LOG_LEVEL_MAX;
}
