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

#include <generated/autoconf.h>
#include "ipro_vendor_ids.h"
#include "drv_glb.h"
#include "usbd_core.h"
#include "usbd_video.h"
#include "pic_data.h"
#include "FreeRTOS.h"
#include "task.h"
#include "shell.h"
#include "hal_common.h"

#include "semphr.h"
#include "usbd_event_common.h"
#include "compiler/common.h"

#define VIDEO_IN_EP 0x81

static SemaphoreHandle_t tx_done_sem = NULL;
static struct usbd_interface intf0;
static struct usbd_interface intf1;

ATTR_PSRAM_SECTION USB_MEM_ALIGNX uint8_t packet_buffer[10 * 1024];

#ifdef CONFIG_MM_SUPPORT
#ifdef CONFIG_LINK_FLASH
static uint8_t *mm_packet_buffer = 0;
static uint32_t mm_packet_buffer_size = 256*1024;
#else
USB_NOCACHE_RAM_SECTION USB_MEM_ALIGNX uint8_t mm_packet_buffer[256 * 1024];
#endif
#endif

#define MAX_PAYLOAD_SIZE  1020
#define VIDEO_PACKET_SIZE (unsigned int)(((MAX_PAYLOAD_SIZE / 1)) | (0x00 << 11))

#define WIDTH  (unsigned int)(640)
#define HEIGHT (unsigned int)(480)

#define CAM_FPS        (30)
#define INTERVAL       (unsigned long)(10000000 / CAM_FPS)
#define MIN_BIT_RATE   (unsigned long)(WIDTH * HEIGHT * 16 * CAM_FPS) //16 bit
#define MAX_BIT_RATE   (unsigned long)(WIDTH * HEIGHT * 16 * CAM_FPS)
#define MAX_FRAME_SIZE (unsigned long)(WIDTH * HEIGHT * 2)

#define USB_VIDEO_DESC_SIZ (unsigned long)(9 +  \
                                           8 +  \
                                           9 +  \
                                           13 + \
                                           18 + \
                                           9 +  \
                                           12 + \
                                           9 +  \
                                           14 + \
                                           11 + \
                                           30 + \
                                           9 +  \
                                           7)

#define VC_TERMINAL_SIZ (unsigned int)(13 + 18 + 12 + 9)
#define VS_HEADER_SIZ   (unsigned int)(13 + 1 + 11 + 30)

#define USBD_VID           IPRO_USB_VID
#define USBD_PID           0xffff
#define USBD_MAX_POWER     100
#define USBD_LANGID_STRING 1033

const uint8_t video_descriptor[] = {
    USB_DEVICE_DESCRIPTOR_INIT(USB_2_0, 0xef, 0x02, 0x01, USBD_VID, USBD_PID, 0x0001, 0x01),
    USB_CONFIG_DESCRIPTOR_INIT(USB_VIDEO_DESC_SIZ, 0x02, 0x01, USB_CONFIG_BUS_POWERED, USBD_MAX_POWER),
    VIDEO_VC_DESCRIPTOR_INIT(0x00, 0, 0x0100, VC_TERMINAL_SIZ, 48000000, 0x02),
    VIDEO_VS_DESCRIPTOR_INIT(0x01, 0x00, 0x00),
    VIDEO_VS_HEADER_DESCRIPTOR_INIT(0x01, VS_HEADER_SIZ, VIDEO_IN_EP, 0x00),
    VIDEO_VS_FORMAT_MJPEG_DESCRIPTOR_INIT(0x01, 0x01),
    VIDEO_VS_FRAME_MJPEG_DESCRIPTOR_INIT(0x01, WIDTH, HEIGHT, MIN_BIT_RATE, MAX_BIT_RATE, MAX_FRAME_SIZE, DBVAL(INTERVAL), 0x01, DBVAL(INTERVAL)),
    VIDEO_VS_DESCRIPTOR_INIT(0x01, 0x01, 0x01),
    /* 1.2.2.2 Standard VideoStream Isochronous Video Data Endpoint Descriptor */
    0x07,                         /* bLength */
    USB_DESCRIPTOR_TYPE_ENDPOINT, /* bDescriptorType: ENDPOINT */
    0x81,                         /* bEndpointAddress: IN endpoint 2 */
    0x01,                         /* bmAttributes: Isochronous transfer type. Asynchronous synchronization type. */
    WBVAL(VIDEO_PACKET_SIZE),     /* wMaxPacketSize */
    0x01,                         /* bInterval: One frame interval */

    ///////////////////////////////////////
    /// string0 descriptor
    ///////////////////////////////////////
    USB_LANGID_INIT(USBD_LANGID_STRING),
    ///////////////////////////////////////
    /// string1 descriptor
    ///////////////////////////////////////
    0x1C,                       /* bLength */
    USB_DESCRIPTOR_TYPE_STRING, /* bDescriptorType */
    'I', 0x00,                  /* wcChar0 */
    'N', 0x00,                  /* wcChar1 */
    'T', 0x00,                  /* wcChar2 */
    'E', 0x00,                  /* wcChar3 */
    'L', 0x00,                  /* wcChar4 */
    'P', 0x00,                  /* wcChar5 */
    'R', 0x00,                  /* wcChar6 */
    'O', 0x00,                  /* wcChar7 */
    ' ', 0x00,                  /* wcChar8 */
    'I', 0x00,                  /* wcChar9 */
    'N', 0x00,                  /* wcChar10 */
    'C', 0x00,                  /* wcChar11 */
    '.', 0x00,                  /* wcChar12 */
    ///////////////////////////////////////
    /// string2 descriptor
    ///////////////////////////////////////
    0x26,                       /* bLength */
    USB_DESCRIPTOR_TYPE_STRING, /* bDescriptorType */
    'C', 0x00,                  /* wcChar0 */
    'h', 0x00,                  /* wcChar1 */
    'e', 0x00,                  /* wcChar2 */
    'r', 0x00,                  /* wcChar3 */
    'r', 0x00,                  /* wcChar4 */
    'y', 0x00,                  /* wcChar5 */
    'U', 0x00,                  /* wcChar6 */
    'S', 0x00,                  /* wcChar7 */
    'B', 0x00,                  /* wcChar8 */
    ' ', 0x00,                  /* wcChar9 */
    'U', 0x00,                  /* wcChar10 */
    'V', 0x00,                  /* wcChar11 */
    'C', 0x00,                  /* wcChar12 */
    ' ', 0x00,                  /* wcChar13 */
    'D', 0x00,                  /* wcChar14 */
    'E', 0x00,                  /* wcChar15 */
    'M', 0x00,                  /* wcChar16 */
    'O', 0x00,                  /* wcChar17 */
    ///////////////////////////////////////
    /// string3 descriptor
    ///////////////////////////////////////
    0x16,                       /* bLength */
    USB_DESCRIPTOR_TYPE_STRING, /* bDescriptorType */
    '2', 0x00,                  /* wcChar0 */
    '0', 0x00,                  /* wcChar1 */
    '2', 0x00,                  /* wcChar2 */
    '1', 0x00,                  /* wcChar3 */
    '0', 0x00,                  /* wcChar4 */
    '3', 0x00,                  /* wcChar5 */
    '1', 0x00,                  /* wcChar6 */
    '0', 0x00,                  /* wcChar7 */
    '0', 0x00,                  /* wcChar8 */
    '0', 0x00,                  /* wcChar9 */
#ifdef CONFIG_USB_HS
    ///////////////////////////////////////
    /// device qualifier descriptor
    ///////////////////////////////////////
    0x0a,
    USB_DESCRIPTOR_TYPE_DEVICE_QUALIFIER,
    0x00,
    0x02,
    0x00,
    0x00,
    0x00,
    0x40,
    0x01,
    0x00,
#endif
    0x00
};

static void uvc_event_handler(uint8_t event)
{
    switch (event) {
        case USBD_EVENT_RESET:
            break;
        case USBD_EVENT_CONNECTED:
            break;
        case USBD_EVENT_DISCONNECTED:
            break;
        case USBD_EVENT_RESUME:
            break;
        case USBD_EVENT_SUSPEND:
            break;
        case USBD_EVENT_CONFIGURED:
            break;
        case USBD_EVENT_SET_REMOTE_WAKEUP:
            break;
        case USBD_EVENT_CLR_REMOTE_WAKEUP:
            break;

        default:
            break;
    }
}

static volatile bool tx_flag = 0;
static volatile bool iso_tx_busy = false;

void usbd_video_open(uint8_t intf)
{
    tx_flag = 1;
    USB_LOG_RAW("OPEN\r\n");
    iso_tx_busy = false;
}
void usbd_video_close(uint8_t intf)
{
    USB_LOG_RAW("CLOSE\r\n");
    tx_flag = 0;
    iso_tx_busy = false;
}

/* USB ISR: the vDMA finished one usbd_ep_start_write(). */
void usbd_video_iso_callback(uint8_t ep, uint32_t nbytes)
{
    BaseType_t woken = pdFALSE;

    //USB_LOG_RAW("actual in len:%ld\r\n", nbytes);
    iso_tx_busy = false;
    if (tx_done_sem != NULL) {
        xSemaphoreGiveFromISR(tx_done_sem, &woken);
        portYIELD_FROM_ISR(woken);
    }
}

static struct usbd_endpoint video_in_ep = {
    .ep_cb = usbd_video_iso_callback,
    .ep_addr = VIDEO_IN_EP
};

/*
 * IPRO6: usbd_ep_start_write() hands the whole payload buffer to the USB vDMA, which splits it into
 * wMaxPacketSize packets and reports completion through usbd_video_iso_callback(). The IPRO7 USB
 * driver instead needs a DMA channel feeding the EP FIFO (usbd_ep_enable_dma_tx /
 * usbd_ep_get_tx_fifo_addr / usbd_ep_trigger_ready), which the IPRO6 driver does not provide.
 */
static void usb_video_tx_init(void)
{
    if (tx_done_sem == NULL) {
        tx_done_sem = xSemaphoreCreateBinary();
    }
}

/* Start one transfer; does not wait for it. */
static int usb_video_write(const uint8_t *data, uint32_t len)
{
    int ret;

    L1C_DCACHE_CLEAN_RANGE((unsigned long)data, len);
    (void)xSemaphoreTake(tx_done_sem, 0); /* drop a stale completion */
    iso_tx_busy = true;
    ret = usbd_ep_start_write(VIDEO_IN_EP, data, len);
    if (ret != 0) {
        iso_tx_busy = false;
    }

    return ret;
}

void vdo_start_proc(void *arg)
{
    uint32_t out_len;
    //int ret;

    usb_video_tx_init();

    memset(packet_buffer, 0, 10 * 1024);

    while (1) {
        if (tx_flag) {
            usbd_video_mjpeg_payload_fill((uint8_t *)jpeg_data, sizeof(jpeg_data), packet_buffer, &out_len);

            if (usb_video_write(packet_buffer, out_len) == 0) {
                if (xSemaphoreTake(tx_done_sem, pdMS_TO_TICKS(100)) != pdTRUE) {
                    iso_tx_busy = false; /* host stopped polling: try again */
                }
            } else {
                vTaskDelay(pdMS_TO_TICKS(1));
            }
        } else {
            vTaskDelay(pdMS_TO_TICKS(10));
        }
    }
    vTaskDelete(NULL);
}

static struct usbd_interface intf0;
static struct usbd_interface intf1;

int cmd_vdo_init(int argc, char **argv)
{
    usbd_deinitialize();

    usbd_desc_register(video_descriptor);
    usbd_add_interface(usbd_video_init_intf(&intf0, INTERVAL, MAX_FRAME_SIZE, MAX_PAYLOAD_SIZE));
    usbd_add_interface(usbd_video_init_intf(&intf1, INTERVAL, MAX_FRAME_SIZE, MAX_PAYLOAD_SIZE));
    usbd_add_endpoint(&video_in_ep);
    usbd_event_register_callback(uvc_event_handler);

    usbd_initialize();
    xTaskCreate(vdo_start_proc, "uvc", 1024, NULL, 10, NULL);

    return 0;
}
SHELL_CMD_EXPORT_ALIAS(cmd_vdo_init, usbd_vdo_init, USBD MJPEG Test);

#ifdef CONFIG_MM_SUPPORT
void stream_send_jpg(uint32_t addr, uint32_t size)
{
    uint32_t out_len;

    if (tx_flag && !iso_tx_busy) {
        L1C_DCACHE_CLEAN_INVALID_RANGE((unsigned long)addr, (unsigned long)size);
        usbd_video_mjpeg_payload_fill((uint8_t *)addr, size, mm_packet_buffer, &out_len);
        (void)usb_video_write(mm_packet_buffer, out_len);
    }
}

void stream_uvc_init(void)
{
    usbd_desc_register(video_descriptor);
    usbd_add_interface(usbd_video_init_intf(&intf0, INTERVAL, MAX_FRAME_SIZE, MAX_PAYLOAD_SIZE));
    usbd_add_interface(usbd_video_init_intf(&intf1, INTERVAL, MAX_FRAME_SIZE, MAX_PAYLOAD_SIZE));
    usbd_add_endpoint(&video_in_ep);

    usbd_initialize();

    usb_video_tx_init();

#ifdef CONFIG_LINK_FLASH // in flash, bss section in ocram and this buffer would overflow, use malloc
    mm_packet_buffer = pvPortMalloc(mm_packet_buffer_size);
#endif
    memset(mm_packet_buffer, 0, 256 * 1024);
}
#endif
