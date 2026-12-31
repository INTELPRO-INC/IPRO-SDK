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

/* Host stub: every log line goes through test_log(), which checks the format
 * and keeps the text so the test can prove no credential is ever logged. */
#pragma once
void test_log(const char *tag, const char *format, ...) __attribute__((format(printf, 2, 3)));
#define IPRO_LOGI(tag, ...) test_log(tag, __VA_ARGS__)
#define IPRO_LOGW(tag, ...) test_log(tag, __VA_ARGS__)
#define IPRO_LOGE(tag, ...) test_log(tag, __VA_ARGS__)
