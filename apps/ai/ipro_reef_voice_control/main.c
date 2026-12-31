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
 * @brief IPRO7AI Reef voice control example: wake word, speech recognition and
 *        command understanding on the board, with no network.
 *
 * Say the wake word ("IPRO7" with the default model), then a command of the fan
 * example: 開電扇, 風速三段, 三十分鐘後關電扇, 關電扇. The RGB LED is the fan.
 *
 *   main.c            start-up and the pipeline's callbacks -> LED
 *   app_commands.c    what each command does                  <- edit for your product
 *   voice/            the pipeline (voice.h is its API)
 *   model/            the four model files                    <- replace with your own
 */

#include <stdio.h>

#include <FreeRTOS.h>
#include <task.h>

#include "app_commands.h"
#include "app_led.h"
#include "freertos_app_hooks.h"
#include "voice.h"

#define INIT_STACK_WORDS 1024

static void on_state(voice_state_t state)
{
    switch (state) {
    case VOICE_LISTENING:
        app_led_listening(0);
        break;
    case VOICE_THINKING:
        app_led_thinking();
        break;
    default:
        app_led_idle();
        break;
    }
}

static void on_level(int level)
{
    app_led_listening(level);
}

static void on_wake(void)
{
    printf("[APP] wake word\r\n");
}

static void on_no_command(const char *syllables)
{
    (void)syllables;
    app_led_refused();
}

static const voice_cb_t VOICE_CB = {
    .on_state = on_state,
    .on_level = on_level,
    .on_wake = on_wake,
    .on_command = app_on_command,
    .on_no_command = on_no_command,
};

static void init_task(void *arg)
{
    (void)arg;
    if (app_led_init() != 0) {
        printf("[APP] RGB LED not available\r\n");
    }
    if (app_commands_init() != 0 || voice_init(&VOICE_CB) != 0) {
        printf("[APP] voice control did not start\r\n");
    } else {
        printf("[APP] ready, try: voice help\r\n");
    }
    vTaskDelete(NULL);
}

int main(void)
{
    ipro_platform_init();
    xTaskCreate(init_task, "app_init", INIT_STACK_WORDS, NULL, 6, NULL);
    vTaskStartScheduler();
    for (;;) {
    }
}
