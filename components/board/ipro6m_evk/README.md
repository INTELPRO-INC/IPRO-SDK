# components/board/ipro6m_evk — IPRO6M EVK board library

The board layer for the IPRO6M EVK V1.0 (IPRO6M, QFN56, 4 MB flash, no PSRAM): one include, one
`evk_begin()`, and drivers for what is on the board — the 2.8" ILI9341 LCD, the OV5640 camera, the
USER and BOOT keys, the blue LED and the eFuse board identity. The C API follows
[`components/board/ipro7ai_evk`](../ipro7ai_evk/README.md) (`evk_begin`, `evk_gfx_*`, `evk_cam_*`), so
app code moves between the two EVKs with few changes.

```c
#include "evk.h"

evk_begin();                                   /* LED off, keys polled, LCD up, screen black   */
evk_gfx_splash("HELLO", "IPRO6M EVK");

evk_cam_set_format(EVK_CAM_FMT_RGB565);        /* panel pixels straight from the camera         */
evk_cam_start();                               /* OV5640 -> DVP2 -> 320x180, 30 fps             */

evk_key_t key;
if (evk_key_get_event(&key, 100) == EVK_KEY_EV_LONG && key == EVK_KEY_BOOT) {
    evk_led_pulse(200);
}
```

| Block | Header | Hardware | Notes |
|---|---|---|---|
| Panel | `ili9341.h` | 2.8" ILI9341 module, 320×240 landscape, DBI Type-C 4-wire | Row blits with DMA, or a whole image in one call (`ili9341_blit_push_run()`). Pixel clock 80 MHz by default: a full screen in 15 ms. No framebuffer. |
| Gfx | `evk_gfx.h`, `font5x7.h` | — | Same as the IPRO7AI EVK: row-compositing text (`evk_text_t`), bars, splash, YUYV→RGB565 rows. |
| Camera | `evk_cam.h` | OV5640 on DVP2, SCCB on I2C0 | 720p binned window scaled by the sensor to 320×180, 30 fps, one 115 200-byte frame buffer from the heap. YUYV (default, for USB / JPEG) or RGB565 (for the LCD). |
| JPEG | `evk_jpeg.h` | IPRO6 MJPEG block | `evk_jpeg_encode()`: YUYV frame → 4:2:2 JPEG in ~1.3 ms. `evk_jpeg_show()`: decodes one 8-row band at a time (decoder kick mode), converts it by table lookup and sends it to the panel by DMA while the next band is decoded and converted, so no buffer holds the decoded picture (15 KB of band buffers, 6.6 KB of colour tables). |
| Keys | `evk_keys.h` | SW3 USER (GPIO21, low = pressed), SW1 BOOT (GPIO2, high = pressed) | 10 ms polling, 30 ms debounce, `SHORT` on release, `LONG` once at 800 ms while held. |
| LED | `evk_led.h` | LED2 blue, GPIO27, high = on | `evk_led_pulse(ms)` for a one-shot blink. |
| Info | `evk_info.h` | eFuse word 0x18, MAC | Package, flash and PSRAM size, chip revision, MAC address. |
| Shell | — | — | One `evk` command with sub-commands (`CONFIG_IPRO6M_EVK_SHELL`). |

## Wiring

From `include/evk_port.h`:

| Signal | GPIO | | Signal | GPIO |
|---|---|---|---|---|
| LCD SCL / CS / SDA / DC | 4 / 5 / 6 / 7 | | Camera XCLK (24 MHz) | 8 |
| LCD + camera reset (shared) | 9 | | Camera PWDN | 20 |
| LCD backlight | 24 | | Camera SCCB SCL / SDA | 18 / 19 |
| BOOT key | 2 | | Camera data | 0, 1, 3, 10–17 |
| USER key | 21 | | LED | 27 |

The camera data pads go through the board's analog switch: **SW_CAM must be on CAM**.

## Configuration

Raw per-app `.config` files do not resolve Kconfig `depends on`, so an app lists what it needs:

```
CONFIG_COMPONENTS_IPRO6M_EVK_ENABLE=y   # the library: panel, gfx, keys, LED, info
CONFIG_IPRO6M_EVK_CAMERA=y              # + evk_cam_*, needs CONFIG_COMPONENTS_SENSOR_ENABLE=y (hal_cam)
CONFIG_IPRO6M_EVK_JPEG=y                # + evk_jpeg_* (the `evk jpeg` command also needs the camera)
CONFIG_IPRO6M_EVK_SHELL=y               # + the `evk` command (needs CONFIG_SHELL=y)
CONFIG_IPRO6M_EVK_LCD_DBI_CLK_DIV=0     # optional: LCD pixel clock 160 MHz / (N + 1) / 2, default 0 = 80 MHz
```

The CMake file stops the build when the library is used without `CONFIG_IPRO6=y`, or the shell
without `CONFIG_SHELL=y`. With the shell on, the archive is linked whole (the command lives only in
its FSymTab section).

## Try it on the board

The `ipro6_demo` app has a configuration with the library and the shell command.

1. Build, from the SDK root:

   ```bash
   make -C apps/platform/ipro6_demo DEFCONFIG=defconfig_ipro6m_evk_lcd
   ```

   You should see the link end and `apps/platform/ipro6_demo/build_ipro6m_evk_lcd/build_out/ipro6_demo_IPRO6.bin`.

2. Flash with IntelProCube (from the tool's folder; replace the port with yours):

   ```bash
   ./ipro_iot_tool_macos --chipname ipro6 --chip-variant IPRO6S --port /dev/cu.usbmodemXXXX --baudrate 2000000 --firmware <SDK>/apps/platform/ipro6_demo/build_ipro6m_evk_lcd/build_out/ipro6_demo_IPRO6.bin --pt chips/ipro6/partition/partition_cfg_fw_direct.toml
   ```

   You should see `[All Success]` at the end of the log. The tool exits with 0 even when it fails,
   so look for that line. Close every other program that has the port open first (a serial
   monitor, IPRO Workbench): two readers on one port lose characters and break the download.

3. Open the console at 115200 baud (on macOS use `/dev/cu.*`, not `/dev/tty.*`) and type the
   commands below. Each one shows what you should see.

   ```
   ipro /> evk info
   IPRO6M EVK: eFuse 0x18 = 0x08801301 -> package QFN56, flash 4MB, PSRAM none, chip rev 0
   MAC xx:xx:xx:xx:xx:xx (eFuse)
   LCD ready 320x240, backlight 1; keys USER up BOOT up; LED off; camera built in
   ```

   ```
   ipro /> evk lcd test
   ```
   The LCD shows eight colour bars on the top half — white, yellow, cyan, green, magenta, red,
   blue, black from left to right — and fine red / blue stripes with a green line at the left edge
   on the bottom half.

   ```
   ipro /> evk lcd bench
   fill 320x240: 15 ms per frame = 62.8 fps, 77.2 Mbit/s
   camera view 320x180 (YUYV convert + push): 40 ms per frame = 24.6 fps
   ```

   ```
   ipro /> evk cam probe
   OV5640 found (0x5640)
   ipro /> evk cam fmt rgb
   camera format RGB565
   ipro /> evk cam view 5
   cam view (RGB565): 150 frames shown, 151 from the sensor in 5 s, 12144 us per frame to the panel; errors fifo 0 vsync 1 hsync 0
   ```
   The LCD shows the live picture (320×180, upright) with the frame rate in the black bar above
   it. `evk cam bars 1` swaps the picture for the sensor's colour bars; `evk cam bars 0` turns them off.
   If `evk cam probe` prints `not found`, check that SW_CAM is on CAM.

   ```
   ipro /> evk jpeg loop 10 70
   jpeg loop Q70 320x176: 300 frames in 10 s, JPEG avg 2811 B max 2868 B, encode 1234 us, decode+panel 14399 us per frame; 0 failures (last error 0); heap 103672
     decode+panel per frame: waiting for bands 102 us, NV16->RGB565 6903 us, to the panel 6491 us
     panel: 7210 transfers, 0 with a DBI FIFO error
   ```
   Camera → JPEG → band-by-band decode → LCD on one board, the path two boards split over Wi-Fi.
   The LCD shows the picture (320×176) with quality, frame rate and JPEG size in the bar above it.
   (That run filmed a dark room, hence the small JPEGs; the decode time does not depend on the size.)

   ```
   ipro /> evk key 10
   press USER / BOOT (short, or hold 800 ms for long) for 10 s
   key BOOT SHORT
   key BOOT LONG
   key USER SHORT
   ```
   The blue LED blinks once for every event.

   ```
   ipro /> evk led 1
   ```
   The blue LED turns on. `evk led 0` turns it off, `evk led pulse 500` blinks it once.

All sub-commands (`evk` alone runs `evk info`):

```
evk info
evk lcd test | bench | fill <rgb565> | bl <0|1> | text <words...>
evk lcd dbi [clk <div> | ph0 ph1 interval]     clocks and DBI registers; pixel clock divider
evk lcd order <0|1> | bgr <0|1>                 pixel order / colour order checks
evk cam probe | start | stop | stats | bars <0|1>
evk cam fmt [rgb|yuv] | flip [<vflip> <mirror>] | view [seconds] [tag]
evk cam pix | timing [frames] | reg <hex reg> [hex value]
evk jpeg loop [seconds] [quality]
evk key [seconds] | key raw [seconds] | key scan [seconds]
evk led <0|1> | pulse [ms]
```

## Measured performance

IPRO6M EVK V1.0, CPU 240 MHz, 2026-11-26.

| What | Result |
|---|---|
| Full-screen fill 320×240, pixel clock 80 / 40 / 20 MHz (`CONFIG_IPRO6M_EVK_LCD_DBI_CLK_DIV` 0 / 1 / 3) | 15 / 31 / 62 ms (63 / 32 / 16 fps) |
| Camera to LCD, RGB565, whole frame by DMA | 12.1 ms a frame, 30 of 30 fps, no CPU work |
| Camera to LCD, YUYV converted row by row | 40 ms a frame (25 fps): every row sets its own window |
| Camera → JPEG → band decode → LCD, Q70, 320×176 | 30 of 30 fps (1202 frames in 40 s, no failure); JPEG 8–10 KB; encode 1.3 ms; decode + NV16→RGB565 + panel 14.4 ms a frame, the panel DMA overlapped with the conversion |
| NV16→RGB565, one 320×176 frame | 6.9 ms (was 14.0): colour tables stored byte-swapped for the panel, two pixels per 32-bit store, the row function built with `-O2`. The panel DMA (6.5 ms of waiting) is now the longer half. Bit-exact, `test_host`. |
| Camera frame rate | 30.0 fps (1201 frames in 40 s) |
| Free heap with the camera running (ipro6_demo, JPEG block built in) | ~57 KB (the JPEG band buffers and colour tables take ~23 KB of static RAM) |

## Notes

- **Camera to LCD: use RGB565.** The ILI9341 refreshes itself at its own rate and the module has no
  tearing-effect (TE) pin, so the panel can show half of an old and half of a new frame while a frame
  is being written. Writing a frame in 12 ms (RGB565, one DMA run) instead of 27 ms (YUYV converted
  by the CPU) makes this invisible in practice. Keep YUYV for consumers that need YUV (USB video, JPEG).
- **One frame buffer.** The sensor starts writing the next frame about 1 ms after the frame callback
  and then fills one row every 0.18 ms (`evk cam timing`). Read the buffer top-down and finish within
  about a frame; invalidate the D-cache over it before the CPU or a DMA reads it.
- **Orientation.** The camera module sits upside down on the board. The library turns the picture on
  the panel side (`ili9341_blit_start_vflip()`) while the buffer is read top-down; the sensor's own
  flip bits shift the colours in this binned mode, and reading the rows bottom-up races the sensor.
- **Panel commands after a memory write.** At 80 MHz the panel sometimes misreads a command that
  follows a long memory write; a misread column range made every following row wrap at the wrong
  place (sheared text). The driver sends a NOP before the first command after any pixel transfer,
  and `ili9341_blit_push()` gives every row its own window so one bad command costs one row. Whole
  images (`ili9341_blit_push_run()`) still use one window.
- **LCD pixel clock.** 80 MHz is far above the ILI9341's rated write clock but draws correctly on this
  board. If a panel shows noise, set `CONFIG_IPRO6M_EVK_LCD_DBI_CLK_DIV=1` (40 MHz) or try
  `evk lcd dbi clk 1` first.
- **Shared reset.** The LCD and the camera share one reset line: call `evk_begin()` before
  `evk_cam_start()`.
- **JPEG block clock.** The MJPEG codec has no clock gate of its own; it sits behind MM_MISC
  (CGEN_CFG0 bit 24), which `GLB_PER_Clock_Gate_All()` closes at boot and on every PDS wake. With it
  closed the codec's registers read stale data and every decode times out. `evk_jpeg` opens it on
  every call, and `GLB_AHB_CLOCK_MJPEG` now maps to the same bit in the IPRO6 BSP.
- **Keys.** A key that already reads pressed when the library starts (held through boot, or stuck) is
  ignored until it has been released once; `evk_key_is_blocked()` tells an app to fall back to the
  other key. BOOT is also the download strap: holding it through a reset enters download mode.
- **eFuse package field.** If the package reads QFN40, `GLB_GPIO_Write()` refuses some of the pads
  this board uses. The library programs the pad registers directly and `evk_begin()` prints a warning.

## Host tests

The row compositing, the key state machine and the eFuse decode run on the host, no board or
toolchain needed:

```bash
sh components/board/ipro6m_evk/test_host/run.sh
```

You should see `evk_gfx: 72 checks, 0 failed`, `OK: keys host test` and `OK: info host test`.
