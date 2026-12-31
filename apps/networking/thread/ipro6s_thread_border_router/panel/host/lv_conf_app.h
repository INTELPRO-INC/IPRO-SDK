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

/* Host preview: the panel's LVGL settings without the target's RAM section. */
#ifndef BR_LV_CONF_APP_HOST_H
#define BR_LV_CONF_APP_HOST_H

#define LV_ATTRIBUTE_LARGE_RAM_ARRAY
#define LV_MEM_SIZE (64 * 1024U)
#include "../lv_conf_app.h"

#endif
