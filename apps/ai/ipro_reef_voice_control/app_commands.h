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
 * @file app_commands.h
 * @brief The application's command handlers (app_commands.c).
 */
#ifndef APP_COMMANDS_H
#define APP_COMMANDS_H

#include "voice.h"

int app_commands_init(void);

/* voice_cb_t.on_command: finds the tool's handler and runs it. */
void app_on_command(const voice_command_t *cmd);

#endif /* APP_COMMANDS_H */
