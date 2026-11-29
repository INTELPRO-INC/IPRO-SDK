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
 * @file sniffer.h
 * @brief IPRO7 802.15.4 sniffer: promiscuous radio -> binary records on the console UART
 */
#ifndef SNIFFER_H
#define SNIFFER_H

#include <stdbool.h>
#include <stdint.h>

/** Bring up the radio (stopped) and the sender task. Call once from main(). */
int sniffer_init(void);

/** Start capturing on @p channel (11..26); 0 keeps the current channel. */
int sniffer_start(uint8_t channel);

/** Stop capturing; the radio receiver is switched off. */
void sniffer_stop(void);

/** Change the channel, also while capturing. */
int sniffer_set_channel(uint8_t channel);

#endif /* SNIFFER_H */
