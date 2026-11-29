/**
 * @file uac_mic.c
 * @brief USB Audio Class microphone — the board enumerates as a 16 kHz
 *        mic so a PC can record the PDM capture directly.
 *
 * Ported from apps/platform/ipro7_demo/demo/soc/usb_demo/uac_v1_template.c.
 * The descriptor block is kept byte-identical to that proven template; only
 * the audio source, the DMA channel and the shell surface are adapted:
 *
 *   - Source: the template drove its own hal_auadc_*_init(). This app already
 *     configures PDM once at boot and re-initialising breaks the shared DMA,
 *     so the stream buffer is instead fed from main.c's existing capture ISR
 *     via uac_mic_feed_frame_isr() — the same hook pattern as spk_ai and
 *     dac_test.
 *   - DMA: the template hardcoded DMA0_CH1, which now collides with the DAC.
 *     With CONFIG_DMA_CHANNEL_ALLOCATOR the channel is requested at runtime.
 *
 * The speaker (OUT) half of the template is left in place so the descriptors
 * stay untouched; incoming packets are read into a scratch buffer and
 * discarded. Wiring it to the DAC would be a separate change.
 *
 * USB interrupt context: cherryusb calls the event handler and
 * usbd_audio_open()/usbd_audio_close() from the USB interrupt. This app logs
 * through a mutex (CONFIG_LOG_USE_MUTEX), so those callbacks only record what
 * happened; the uac task logs it and starts or stops the capture.
 *
 * Shell: uac on | off | stat
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <FreeRTOS.h>
#include "ipro_vendor_ids.h"
#include <task.h>
#include <semphr.h>
#include <stream_buffer.h>
#include <stdbool.h>
#include <string.h>
#include "shell.h"
#include <hal_dma.h>
#include <hal_gpio.h>
#include <hal_auadc.h>
#include "usbd_core.h"
#include "usbd_audio.h"
#include "usbd_event_common.h"
#include "ipro_log.h"

/* Implemented in bsp/drivers/ipro7_soc/std_drv/src/drv_usb_v1.c but not
 * exposed in a header — a plain register read of the VBUS detect bit. */
extern bool drv_usb_vbus_present(void);

#define TAG "UAC_MIC"

#define USBD_VID           IPRO_USB_VID
#define USBD_PID           0x0702    /* 0x0701 is the ipro7_demo template */
#define USBD_MAX_POWER     100
#define USBD_LANGID_STRING 1033

#ifdef CONFIG_USB_HS
#define EP_INTERVAL 0x04
#else
#define EP_INTERVAL 0x01
#endif

#define AUDIO_IN_EP  0x81
#define AUDIO_OUT_EP 0x02

#define AUDIO_IN_FU_ID  0x02
#define AUDIO_OUT_FU_ID 0x05

/* AUDIO Class Config */
#define AUDIO_SPEAKER_FREQ            16000U
#define AUDIO_SPEAKER_FRAME_SIZE_BYTE 2u
#define AUDIO_SPEAKER_RESOLUTION_BIT  16u
#define AUDIO_MIC_FREQ                16000U
#define AUDIO_MIC_FRAME_SIZE_BYTE     2u
#define AUDIO_MIC_RESOLUTION_BIT      16u

#define AUDIO_SAMPLE_FREQ(frq) (uint8_t)(frq), (uint8_t)((frq >> 8)), (uint8_t)((frq >> 16))

/* AudioFreq * DataSize (2 bytes) * NumChannels (Stereo: 2) */
#define AUDIO_OUT_PACKET ((uint32_t)((AUDIO_SPEAKER_FREQ * AUDIO_SPEAKER_FRAME_SIZE_BYTE * 2) / 1000))
/* 16bit(2 Bytes) 双声道(Stereo:2) */
#define AUDIO_IN_PACKET ((uint32_t)((AUDIO_MIC_FREQ * AUDIO_MIC_FRAME_SIZE_BYTE * 2) / 1000))

#define USB_AUDIO_CONFIG_DESC_SIZ (unsigned long)(9 +                                       \
                                                  AUDIO_AC_DESCRIPTOR_INIT_LEN(2) +         \
                                                  AUDIO_SIZEOF_AC_INPUT_TERMINAL_DESC +     \
                                                  AUDIO_SIZEOF_AC_FEATURE_UNIT_DESC(2, 1) + \
                                                  AUDIO_SIZEOF_AC_OUTPUT_TERMINAL_DESC +    \
                                                  AUDIO_SIZEOF_AC_INPUT_TERMINAL_DESC +     \
                                                  AUDIO_SIZEOF_AC_FEATURE_UNIT_DESC(2, 1) + \
                                                  AUDIO_SIZEOF_AC_OUTPUT_TERMINAL_DESC +    \
                                                  AUDIO_AS_DESCRIPTOR_INIT_LEN(1) +         \
                                                  AUDIO_AS_DESCRIPTOR_INIT_LEN(1))

#define AUDIO_AC_SIZ (AUDIO_SIZEOF_AC_HEADER_DESC(2) +          \
                      AUDIO_SIZEOF_AC_INPUT_TERMINAL_DESC +     \
                      AUDIO_SIZEOF_AC_FEATURE_UNIT_DESC(2, 1) + \
                      AUDIO_SIZEOF_AC_OUTPUT_TERMINAL_DESC +    \
                      AUDIO_SIZEOF_AC_INPUT_TERMINAL_DESC +     \
                      AUDIO_SIZEOF_AC_FEATURE_UNIT_DESC(2, 1) + \
                      AUDIO_SIZEOF_AC_OUTPUT_TERMINAL_DESC)

const uint8_t audio_v1_descriptor[] = {
    USB_DEVICE_DESCRIPTOR_INIT(USB_2_0, 0xef, 0x02, 0x01, USBD_VID, USBD_PID, 0x0001, 0x01),
    USB_CONFIG_DESCRIPTOR_INIT(USB_AUDIO_CONFIG_DESC_SIZ, 0x03, 0x01, USB_CONFIG_BUS_POWERED, USBD_MAX_POWER),
    AUDIO_AC_DESCRIPTOR_INIT(0x00, 0x03, AUDIO_AC_SIZ, 0x00, 0x01, 0x02),
    AUDIO_AC_INPUT_TERMINAL_DESCRIPTOR_INIT(0x01, AUDIO_INTERM_MIC, 0x02, 0x0003),
    AUDIO_AC_FEATURE_UNIT_DESCRIPTOR_INIT(0x02, 0x01, 0x01, 0x03, 0x00, 0x00),
    AUDIO_AC_OUTPUT_TERMINAL_DESCRIPTOR_INIT(0x03, AUDIO_TERMINAL_STREAMING, 0x02),
    AUDIO_AC_INPUT_TERMINAL_DESCRIPTOR_INIT(0x04, AUDIO_TERMINAL_STREAMING, 0x02, 0x0003),
    AUDIO_AC_FEATURE_UNIT_DESCRIPTOR_INIT(0x05, 0x04, 0x01, 0x03, 0x00, 0x00),
    AUDIO_AC_OUTPUT_TERMINAL_DESCRIPTOR_INIT(0x06, AUDIO_OUTTERM_SPEAKER, 0x05),
    AUDIO_AS_DESCRIPTOR_INIT(0x01, 0x04, 0x02, AUDIO_SPEAKER_FRAME_SIZE_BYTE, AUDIO_SPEAKER_RESOLUTION_BIT, AUDIO_OUT_EP, 0x09, AUDIO_OUT_PACKET,
                             EP_INTERVAL, AUDIO_SAMPLE_FREQ_3B(AUDIO_SPEAKER_FREQ)),
    AUDIO_AS_DESCRIPTOR_INIT(0x02, 0x03, 0x02, AUDIO_MIC_FRAME_SIZE_BYTE, AUDIO_MIC_RESOLUTION_BIT, AUDIO_IN_EP, 0x05, AUDIO_IN_PACKET,
                             EP_INTERVAL, AUDIO_SAMPLE_FREQ_3B(AUDIO_MIC_FREQ)),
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
    'A', 0x00,                  /* wcChar11 */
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
    '1', 0x00,                  /* wcChar9 */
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

USB_NOCACHE_RAM_SECTION USB_MEM_ALIGNX static uint8_t read_buffer[AUDIO_OUT_PACKET];

static volatile bool tx_flag = 0;
static volatile bool rx_flag = 0;
static volatile bool ep_tx_busy_flag = false;
static SemaphoreHandle_t dma_complete_sem = NULL;
static uint32_t current_transfer_len = 0;

/* Audio frame size: 16kHz * 1ms = 16 samples per channel */
#define AUDIO_SAMPLES_PER_MS  16
#define MONO_FRAME_SIZE_BYTES (AUDIO_SAMPLES_PER_MS * 2)  /* 16 samples * 2 bytes = 32 bytes */
#define STEREO_FRAME_SIZE_BYTES (AUDIO_IN_PACKET)          /* 64 bytes for 2 channels */

/* Capture frame size produced by main.c's PDM ISR (20 ms = 320 samples) */
#define ADC_FRAME_SIZE_SAMPLES (320)
#define ADC_FRAME_SIZE_BYTES (ADC_FRAME_SIZE_SAMPLES * 2)

/* Stream buffer for mono audio data (buffer size = 100ms worth of data) */
#define STREAM_BUFFER_SIZE (MONO_FRAME_SIZE_BYTES * 100)
static StreamBufferHandle_t audio_stream_buffer = NULL;

/* Temporary buffers for USB transmission */
static int16_t mono_frame[AUDIO_SAMPLES_PER_MS];    /* 1ms mono data */
static int16_t stereo_frame[AUDIO_SAMPLES_PER_MS * 2]; /* 1ms stereo data (interleaved) */

static volatile bool     uac_enabled;      /* shell `uac on` latched */
static volatile uint32_t uac_overflow;     /* frames dropped: USB not draining */
static volatile uint32_t uac_frames;       /* 1 ms packets shipped */
static volatile uint32_t uac_dma_timeouts; /* packets whose USB DMA never completed */
static volatile bool     uac_tx_active;    /* uac task has a packet on the USB DMA */

/* From main.c — the shared PDM capture this app owns */
extern bool pdm_is_recording(void);
extern bool pdm_is_streaming(void);
extern int  pdm_get_gain(void);

/* Bring-up instrument: the template left every case empty, which makes a
 * non-enumerating device indistinguishable from a disconnected cable. Each
 * event tells you exactly how far the host got:
 *   (no events)  -> no VBUS / no data lines / D+ pull-up not seen
 *   RESET only   -> host sees the device but the descriptor fetch failed
 *   CONFIGURED   -> enumeration complete; the mic should now be selectable
 *
 * The handler runs in the USB interrupt, so it only counts and queues the
 * event; uac_log_usb_events() prints the queue, in order, from the uac task.
 */
static volatile uint32_t uac_ev_reset, uac_ev_configured;

#define UAC_EV_QUEUE_LEN 16u   /* power of two */
static volatile uint8_t  uac_ev_queue[UAC_EV_QUEUE_LEN];
static volatile uint32_t uac_ev_head;   /* written by the USB interrupt only */
static volatile uint32_t uac_ev_tail;   /* written by the uac task only */
static volatile uint32_t uac_ev_lost;   /* queue full: events not logged */

static void uac_host_request(bool open);

static void uac_event_handler(uint8_t event)
{
    switch (event) {
        /* After a bus reset or an unplug the host sends no close for the
         * mic, so release it here as if it had. */
        case USBD_EVENT_RESET:
            uac_ev_reset++;
            uac_host_request(false);
            break;
        case USBD_EVENT_DISCONNECTED:
            uac_host_request(false);
            break;
        case USBD_EVENT_CONFIGURED:
            uac_ev_configured++;
            break;
        case USBD_EVENT_SET_REMOTE_WAKEUP:
        case USBD_EVENT_CLR_REMOTE_WAKEUP:
            return;
        default:
            break;
    }

    uint32_t head = uac_ev_head;
    if (head - uac_ev_tail >= UAC_EV_QUEUE_LEN) {
        uac_ev_lost++;
        return;
    }
    uac_ev_queue[head % UAC_EV_QUEUE_LEN] = event;
    uac_ev_head = head + 1;
}

/* uac task: print the USB events the interrupt queued since the last call. */
static void uac_log_usb_events(void)
{
    while (uac_ev_tail != uac_ev_head) {
        uint32_t tail = uac_ev_tail;
        uint8_t event = uac_ev_queue[tail % UAC_EV_QUEUE_LEN];
        uac_ev_tail = tail + 1;

        switch (event) {
            case USBD_EVENT_RESET:
                IPRO_LOGI(TAG, "USB event: RESET (%lu so far)",
                          (unsigned long)uac_ev_reset);
                break;
            case USBD_EVENT_CONNECTED:
                IPRO_LOGI(TAG, "USB event: CONNECTED");
                break;
            case USBD_EVENT_DISCONNECTED:
                IPRO_LOGI(TAG, "USB event: DISCONNECTED");
                break;
            case USBD_EVENT_RESUME:
                IPRO_LOGI(TAG, "USB event: RESUME");
                break;
            case USBD_EVENT_SUSPEND:
                IPRO_LOGI(TAG, "USB event: SUSPEND");
                break;
            case USBD_EVENT_CONFIGURED:
                IPRO_LOGI(TAG, "USB event: CONFIGURED (%lu so far) — enumerated OK",
                          (unsigned long)uac_ev_configured);
                break;
            default:
                IPRO_LOGD(TAG, "USB event: %u", event);
                break;
        }
    }

    if (uac_ev_lost != 0) {
        IPRO_LOGW(TAG, "USB event log full: %lu event(s) not shown",
                  (unsigned long)uac_ev_lost);
        uac_ev_lost = 0;
    }
}

/* What the host last asked of the mic interface. Written by the USB
 * interrupt (and by `uac off`); uac_service_host() acts on it in the uac task.
 * The sequence number makes a close and a re-open that land between two passes
 * of the task count as both, not as nothing. */
static volatile bool     uac_host_open;
static volatile uint32_t uac_host_seq;
static uint32_t          uac_host_seen;    /* uac task: last seq acted on */
static bool              uac_mic_running;  /* uac task: hal_auadc started for the host */

static void uac_host_request(bool open)
{
    if (!open) {
        /* Stop feeding and shipping now: nobody drains the endpoint any more. */
        tx_flag = 0;
        uac_enabled = false;
    }
    uac_host_open = open;
    uac_host_seq++;
}

static bool uac_host_request_pending(void)
{
    return uac_host_seq != uac_host_seen;
}

/* uac task. The mic owns hal_auadc start/stop while it is open, so refuse if a
 * shell capture already has it. */
static void uac_mic_start(void)
{
    if (pdm_is_recording() || pdm_is_streaming()) {
        IPRO_LOGW(TAG, "host opened the mic while a capture is running — "
                       "stop pdm_rec/pdm_stream first");
        return;
    }

    uac_frames = 0;
    uac_overflow = 0;
    uac_dma_timeouts = 0;
    xStreamBufferReset(audio_stream_buffer);

    hal_auadc_set_digital_gain(pdm_get_gain());
    uac_mic_running = true;
    uac_enabled = true;
    tx_flag = 1;
    hal_auadc_start();
    IPRO_LOGI(TAG, "host opened mic — streaming at %d dB", pdm_get_gain());
}

/* uac task. The close is acted on after the fact (up to UAC_RX_WAIT_MS after
 * `uac off`), so pdm_rec/pdm_stream may own the capture by now: leave it
 * running for them. */
static void uac_mic_stop(void)
{
    tx_flag = 0;
    uac_enabled = false;
    uac_mic_running = false;
    if (!pdm_is_recording() && !pdm_is_streaming()) {
        hal_auadc_stop();
    }
    IPRO_LOGI(TAG, "host closed mic — %lu packets, %lu overflow",
              (unsigned long)uac_frames, (unsigned long)uac_overflow);
}

/* uac task: bring the capture to the state the host last asked for. */
static void uac_service_host(void)
{
    uint32_t seq = uac_host_seq;
    if (seq == uac_host_seen) {
        return;
    }
    uac_host_seen = seq;

    bool open = uac_host_open;
    if (uac_mic_running) {
        uac_mic_stop();
    }
    if (open) {
        uac_mic_start();
    }
}

/* Host opened/closed a streaming interface. intf 1 = speaker (OUT, discarded),
 * anything else = mic (IN). USB interrupt context: see the file header. */
void usbd_audio_open(uint8_t intf)
{
    if (intf == 1) {
        rx_flag = 1;
        /* setup first out ep read transfer */
        usbd_ep_start_read(AUDIO_OUT_EP, read_buffer, AUDIO_OUT_PACKET);
        return;
    }

    uac_host_request(true);
}

void usbd_audio_close(uint8_t intf)
{
    if (intf == 1) {
        rx_flag = 0;
        return;
    }

    uac_host_request(false);
}

void usbd_audio_out_callback(uint8_t ep, uint32_t nbytes)
{
    //USB_LOG_RAW("actual out len:%lu\r\n", (unsigned long)nbytes);
    usbd_ep_start_read(AUDIO_OUT_EP, read_buffer, AUDIO_OUT_PACKET);
}

void usbd_audio_in_callback(uint8_t ep, uint32_t nbytes)
{
    //USB_LOG_RAW("actual in len:%lu\r\n", (unsigned long)nbytes);
    ep_tx_busy_flag = false;
}

static struct usbd_endpoint audio_in_ep = {
    .ep_cb = usbd_audio_in_callback,
    .ep_addr = AUDIO_IN_EP
};

static struct usbd_endpoint audio_out_ep = {
    .ep_cb = usbd_audio_out_callback,
    .ep_addr = AUDIO_OUT_EP
};

static struct usbd_interface intf0;
static struct usbd_interface intf1;
static struct usbd_interface intf2;

struct audio_entity_info audio_entity_table[] = {
    { .bEntityId = AUDIO_IN_FU_ID,
      .bDescriptorSubtype = AUDIO_CONTROL_FEATURE_UNIT,
      .ep = AUDIO_IN_EP },
    { .bEntityId = AUDIO_OUT_FU_ID,
      .bDescriptorSubtype = AUDIO_CONTROL_FEATURE_UNIT,
      .ep = AUDIO_OUT_EP },
};

static void dma_usb_callback(void *dev, uint32_t event)
{
    BaseType_t xHigherPriorityTaskWoken = pdFALSE;

    if (event == HAL_DMA_INT_COMPLETE) {
        /* Give semaphore from ISR */
        xSemaphoreGiveFromISR(dma_complete_sem, &xHigherPriorityTaskWoken);
        portYIELD_FROM_ISR(xHigherPriorityTaskWoken);
    }
}

static dma_device_t usb_dma_dev = {
    .id = DMA0_ID,
    .ch = DMA0_CH1_INDEX,
    .transfer_mode = DMA_LLI_ONCE_MODE,
    .direction = DMA_MEMORY_TO_PERIPH,
    .src_req = DMA_REQUEST_NONE,
    .dst_req = DMA_REQUEST_USB_EP1,
    .src_addr_inc = DMA_ADDR_INCREMENT_ENABLE,
    .dst_addr_inc = DMA_ADDR_INCREMENT_DISABLE,
    .src_burst_size = DMA_BURST_INCR16,
    .dst_burst_size = DMA_BURST_INCR1,
    .src_width = DMA_TRANSFER_WIDTH_8BIT,
    .dst_width = DMA_TRANSFER_WIDTH_8BIT,
    .lli_cfg = NULL,
    .callback = dma_usb_callback,
};

#ifdef CONFIG_DMA_CHANNEL_ALLOCATOR
static dma_ch_handle_t usb_dma_handle;
#endif
static int usb_dma_ch = DMA0_CH1_INDEX;

static void dma_usb_init(void)
{
    /* Create semaphore for DMA completion */
    if (dma_complete_sem == NULL) {
        dma_complete_sem = xSemaphoreCreateBinary();
    }

#ifdef CONFIG_DMA_CHANNEL_ALLOCATOR
    /* The template hardcoded CH1, which this app now hands to the DAC.
     * Request a channel instead so AUADC capture, DAC playback and the UAC
     * endpoint can be live at the same time. */
    if (usb_dma_handle == NULL) {
        usb_dma_handle = dma_request_channel(DMA_REQUEST_USB_EP1,
                                             DMA_MEMORY_TO_PERIPH, "uac");
        if (usb_dma_handle == NULL) {
            IPRO_LOGE(TAG, "DMA channel request failed");
            return;
        }
        usb_dma_ch = dma_handle_to_ch(usb_dma_handle);
    }
#endif
    usb_dma_dev.ch = (uint8_t)usb_dma_ch;

    dma_setConfig(&usb_dma_dev);
    dma_init(DMA0_ID, usb_dma_ch);

    /* Enable DMA interrupt */
    dma_ioctl(DMA0_ID, usb_dma_ch, DMA_CTRL_SET_INT, NULL);
    dma_ioctl(DMA0_ID, usb_dma_ch, DMA_CTRL_SET_CALLBACK, dma_usb_callback);

    /* Enable DMA TX for EP1 in USB controller */
    usbd_ep_enable_dma_tx(AUDIO_IN_EP);
}

/* Longest one 64-byte packet may wait for its DMA completion. The host takes
 * a packet every 1 ms while the mic is open; when it stops polling (it closed
 * the mic, or `uac off` took USB down) the completion never comes. */
#define UAC_DMA_TIMEOUT_MS 20

static int dma_usb_write(const uint8_t *data, uint32_t len)
{
    int ret;

    current_transfer_len = len;

    /* Drop a completion that came after an earlier write had given up. */
    (void)xSemaphoreTake(dma_complete_sem, 0);

    /* Clean cache for DMA */
    L1C_DCACHE_CLEAN_RANGE((unsigned long)data, len);

    /* Reload and start DMA */
    ret = dma_reload(DMA0_ID, usb_dma_ch, (uint32_t)(uintptr_t)data, usbd_ep_get_tx_fifo_addr(AUDIO_IN_EP), len, NULL);
    if (ret != 0)
        return ret;

    dma_channel_start(DMA0_ID, usb_dma_ch);

    /* Set EP1 Ready to trigger USB transmission (which pulls from DMA) */
    usbd_ep_trigger_ready(AUDIO_IN_EP);

    /* Wait for DMA completion via semaphore */
    if (xSemaphoreTake(dma_complete_sem, pdMS_TO_TICKS(UAC_DMA_TIMEOUT_MS)) != pdTRUE) {
        /* Nothing was sent: stop the channel so the next reload starts from
         * a clean state, and do not report an IN completion. */
        dma_channel_stop(DMA0_ID, usb_dma_ch);
        return -1;
    }

    /* Notify stack - Note: Isoc (UVC) endpoints don't generate EP1_DONE interrupt,
     * so we must manually call the completion handler */
    usbd_event_ep_in_complete_handler(AUDIO_IN_EP | 0x80, current_transfer_len);
    return 0;
}

/* uac task: send stereo_frame (1 ms, 64 bytes) to the host. */
static void uac_ship_packet(void)
{
    /* `uac off` clears tx_flag and then waits for uac_tx_active to drop, so
     * either it sees this packet in flight or this check sees tx_flag clear. */
    uac_tx_active = true;
    if (!tx_flag) {
        uac_tx_active = false;
        return;
    }

    ep_tx_busy_flag = true;
    if (dma_usb_write((const uint8_t *)stereo_frame, STEREO_FRAME_SIZE_BYTES) != 0) {
        /* No IN completion will clear the busy flag for this packet. */
        ep_tx_busy_flag = false;
        uac_dma_timeouts++;
    } else {
        uac_frames++;
        /* usbd_event_ep_in_complete_handler() above normally clears the flag
         * through usbd_audio_in_callback(). If it did not (no endpoint
         * callback registered yet), wait without starving lower priorities. */
        while (ep_tx_busy_flag && tx_flag) {
            vTaskDelay(1);
        }
    }
    uac_tx_active = false;
}

/* `uac off`: tx_flag is already clear, so the uac task starts no new packet.
 * Wait for one already on the DMA to complete or time out. */
static bool uac_wait_tx_idle(void)
{
    const TickType_t limit = pdMS_TO_TICKS(2 * UAC_DMA_TIMEOUT_MS);
    const TickType_t start = xTaskGetTickCount();

    while (uac_tx_active) {
        if ((TickType_t)(xTaskGetTickCount() - start) > limit) {
            return false;
        }
        vTaskDelay(1);
    }
    return true;
}



/* Fed from main.c's PDM DMA ISR for every captured 20 ms frame. The capture
 * hardware is initialised once at boot and shared, so this path only copies —
 * it never touches hal_auadc configuration. */
void uac_mic_feed_frame_isr(const int16_t *pcm, uint32_t bytes,
                            BaseType_t *woken)
{
    if (!uac_enabled || audio_stream_buffer == NULL) {
        return;
    }

    size_t sent = xStreamBufferSendFromISR(audio_stream_buffer, pcm, bytes,
                                           woken);
    if (sent < bytes) {
        uac_overflow++;
    }
}

/* Longest the uac task blocks on the stream buffer, so a host request is
 * served even when no capture data is coming (the host just closed the mic).
 * Longer than one 20 ms PDM frame, so it does not expire while streaming. */
#define UAC_RX_WAIT_MS 50

static void uac_start_proc(void *arg)
{
    size_t bytes_received;

    /* No capture bring-up here: main.c owns the single hal_auadc instance
     * and re-initialising it would break the shared DMA. Frames arrive via
     * uac_mic_feed_frame_isr(); this task reshapes and ships them, and acts
     * on what the USB interrupt recorded. The stream buffer is created by
     * `uac on`, the USB DMA by uac_usb_bring_up(). */
    IPRO_LOGI(TAG, "UAC mic ready — 16 kHz mono, pdm_gain %d dB", pdm_get_gain());

    while (1) {
        uac_log_usb_events();
        uac_service_host();

        if (tx_flag && !uac_host_request_pending()) {
            /* Read 1ms of mono audio data from stream buffer (32 bytes) */
            bytes_received = xStreamBufferReceive(
                audio_stream_buffer,
                mono_frame,
                MONO_FRAME_SIZE_BYTES,
                pdMS_TO_TICKS(UAC_RX_WAIT_MS)
            );

            if (bytes_received == MONO_FRAME_SIZE_BYTES) {
                /* Convert mono to stereo (interleaved: L R L R ...) */
                for (int i = 0; i < AUDIO_SAMPLES_PER_MS; i++) {
                    stereo_frame[i * 2 + 0] = mono_frame[i];  /* Left channel */
                    stereo_frame[i * 2 + 1] = mono_frame[i];  /* Right channel (duplicate) */
                }

                /* Send stereo data via USB (64 bytes) */
                uac_ship_packet();
            }
        } else {
            /* USB not active, wait a bit */
            vTaskDelay(pdMS_TO_TICKS(10));
        }
    }

    vTaskDelete(NULL);
}

static bool uac_started;
static TaskHandle_t uac_task;

static void uac_usb_bring_up(void)
{
    usbd_deinitialize();
    usbd_desc_register(audio_v1_descriptor);
    usbd_add_interface(usbd_audio_init_intf(&intf0, 0x0100, audio_entity_table, 2));
    usbd_add_interface(usbd_audio_init_intf(&intf1, 0x0100, audio_entity_table, 2));
    usbd_add_interface(usbd_audio_init_intf(&intf2, 0x0100, audio_entity_table, 2));
    usbd_add_endpoint(&audio_in_ep);
    usbd_add_endpoint(&audio_out_ep);
    usbd_event_register_callback(uac_event_handler);

    int rc = usbd_initialize();
    printf("uac: usbd_initialize -> %d, VBUS %s\r\n",
           rc, drv_usb_vbus_present() ? "present" : "ABSENT");
    if (!drv_usb_vbus_present()) {
        printf("uac: no VBUS — check the cable is a data cable and that the\r\n"
               "     port is powered; the host cannot see us without it\r\n");
    }

    dma_usb_init();

    /* One uac task for the life of the app. `uac off` / `uac on` redo the USB
     * and DMA set-up above, but a second task would be a second reader of the
     * stream buffer and of the host requests. */
    if (uac_task == NULL &&
        xTaskCreate(uac_start_proc, "uac", 1024, NULL, 10, &uac_task) != pdPASS) {
        uac_task = NULL;
        printf("uac: task create failed\r\n");
    }
}

static int cmd_uac(int argc, char **argv)
{
    if (argc < 2) {
        printf("uac: USB %s, host %s, %lu packets, %lu overflow\r\n",
               uac_started ? "up" : "down",
               tx_flag ? "streaming" : "idle",
               (unsigned long)uac_frames, (unsigned long)uac_overflow);
        printf("Usage: uac on | off | stat\r\n");
        printf("  Enumerates as a 16 kHz mono microphone. Record it with any\r\n");
        printf("  host audio tool; pdm_gain still sets the capture level.\r\n");
        return 0;
    }

    if (strcmp(argv[1], "on") == 0) {
        if (uac_started) {
            printf("uac: already up\r\n");
            return 0;
        }
        if (audio_stream_buffer == NULL) {
            audio_stream_buffer = xStreamBufferCreate(STREAM_BUFFER_SIZE,
                                                      MONO_FRAME_SIZE_BYTES);
            if (audio_stream_buffer == NULL) {
                printf("uac: stream buffer alloc failed\r\n");
                return -1;
            }
        }
        uac_usb_bring_up();
        uac_started = true;
        printf("uac: up — plug USB into a host and select the mic\r\n");
        return 0;
    }

    if (strcmp(argv[1], "off") == 0) {
        if (!uac_started) {
            printf("uac: not up\r\n");
            return 0;
        }
        /* Stop shipping, and let a packet already on the DMA complete or time
         * out, before USB goes away. */
        uac_enabled = false;
        tx_flag = 0;
        if (!uac_wait_tx_idle()) {
            printf("uac: USB DMA still busy, taking USB down anyway\r\n");
        }
        usbd_deinitialize();
        /* USB is down, so no interrupt races this: close the mic as the host
         * would have, and the uac task stops the capture if it started it. */
        uac_host_request(false);
        uac_started = false;
        printf("uac: down\r\n");
        return 0;
    }

    if (strcmp(argv[1], "stat") == 0) {
        printf("uac: USB %s, host %s\r\n",
               uac_started ? "up" : "down",
               tx_flag ? "streaming" : "idle");
        /* The VBUS status bit only means anything once usb_dc_init() has
         * brought the PHY up, so do not print a reading that would look
         * authoritative while USB is still down. */
        if (uac_started) {
            printf("  VBUS %s   resets %lu   configured %lu\r\n",
                   drv_usb_vbus_present() ? "present" : "ABSENT",
                   (unsigned long)uac_ev_reset,
                   (unsigned long)uac_ev_configured);
        } else {
            printf("  VBUS unknown (PHY not initialised) — run `uac on` first\r\n");
        }
        printf("  packets %lu (1 ms each = %lu.%02lu s)\r\n",
               (unsigned long)uac_frames,
               (unsigned long)(uac_frames / 1000),
               (unsigned long)((uac_frames % 1000) / 10));
        printf("  overflow %lu frames (capture outran USB)\r\n",
               (unsigned long)uac_overflow);
        printf("  DMA timeouts %lu packets (host stopped taking them)\r\n",
               (unsigned long)uac_dma_timeouts);
        printf("  pdm_gain %d dB\r\n", pdm_get_gain());
        return 0;
    }

    printf("uac: unknown option\r\n");
    return 0;
}
SHELL_CMD_EXPORT_ALIAS(cmd_uac, uac, USB Audio mic: uac on|off|stat);
