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
 * @file app_commands.c
 * @brief What each voice command does. THIS IS THE FILE TO EDIT FOR YOUR PRODUCT.
 *
 * The command model in model/commands.iplz was trained from the command-set YAML
 * examples/minimal_fan.yaml of the IPRO7AI Voice Training Kit. Every tool of that
 * YAML has one handler below; a handler receives the arguments by the names the
 * YAML gives them. To change the commands:
 *
 *   1. write your own YAML and train it (notebook 03_command_set)
 *   2. copy commands.iplz and commands_lm.slz into model/
 *   3. replace the handlers and the table at the end of this file
 *
 * The handlers run in the voice pipeline's task: keep them short. Here the "fan"
 * is the Reef's RGB LED (app_led.c); in a product this is where you drive the
 * motor, send the IR code, publish the message.
 */

#include <stdio.h>
#include <string.h>

#include <FreeRTOS.h>
#include <timers.h>

#include "app_commands.h"
#include "app_led.h"

static bool s_on;
static int s_speed = 1;
static TimerHandle_t s_off_timer;

/* The argument called `name`, or NULL. */
static const voice_arg_t *arg(const voice_command_t *cmd, const char *name)
{
    for (int i = 0; i < cmd->n_args; i++) {
        if (!strcmp(cmd->args[i].name, name)) {
            return &cmd->args[i];
        }
    }
    return NULL;
}

/* fan_power(action = on | off) */
static void fan_power(const voice_command_t *cmd)
{
    const voice_arg_t *action = arg(cmd, "action");
    if (!action || !action->word) {
        return;
    }
    s_on = !strcmp(action->word, "on");
    if (!s_on) {
        (void)xTimerStop(s_off_timer, 0);
    }
    printf("[FAN] %s\r\n", s_on ? "on" : "off");
}

/* fan_speed(speed = 1..5) */
static void fan_speed(const voice_command_t *cmd)
{
    const voice_arg_t *speed = arg(cmd, "speed");
    if (!speed) {
        return;
    }
    if (speed->out_of_range) {              /* "speed eight": heard, but the fan has five */
        printf("[FAN] speed %d is not available (1 to 5)\r\n", speed->value);
        return;
    }
    s_speed = speed->value;
    s_on = true;
    printf("[FAN] speed %d\r\n", s_speed);
}

static void off_timer_cb(TimerHandle_t t)
{
    (void)t;
    s_on = false;
    printf("[FAN] timer: off\r\n");
    app_led_fan(s_on, s_speed);
}

/* fan_timer(minutes = 1..120) */
static void fan_timer(const voice_command_t *cmd)
{
    const voice_arg_t *minutes = arg(cmd, "minutes");
    if (!minutes) {
        return;
    }
    if (minutes->out_of_range) {
        printf("[FAN] a timer of %d minutes is not available (1 to 120)\r\n", minutes->value);
        return;
    }
    (void)xTimerChangePeriod(s_off_timer, pdMS_TO_TICKS((uint32_t)minutes->value * 60u * 1000u), 0);
    printf("[FAN] off in %d minutes\r\n", minutes->value);
}

/* One line per tool of the command-set YAML. */
static const struct {
    const char *tool;
    void (*handler)(const voice_command_t *cmd);
} COMMANDS[] = {
    {"fan_power", fan_power},
    {"fan_speed", fan_speed},
    {"fan_timer", fan_timer},
};

int app_commands_init(void)
{
    s_off_timer = xTimerCreate("fan_off", pdMS_TO_TICKS(60000), pdFALSE, NULL, off_timer_cb);
    return s_off_timer ? 0 : -1;
}

void app_on_command(const voice_command_t *cmd)
{
    for (size_t i = 0; i < sizeof COMMANDS / sizeof COMMANDS[0]; i++) {
        if (!strcmp(cmd->tool, COMMANDS[i].tool)) {
            COMMANDS[i].handler(cmd);
            app_led_fan(s_on, s_speed);
            return;
        }
    }
    printf("[APP] no handler for \"%s\": add it to COMMANDS in app_commands.c\r\n", cmd->tool);
}
