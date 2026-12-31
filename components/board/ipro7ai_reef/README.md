# IPRO7AI Reef board library

Drivers for the IPRO7AI Reef V4's standard LCD, a Waveshare 3.5inch RPi LCD (G) plugged on the 40-pin
header, and for what shares its bus. One include: `reef.h`.

| Part | API | Pins (`ipro7ai_reef_board_config.h`) |
|---|---|---|
| ST7796S 480x320 IPS on SPI0 | `reef_lcd_*` | SCLK GPIO7, MOSI GPIO4, MISO GPIO5, CS GPIO6, DC GPIO15, RST GPIO14, backlight GPIO0 (`BOARD_LCD_*`) |
| XPT2046 resistive touch | `reef_touch_*` (gestures: `reef_touch_gesture.h`) | CS GPIO34, PENIRQ GPIO10 (`BOARD_TOUCH_*`), data on the LCD's SPI pads |
| WS2812 RGB LED | `reef_rgb_*` | GPIO24, SPI0's other MOSI pad |
| LVGL v9 display + pointer | `reef_lvgl_*` | the above |

Set SW7 to GPIO (the camera is then off) and take the microSD card out (GPIO15 / GPIO14 are its card
detect and supply switch).

## Use

`.config`:

```
CONFIG_COMPONENTS_IPRO7AI_REEF_ENABLE=y
CONFIG_COMPONENTS_LVGL_ENABLE=y
CONFIG_REEF_LVGL=y
# optional: `lvgl shot` (300 KB of PSRAM) and the lcd / touch / rgb / lvgl commands
CONFIG_REEF_LVGL_SHOT=y
CONFIG_REEF_SHELL=y
```

```c
#include "reef.h"

static void touch_cb(const reef_touch_event_t *e, void *ctx)   /* the touch task */
{
    if (e->ev == REEF_TOUCH_EV_TAP) {
        printf("tap at %d,%d\r\n", e->x, e->y);
    }
}

static void app_task(void *arg)
{
    reef_lvgl_begin();                      /* LCD, touch, lv_init, display, pointer, LVGL task */
    reef_rgb_init();
    reef_touch_set_callback(touch_cb, NULL);
    lv_lock();
    lv_obj_t *l = lv_label_create(lv_screen_active());
    lv_label_set_text(l, "Hello, Reef!");
    lv_obj_center(l);
    lv_unlock();
    vTaskDelete(NULL);
}
```

Without LVGL, `reef_lcd_init()` and `reef_lcd_blit()` draw RGB565 rectangles directly.

## Notes

- SPI0 runs polled at 48 MHz (96 MHz BCLK / 2): a full frame takes about 70 ms, a 40-line strip
  about 13 ms. `reef_spi0_take()` / `reef_spi0_give()` hand SPI0 and its pads to the LCD, the LED or
  the touch, one at a time; the mutex is recursive.
- The panel does not drive its SDO, so the RDID4 read returns `ff` and the driver uses the ST7796S
  sequence (MADCTL 0xE8 from the board header's `BOARD_LCD_MADCTL`, inversion on); an ILI9488 that answers is driven as one.
- The touch is polled every 20 ms while PENIRQ is low: pressure Z1 + 4095 - Z2 of at least 300, the
  median of 5 readings. The calibration is the board header's `BOARD_TOUCH_CAL_*`, which goes with `BOARD_LCD_MADCTL`; `touch cal` changes it
  until the next reset, `reef_touch_set_cal()` for good.
- `lvgl shot` prints the screen run-length coded in base64; `tools/reef_shot.py` makes a PNG of it
  (see `apps/platform/ipro7ai_reef_lcd_demo/README.md`).
- The gesture code is board-free: `sh components/board/ipro7ai_reef/test_host/run.sh`.

Users: `apps/platform/ipro7ai_reef_lcd_demo`. `apps/ai/ipro_reef_voice_panel` still carries its own
copy of the LCD and touch drivers (`src/lcd_spi.c`, `src/touch_xpt2046.c`), which also drive the red
14-pin ILI9341 module.
