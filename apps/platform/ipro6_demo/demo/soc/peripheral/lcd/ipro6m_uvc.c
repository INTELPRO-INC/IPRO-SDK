/**
 * @file ipro6m_uvc.c
 * @brief `uvc` shell command: the IPRO6M EVK V1.0 OV5640 as a USB camera (UVC, uncompressed YUY2 320x180, 30 fps).
 *
 *   uvc start [bars]   re-enumerate the USB device as "IPRO6M EVK Camera" and stream (bars 1 = OV5640 colour bars)
 *   uvc bars 0|1       colour bars off / on while streaming
 *   uvc stat           frames captured / sent / failed, camera errors
 *
 * USB High-Speed isochronous IN, one 1024-byte payload (2-byte UVC header + 1022 bytes) per microframe. The IPRO6
 * USB vDMA moves one contiguous buffer per usbd_ep_start_write() and splits it into packets itself (as
 * usb_tp_test_template.c streams 48 x 1024 per transfer), so payloads are assembled 16 at a time in two 16 KB
 * ping-pong stages: the CPU fills one while the other is on the wire. There is no room for a full 116 KB copy.
 * Sending starts on the camera's frame-done interrupt; a frame goes out in ~15 ms, the camera rewrites the buffer
 * over ~33 ms from the top, so the reader stays ahead of the writer.
 * (The static-MJPEG UVC example, usb_demo/video_static_mjpeg_template.c, defines usbd_video_open/close too;
 * CMakeLists.txt leaves it out when CONFIG_DEMO_LCD_ILI9341_DBI is set.)
 *
 * While streaming, the USB device is the camera only: the "IPRO Console" CDC port goes away (UART console stays).
 *
 * Copyright (c) 2026 IntelPro team
 * SPDX-License-Identifier: Apache-2.0
 */

#include "lcd.h"

#if defined(LCD_DBI_ILI9341) && defined(CONFIG_CHERRYUSB_DEVICE_VIDEO)

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "shell.h"
#include "FreeRTOS.h"
#include "task.h"
#include "semphr.h"
#include "ipro_vendor_ids.h"
#include "usbd_core.h"
#include "usbd_video.h"
#include "usb_dc.h"
#include "../../usb_demo/usbd_event_common.h"
#include "ipro6m_cam.h"

#define UVC_W            320u
#define UVC_H            180u
#define FRAME_BYTES      (UVC_W * UVC_H * 2u)
#define VIDEO_IN_EP      0x82                                /* EP2 (F2+F3): EP1 stays the old console's */
#define MAX_PAYLOAD      1024u                               /* HS iso, one transaction per microframe */
#define PAYLOAD_DATA     (MAX_PAYLOAD - 2u)
#define STAGE_PAYLOADS   16u                                 /* payloads per usbd_ep_start_write() */
#define STAGE_BYTES      (STAGE_PAYLOADS * MAX_PAYLOAD)
#define PAYLOADS         ((FRAME_BYTES + PAYLOAD_DATA - 1u) / PAYLOAD_DATA)
#define UVC_FPS          30u
#define INTERVAL         (10000000u / UVC_FPS)               /* 100 ns units */
#define BIT_RATE         (UVC_W * UVC_H * 16u * UVC_FPS)

#define FORMAT_DESC_SIZ  27u
#define FRAME_DESC_SIZ   30u
#define VC_TERMINAL_SIZ  (13u + 18u + 12u + 9u)
#define VS_HEADER_SIZ    (13u + 1u + FORMAT_DESC_SIZ + FRAME_DESC_SIZ)
#define VIDEO_DESC_SIZ   (9u + 8u + 9u + 13u + 18u + 9u + 12u + 9u + 14u + FORMAT_DESC_SIZ + FRAME_DESC_SIZ + 9u + 7u)
#define USBD_PID         0x0732                              /* new PID: hosts must not reuse a cached descriptor */

static const uint8_t s_descriptor[] = {
    USB_DEVICE_DESCRIPTOR_INIT(USB_2_0, 0xef, 0x02, 0x01, IPRO_USB_VID, USBD_PID, 0x0001, 0x01),
    USB_CONFIG_DESCRIPTOR_INIT(VIDEO_DESC_SIZ, 0x02, 0x01, USB_CONFIG_BUS_POWERED, 100),
    VIDEO_VC_DESCRIPTOR_INIT(0x00, 0, 0x0100, VC_TERMINAL_SIZ, 48000000, 0x02),
    VIDEO_VS_DESCRIPTOR_INIT(0x01, 0x00, 0x00),
    VIDEO_VS_HEADER_DESCRIPTOR_INIT(0x01, VS_HEADER_SIZ, VIDEO_IN_EP, 0x00),
    /* uncompressed YUY2 format (written out: the SDK macro sets 12 bits per pixel) */
    FORMAT_DESC_SIZ, 0x24, VIDEO_VS_FORMAT_UNCOMPRESSED_DESCRIPTOR_SUBTYPE,
    0x01, 0x01, VIDEO_GUID_YUY2, 0x10, 0x01, 0x00, 0x00, 0x00, 0x00,
    VIDEO_VS_FRAME_UNCOMPRESSED_DESCRIPTOR_INIT(0x01, UVC_W, UVC_H, BIT_RATE, BIT_RATE, FRAME_BYTES, INTERVAL, INTERVAL),
    VIDEO_VS_DESCRIPTOR_INIT(0x01, 0x01, 0x01),
    0x07, USB_DESCRIPTOR_TYPE_ENDPOINT, VIDEO_IN_EP, 0x01, WBVAL(MAX_PAYLOAD), 0x01,
    USB_LANGID_INIT(1033),
    /* 1: manufacturer "INTELPRO INC." */
    0x1C, USB_DESCRIPTOR_TYPE_STRING,
    'I', 0, 'N', 0, 'T', 0, 'E', 0, 'L', 0, 'P', 0, 'R', 0, 'O', 0, ' ', 0, 'I', 0, 'N', 0, 'C', 0, '.', 0,
    /* 2: product "IPRO6M EVK Camera" */
    0x24, USB_DESCRIPTOR_TYPE_STRING,
    'I', 0, 'P', 0, 'R', 0, 'O', 0, '6', 0, 'M', 0, ' ', 0, 'E', 0, 'V', 0, 'K', 0, ' ', 0,
    'C', 0, 'a', 0, 'm', 0, 'e', 0, 'r', 0, 'a', 0,
    /* 3: serial "CAM0001" */
    0x10, USB_DESCRIPTOR_TYPE_STRING,
    'C', 0, 'A', 0, 'M', 0, '0', 0, '0', 0, '0', 0, '1', 0,
    0x00
};

static volatile bool s_streaming;
static volatile uint32_t s_cam_frames, s_sent, s_failed, s_skipped;
static volatile uint32_t s_last_nbytes, s_short, s_short_bytes, s_send_ms_last, s_send_ms_max;
static SemaphoreHandle_t s_frame_sem, s_dma_done;
static uint8_t *s_frame;
static TaskHandle_t s_task;

static struct usbd_interface s_vc_intf, s_vs_intf;

void usbd_video_open(uint8_t intf)
{
    (void)intf;
    s_streaming = true;
}

void usbd_video_close(uint8_t intf)
{
    (void)intf;
    s_streaming = false;
}

static void video_ep_cb_isr(void);

static volatile uint32_t s_zlp_events;

/* USB ISR: vDMA done for one usbd_ep_start_write(). Until drv_usb_cherryusb.c was fixed (2026-11-26) the
 * IPRO6 port also reported every automatic isochronous zero-length packet (TX0BYTE: the host polled an empty
 * FIFO, e.g. between frames) as a 0-byte IN completion; taken as ours, the next frame's first stage looked
 * finished at once and was cut off by the second (16 KB lost per frame, green band + flicker on the host).
 * We never send a ZLP, so a 0-byte completion is still ignored; `uvc stat` counts them and should show 0. */
static void video_ep_cb(uint8_t ep, uint32_t nbytes)
{
    (void)ep;
    if (nbytes == 0) {
        s_zlp_events++;
        return;
    }
    s_last_nbytes = nbytes;
    video_ep_cb_isr();
}

static struct usbd_endpoint s_video_ep = { .ep_cb = video_ep_cb, .ep_addr = VIDEO_IN_EP };

static void uvc_event(uint8_t event)
{
    if (event == USBD_EVENT_RESET || event == USBD_EVENT_DISCONNECTED) {
        s_streaming = false;
    }
}

/* ---- payload staging and the isochronous writes ---- */

static uint8_t *s_stage[2];

static void video_ep_cb_isr(void)
{
    BaseType_t woken = pdFALSE;
    xSemaphoreGiveFromISR(s_dma_done, &woken);
    portYIELD_FROM_ISR(woken);
}

/* Payloads [first, first + count) of the frame into stage; returns the byte count. */
static uint32_t fill_stage(uint8_t *stage, uint32_t first, uint32_t count, uint8_t fid)
{
    uint8_t *o = stage;

    for (uint32_t i = first; i < first + count; i++) {
        const uint32_t off = i * PAYLOAD_DATA;
        const uint32_t n = (FRAME_BYTES - off) < PAYLOAD_DATA ? (FRAME_BYTES - off) : PAYLOAD_DATA;
        o[0] = 0x02;                                                         /* bHeaderLength */
        o[1] = (uint8_t)(0x80u | fid | (i == PAYLOADS - 1u ? 0x02u : 0u));  /* EOH | FID | EOF */
        memcpy(o + 2, s_frame + off, n);
        o += 2 + n;
    }
    L1C_DCACHE_CLEAN_RANGE((unsigned long)stage, (uint32_t)(o - stage));
    return (uint32_t)(o - stage);
}

static int wait_sent(uint32_t requested)
{
    if (xSemaphoreTake(s_dma_done, pdMS_TO_TICKS(100)) != pdTRUE) {
        return -1;
    }
    if (s_last_nbytes != requested) {
        s_short++;
        s_short_bytes += requested - s_last_nbytes;
    }
    return 0;
}

static int send_frame(uint8_t fid)
{
    uint32_t next = 0, idx = 0, prev_len;
    uint32_t len = fill_stage(s_stage[0], 0, STAGE_PAYLOADS, fid);

    (void)xSemaphoreTake(s_dma_done, 0); /* drop any stale completion */

    next = STAGE_PAYLOADS;
    if (usbd_ep_start_write(VIDEO_IN_EP, s_stage[0], len) != 0) {
        return -1;
    }
    while (next < PAYLOADS) {
        const uint32_t cnt = (PAYLOADS - next) < STAGE_PAYLOADS ? (PAYLOADS - next) : STAGE_PAYLOADS;
        idx ^= 1u;
        prev_len = len;
        len = fill_stage(s_stage[idx], next, cnt, fid);   /* fill while the other stage is on the wire */
        next += cnt;
        if (wait_sent(prev_len) != 0 || !s_streaming) {
            return -1;
        }
        if (usbd_ep_start_write(VIDEO_IN_EP, s_stage[idx], len) != 0) {
            return -1;
        }
    }
    return wait_sent(len);
}

/* ---- camera frame -> USB ---- */

static void frame_hook(void) /* CAM ISR */
{
    BaseType_t woken = pdFALSE;
    xSemaphoreGiveFromISR(s_frame_sem, &woken);
    portYIELD_FROM_ISR(woken);
}

static void uvc_task(void *arg)
{
    uint8_t fid = 0;

    (void)arg;
    for (;;) {
        if (xSemaphoreTake(s_frame_sem, pdMS_TO_TICKS(500)) != pdTRUE) {
            continue;
        }
        if (++s_cam_frames == 1) {
            ipro6m_cam_after_first_frame();
        }
        if (!s_streaming) {
            s_skipped++;
            continue;
        }
        const TickType_t t0 = xTaskGetTickCount();
        const int rc = send_frame(fid);
        const uint32_t ms = (uint32_t)((xTaskGetTickCount() - t0) * portTICK_PERIOD_MS);
        s_send_ms_last = ms;
        if (ms > s_send_ms_max) {
            s_send_ms_max = ms;
        }
        if (rc == 0) {
            s_sent++;
        } else {
            s_failed++;
        }
        fid ^= 1u;
    }
}

static int usb_up(void)
{
    s_frame_sem = xSemaphoreCreateBinary();
    s_dma_done = xSemaphoreCreateBinary();
    if (s_frame_sem == NULL || s_dma_done == NULL) {
        return -1;
    }
    usbd_event_handler(USBD_EVENT_RESET);  /* the boot-time USB console (still the registered callback) stops writing */
    usbd_deinitialize();
    vTaskDelay(pdMS_TO_TICKS(300)); /* let the host see the old device leave */
    usbd_desc_register(s_descriptor);
    usbd_add_interface(usbd_video_init_intf(&s_vc_intf, INTERVAL, FRAME_BYTES, MAX_PAYLOAD));
    usbd_add_interface(usbd_video_init_intf(&s_vs_intf, INTERVAL, FRAME_BYTES, MAX_PAYLOAD));
    usbd_add_endpoint(&s_video_ep);
    usbd_event_register_callback(uvc_event);
    usbd_initialize();
    return 0;
}

static int uvc_start(uint8_t bars)
{
    const ipro6m_snap_opt_t o = {
        .mult = 35, .pol = 0x21, .bars = bars, .hal_hlow = 0, .hal_vlow = 0,
        .cam_mhz = 80, .pclk_div = 4, .tg_pct = 400,   /* the 30 fps setting measured with `cam5640 snap` */
    };

    if (s_task != NULL) {
        printf("[uvc] already running (reset the board to restart)\r\n");
        return -1;
    }
    s_frame = pvPortMalloc(FRAME_BYTES);
    s_stage[0] = pvPortMalloc(STAGE_BYTES);
    s_stage[1] = pvPortMalloc(STAGE_BYTES);
    if (s_frame == NULL || s_stage[0] == NULL || s_stage[1] == NULL) {
        printf("[uvc] no memory for the %u-byte frame + 2 x %u-byte stages\r\n", (unsigned)FRAME_BYTES,
               (unsigned)STAGE_BYTES);
        return -1;
    }
    memset(s_frame, 0x80, FRAME_BYTES);
    L1C_DCACHE_CLEAN_RANGE((unsigned long)s_frame, FRAME_BYTES);
    if (usb_up() != 0 || xTaskCreate(uvc_task, "uvc", 1024, NULL, 12, &s_task) != pdPASS) {
        printf("[uvc] USB / task setup failed\r\n");
        return -1;
    }
    if (ipro6m_cam_stream_start(&o, s_frame, frame_hook) != 0) {
        printf("[uvc] camera start failed\r\n");
        return -1;
    }
    printf("[uvc] USB camera \"IPRO6M EVK Camera\" %ux%u YUY2 %u fps, %u payloads/frame; open it on the host "
           "(QuickTime / Photo Booth). USB console replaced while streaming; UART console stays.\r\n",
           (unsigned)UVC_W, (unsigned)UVC_H, (unsigned)UVC_FPS, (unsigned)PAYLOADS);
    return 0;
}

static int cmd_uvc(int argc, char **argv)
{
    if (argc >= 2 && strcmp(argv[1], "start") == 0) {
        uvc_start(argc > 2 ? (uint8_t)atoi(argv[2]) : 0);
    } else if (argc >= 3 && strcmp(argv[1], "bars") == 0) {
        int rc = ipro6m_sccb_wr16(0x503d, atoi(argv[2]) ? 0x80 : 0x00);   /* OV5640 colour-bar test pattern */
        printf("[uvc] colour bars %s (%d)\r\n", atoi(argv[2]) ? "on" : "off", rc);
    } else if (argc >= 2 && strcmp(argv[1], "stat") == 0) {
        uint32_t frames = 0, errors = 0;
        ipro6m_cam_stats(&frames, &errors);
        printf("[uvc] host streaming %d; camera frames %lu (errors %lu); handled %lu, sent %lu, failed %lu, "
               "skipped (host not streaming) %lu\r\n", s_streaming, (unsigned long)frames, (unsigned long)errors,
               (unsigned long)s_cam_frames, (unsigned long)s_sent, (unsigned long)s_failed, (unsigned long)s_skipped);
        printf("[uvc] short transfers %lu (%lu bytes missing), last completion %lu bytes, ZLP events ignored %lu; "
               "send time last %lu ms, max %lu ms\r\n",
               (unsigned long)s_short, (unsigned long)s_short_bytes, (unsigned long)s_last_nbytes, (unsigned long)s_zlp_events,
               (unsigned long)s_send_ms_last, (unsigned long)s_send_ms_max);
    } else {
        printf("usage: uvc start [bars] | uvc bars 0|1 | uvc stat\r\n");
    }
    return 0;
}

SHELL_CMD_EXPORT_ALIAS(cmd_uvc, uvc, IPRO6M EVK USB camera: uvc start [bars] | uvc bars 0/1 | uvc stat);

#endif /* LCD_DBI_ILI9341 && CONFIG_CHERRYUSB_DEVICE_VIDEO */
