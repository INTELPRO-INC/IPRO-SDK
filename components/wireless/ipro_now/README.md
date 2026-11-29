# IPRO NOW

IPRO NOW moves data between IPRO6 boards over Wi-Fi with **no access point and no association**.
Each board keeps its station interface unconnected and holds it on one channel; data
goes out as unicast 802.11 vendor action frames, which the receiving MAC acknowledges and the
sending MAC retries, so delivery to a peer in range is reliable without a protocol of its own.

Between two IPRO6M EVKs on a quiet 20 MHz channel: **about 2000 frames of 1400 bytes a second,
22-24 Mbit/s, fewer than 1 frame in 1000 lost** (HT MCS7, 4 frames in flight, 2026-11-27). **By
default the channel is 5 MHz wide**, for range at a quarter of the rate: 7.3 Mbit/s, 650 frames a
second (see [Channel width](#channel-width)); 10 and 20 MHz are a setting away.

Used by `apps/platform/ipro6m_evk_imagelink` (`link tx now` / `link rx now`): camera to LCD at the
camera's full 30 fps, a frame on the screen 18 ms after its first fragment arrives, against 12.5 fps
through a soft-AP on the same desk. The receiver finds and pairs with the camera by itself from the
camera's broadcasts (see [Broadcast](#broadcast)).

```
 application        ipro_now_send() / receive callback              ipro_now.h
 ---------------------------------------------------------------------------------
 IPRO NOW           peers, duplicates, hellos, channel (ROC),       src/ipro_now.c
                    receiver gain, survey and seek
                    frame layout, peer table, channel choice        src/ipro_now_frame.c (host-tested)
 ---------------------------------------------------------------------------------
 Wi-Fi stack        fhost_send_80211_frame_raw(), vendor action hook, wifi_mgmr_remain_on_channel()
                    macsw: long-frame buffers, per-frame rate        (components/wireless/wifi6, macsw)
```

## Directory

| Path | What |
|---|---|
| `include/ipro_now.h` | Public API |
| `src/ipro_now_frame.c` | Protocol core: frames, peer table, duplicate detection, channel choice, rates. No RTOS, no Wi-Fi stack |
| `src/ipro_now.c` | On the Wi-Fi stack: remain-on-channel, raw frames, receiver gain, survey, seek |
| `src/ipro_now_shell.c` | `inow` shell command (`CONFIG_IPRO_NOW_SHELL`) |
| `test_host/` | Host tests: `sh components/wireless/ipro_now/test_host/run.sh` |

## Configuration

Per-app `.config` files do not resolve Kconfig `depends on` or defaults: write every line.

| Option | Effect |
|---|---|
| `CONFIG_COMPONENTS_IPRO_NOW_ENABLE=y` | The component. Needs `CONFIG_IPRO6=y`, `CONFIG_WIFI6=y`, FreeRTOS |
| `CONFIG_WIFI_RAW_LONG_CNT=4` | Frames in flight. Each frame over 384 bytes holds one 1600-byte buffer in Wi-Fi RAM (6.4 KB for 4) |
| `CONFIG_WIFI_RAW_TXFRAME_CNT=6` | Frame descriptors: the frames in flight plus 2 for the stack's own frames (about 600 bytes of Wi-Fi RAM each) |
| `CONFIG_IPRO_NOW_SHELL=y` | `inow` shell command; define `int ipro_now_shell_wifi_start(void)` in the application to have `inow init` start Wi-Fi |
| `CONFIG_IPRO_NOW_TASK_PRIORITY` | The service task (default 10); keep it below the Wi-Fi task (27) |

With one frame in flight the link reaches about half the rate (1100 frames/s).

## Try it with two boards

Both boards run an image with the options above (for example `apps/platform/ipro6m_evk_imagelink`).
On the serial console of each:

1. Start IPRO NOW on channel 1, HT MCS7, 4 frames in flight, automatic receiver gain:

   ```
   inow init 1 mcs7 4 auto
   ```
   You should see: `inow: up on channel 1, 5 MHz, rate mcs7, mac c2:74:15:00:01:13` - note each
   board's address. 5 MHz is the default width; a fifth argument sets another one on both boards,
   for example `inow init 1 mcs7 4 auto 20` for the full rate.

2. Add the other board as a peer (its address from step 1). Do it on **both** boards: each end's
   hellos are what let the other end's automatic gain settle, and the sender has to hear the
   receiver's acknowledgements as well.

   ```
   inow peer add c2:74:15:00:01:3d
   ```
   You should see: `inow: peer add c2:74:15:00:01:3d (0)`.

3. On the sending board, send 3000 frames of 1400 bytes to the other:

   ```
   inow send c2:74:15:00:01:13 3000 1400
   ```
   You should see, after about 5 s:
   `inow send: 3000 of 3000 frames of 1400 B in 4604 ms: 651 frames/s, 7298 kbit/s; acked 2996, not acked 4, ...; channel 1 5 MHz gain rung 3`.
   At 20 MHz the same takes about 1.5 s: `1950 frames/s, 21846 kbit/s`.
   `gain rung 3` means the automatic gain has moved the receiver front end to its low-gain rung.

4. On the receiving board:

   ```
   inow stat
   ```
   You should see `inow test rx: 2997 frames, ..., lost 3, reordered 0, wrong length 0, ...`.

If step 3 reports `acked 0` and step 4 nothing, the boards are not on the same channel: run
`inow seek <other board>` on one of them (step "Channel" below).

## Using it

```c
#include "ipro_now.h"

static void on_recv(const ipro_now_recv_info_t *info, const uint8_t *data, size_t len, void *arg)
{
    /* Wi-Fi receive task: copy and return */
}

void start(const uint8_t peer[6])
{
    ipro_now_config_t cfg = IPRO_NOW_CONFIG_DEFAULT();   /* channel 1, 5 MHz, MCS7, auto gain */

    ipro_now_register_recv_cb(on_recv, NULL);
    ipro_now_init(&cfg);                                  /* Wi-Fi started, station not connected */
    ipro_now_add_peer(peer);
}

void send_chunk(const uint8_t peer[6], const uint8_t *buf, size_t len)
{
    ipro_now_send(peer, buf, len, 100);                   /* waits up to 100 ms for a free slot */
}
```

`ipro_now_send()` returns once the MAC has the frame; the send callback reports whether the peer
acknowledged it. Call it from a task below the Wi-Fi task's priority.

## Channel

Both ends must be on the same channel, and the channel decides the speed. In the office where this
was measured, channel 6 was busy 95 % of the time even with neither board sending, and the link
reached only 3 Mbit/s there; channel 1 gave 22-24 Mbit/s (both at 20 MHz).

- `ipro_now_survey()` (`inow survey`) measures how busy channels 1-11 are from the MAC's CCA
  counter. Measured: `ch1 43 ch2 41 ch3 16 ch4 30 ch5 91 ch6 95 ch7 93 ch8 93 ch9 95 ch10 73 ch11 71`.
- Channel 0 in the configuration surveys and takes the least busy channel.
- `ipro_now_seek()` (`inow seek <mac>`) finds the channel a peer is on: it sends hellos to it across
  the channels until the peer's MAC acknowledges one - only a board on that channel can. Measured:
  found on channel 9 after 311 ms, on channel 4 after 239 ms, on the current channel after 3 ms.

So: one end chooses (a fixed channel, or channel 0), the other seeks. **Two ends that each survey on
their own can pick different channels** (seen: 3 and 1).

Every hello names the channel its sender is on; `ipro_now_get_peer_info()` returns it as `channel`
(`inow peers`: `says channel 3`).

## Channel width

`cfg.bandwidth` (or `ipro_now_set_bandwidth()` while running, `inow bw 20|10|5`) makes the channel
5 MHz, 10 MHz or 20 MHz wide. `IPRO_NOW_CONFIG_DEFAULT()`, and so `inow init`, takes **5 MHz**; a
zero-filled `ipro_now_config_t` (`IPRO_NOW_BW_20MHZ` is 0) takes 20 MHz. The narrow widths are IPRO6's private narrowband channel: the
radio's modem, ADC and DAC clocks run at a half or a quarter, so every rate is halved or quartered and
each frame takes 2 or 4 times as long, in a channel 2 or 4 times narrower. The receiver then takes in
2 or 4 times less noise, which in theory is 3 or 6 dB more link budget: about 1.4 or 2 times the
distance in free space at the same power.

**TX power.** On entry the RF code lowers the digital TX gain by 3 or 6 dB (-12 / -24 quarter dB),
because it takes the narrowband resampling to raise the output by as much. Measured by the RSSI at the
other board on the desk, that leaves 10 MHz about 1.5 dB and 5 MHz about 5 dB below 20 MHz, so
`ipro_now_init()` sets -6 and 0 instead (`CONFIG_IPRO_NOW_TX_OFFSET_10` / `_5`), which match 20 MHz:

| Step (quarter dB) | RSSI at the receiver / at the camera |
|---|---|
| 20 MHz | -25 / -23 dBm |
| 5 MHz, -24 (the RF code's) | -30 / -27 dBm |
| 5 MHz, -12 | -28 / -25 dBm |
| 5 MHz, 0 (IPRO NOW's) | -25 / -23 dBm |
| 10 MHz, -12 (the RF code's) | -27 / -25 dBm |

`ipro_now_set_tx_offset()` (`inow txoff 10|5 [qdB]`) changes it while running. This has not been
checked with a power meter yet. At the same power a 5 MHz channel has 6 dB more power density than a
20 MHz one: check the market's limit (for example EN 300 328) before shipping it.

**It is not 802.11.** Only IPRO6 boards at the same width hear each other: a 10 MHz sender and a
20 MHz receiver exchanged nothing (0 of 300 frames, 0 acknowledgements). So all ends of a link use
the same width, and a change goes on all of them (tell the peers first; until they follow, nothing
gets through). Other Wi-Fi devices do not decode these frames but see their energy, and a 5 MHz
channel puts the same power into a quarter of the band: check the power-density limit of the
market's 2.4 GHz rules (for example EN 300 328) before shipping it at full power.

```
inow init 1 mcs7 4 auto 5          start at 5 MHz (both boards)
inow bw 10                         change while running (both boards)
```
You should see: `inow: bandwidth 10 MHz (0)`; `inow stat` and `inow send` print the width the radio
runs after the channel (`channel 1 10 MHz gain rung 3`).

Measured between two IPRO6M EVKs 10 cm apart on channel 1 (2026-11-27), 1400-byte frames, 4 in flight:

| Width | HT MCS7: 3000 frames | lost | 6 Mbps: 1500 frames | lost | peer RSSI |
|---|---|---|---|---|---|
| 20 MHz | 1950 frames/s, 21.8 Mbit/s | 2 | 394 frames/s, 4.4 Mbit/s | 1 | -10 dBm |
| 10 MHz | 1210 frames/s, 13.6 Mbit/s | 7 | 170 frames/s, 1.9 Mbit/s | 5 | -11 dBm |
| 5 MHz | 651 frames/s, 7.3 Mbit/s | 3 | 76 frames/s, 0.86 Mbit/s | 12 | -14 dBm |

("lost" is what the MAC's retries did not get through.) MCS7 keeps more than half of the 20 MHz rate
at 10 MHz because a share of each frame's time (backoff, slot, SIFS) is MAC time that does not scale.

The image link (`LINK_NOW_BW` in `apps/platform/ipro6m_evk_imagelink`), camera JPEG of 6.6-7.3 KB a
frame, 30 s windows, widths changed with `inow bw` on both boards while it ran (the pairing held):

| Width | LCD | lost | camera send per frame | first fragment to screen |
|---|---|---|---|---|
| 20 MHz | 30.0 fps | 0 | 4.8 ms | 17 ms |
| 10 MHz | 29.6 fps | 3 | 9.7 ms | 21 ms |
| 5 MHz | 28.7 fps | 1 | 18.4 ms | 29 ms |

Built with `LINK_NOW_BW = IPRO_NOW_BW_5MHZ` on both boards, the camera surveyed and took channel 3,
the receiver paired 2.2 s after `link rx now`, and showed 30.0 fps with 0 lost over 60 s.

**Range, two positions** (the image link, `apps/platform/ipro6m_evk_imagelink`, all widths changed
from the camera's console with `link bw`; 30 s each after 12 s to settle, the camera stepping its rate
down by itself):

| Width (TX step) | 10 m | the next office, through a wall |
|---|---|---|
| 20 MHz | 27.7 fps, 96 % acknowledged, MCS0-3 | 5.6 fps, 52 %, MCS0 |
| 10 MHz (-6) | 29.8 fps, 97 %, MCS4-7 | 2.2 fps, 39 %, MCS0 |
| 5 MHz (0) | 29.5 fps, 99 %, MCS7 throughout | 1.8 fps, 62 %, MCS0 |
| 5 MHz (-24, the RF code's) | not measured | 0.9-1.0 fps, 23-25 %, MCS0 |

At 10 m the 5 MHz channel holds the top rate where 20 MHz already steps down. Through the wall every
width ends at MCS0, and 20 MHz, whose frames are four times shorter, gets the most frames through:
there the link is limited by something other than the signal level (the camera read the receiver at
-57 to -61 dBm, where MCS0 should not lose a frame), most likely traffic near the receiver that the
camera does not hear. Two positions are not a range curve.

**The 5 MHz image 40 MHz away.** At 5 MHz a receiver also hears a channel 40 MHz away (channel n and
n +- 8), about 36 dB down: a board on channel 3 took 91 of 100 frames sent on channel 11, at -66 dBm
where the same frames arrive at -30 dBm on channel 11 itself, and acknowledged them. Channels 4, 7
and 1 heard nothing, and 10 and 20 MHz have no such image. So at 5 MHz:
- a strong transmitter on the channel 40 MHz away comes in some 36 dB weaker: keep that channel
  clear or move;
- a seek could find the peer on the wrong one of the two. `ipro_now_seek()` at 5 MHz therefore
  waits up to 600 ms for the peer's hello and moves to the channel it names (found on channel 3 from
  channel 11 in 40-80 ms). A peer that sends no hellos (`hello_ms` 0) leaves the first find;
- the image link is not affected: its receiver takes the channel from the camera's announcement
  (it heard the first one on channel 11 and paired on 3).

What the radio needed, found on the two boards:
- `phy_set_narrowband()` (`components/wireless/rf/ipro6_rf/phy/phy.c`) asks for the width;
  `phy_hw_set_channel()`, which the MAC calls with the hardware idle, applies it after the standard
  20 MHz configuration. A move between channels at the same width keeps the clocks scaled. A width
  change is a new remain-on-channel on the same channel, which the PHY now treats as a new channel.
- **Leaving 5 MHz leaves the receiver deaf** (5 to 20 and 5 to 10: 0 of 1000 frames; the transmitter
  still works). Setting and clearing the RX DFE /4 bit (`rf_top_ctrl` bit 3) alone does it; every
  clock register reads back as before, and a modem reset, the PHY clock gate, the RX DFE enable or the
  ADC FIFO edge do not bring it back. An RF block reset (`swrst_cfg0` bit 1) followed by the cold PHY
  init, as after a PDS wake, does: that is what leaving 5 MHz now runs (RF restore from the stored
  calibration, no new calibration; the receiver gain starts again from the top).
- The narrowband clock settings themselves (`rfc_narrowband_set()`) come from the RF test
  command `phy_bandwidth cbw=5|10`.

## Broadcast

`ipro_now_send(ipro_now_broadcast_mac, ...)` reaches every board on the channel that has called
`ipro_now_set_rx_broadcast(true)`, peer or not (`info->broadcast` is set). It is sent once at 6 Mbps,
with no acknowledgement and no retries, so it can be lost: use it for small messages that repeat, such
as a board announcing itself, and unicast for data.

```
inow bcast on                                  receiving board
inow send ff:ff:ff:ff:ff:ff 100 32 100         sending board: 100 broadcasts of 32 bytes, 100 ms apart
```

You should see on the receiving board's `inow stat`: `rx 97 frames 3104 B, broadcast 97, ...`.

Why the frame's BSSID (A3) is `00:00:00:00:00:00`: with one interface the IPRO6 MAC passes a
group-addressed frame only when A3 equals its BSSID register, and an unconnected station's register
is zero. Measured, the same 200 broadcasts with three A3 values: the wildcard `ff:ff:ff:ff:ff:ff` 0
received, the sender's address 0, zero 42 (at the highest gain, see below). So no MAC filter is
changed and no other network's broadcasts come up. A station that has joined an access point since it
started keeps that BSSID (leaving does not clear it): `ipro_now_set_rx_broadcast(true)` then returns
`IPRO_NOW_ERR_WIFI` until the board is reset.

Broadcasts also move the receiver gain (next section), before there is any peer:

| Broadcasts at -14 dBm, 32 bytes | Received |
|---|---|
| Gain driven by peers only (none yet): stays at the highest | 32 % at 50 a second, 34 % at 10 a second |
| Gain driven by broadcasts too (now) | 94 % at 50 a second, 97 % at 10 a second |

## Receiver gain

The IPRO6 front end is tuned for an access point some distance away. Unassociated it stays at its
highest gain, and a peer at arm's length overloads it. `IPRO_NOW_GAIN_AUTO` (default) drives the same
gain ladder an associated station uses from the peers' RSSI; hellos at 6 Mbps (every 200 ms by
default) give it a level even before the data rate gets through. Measured at about -14 dBm:

| Gain | Frames/s | Lost of 3000 |
|---|---|---|
| auto (moved to the low-gain rung) | 2020 | 0 |
| fixed high | 386 | 310 |

`IPRO_NOW_GAIN_LOW` keeps the low-gain rung (peers within a few metres); it also raises the CCA
threshold to -56 dBm, which is what makes a busy channel usable - and is a regulatory question for
products that must meet adaptivity (EN 300 328) limits.

## Frame

An 802.11 action frame, category 127 (vendor specific), OUI 02:49:50 (locally administered):

| Offset | Field |
|---|---|
| 0 | FC 0xD0 0x00 (the MAC sets the retry bit on a retransmission) |
| 4 / 10 / 16 | destination / source / source |
| 24 | category 127, OUI 02:49:50, protocol 0x4E, version 1 and type (0 data, 1 hello) |
| 30 | sequence number, little endian, per sender and destination |
| 32 | payload, up to 1480 bytes; a hello's is the channel its sender is on (1 byte, empty before 2026-11-27, ignored by older receivers) |

A retransmission whose ACK was lost arrives twice; the receiver drops the copy (retry bit set and the
same sequence number as the last frame from that sender).

## Limits

- **Broadcasts are not acknowledged or retried** (see [Broadcast](#broadcast)); a board that joined an
  access point since reset does not take them.
- **No encryption or authentication.** Anyone in range can read the frames and send frames with a
  peer's address. Add your own if the data needs it.
- The station must not be connected to an access point while IPRO NOW runs.
- The channel is held by remain-on-channel, claimed again every 590 s: frames sent in the few
  milliseconds that takes are refused (`IPRO_NOW_ERR_SEND`, counted as `refused`).
- IPRO6 only (it runs on the IPRO6 Wi-Fi stack), and the normal PHY: not with `CONFIG_PHY_LPFW`.
- 10 and 5 MHz are not 802.11 (see [Channel width](#channel-width)). After `ipro_now_deinit()` the
  radio stays at the width until its next channel change (a connection, a scan), which puts it back
  to 20 MHz.
- Not yet tested: a MAC reset while frames are in flight. macsw's `txl_frame_reclaim()` returns a
  descriptor the reset orphaned to the free list without its confirmation; if a raw frame can end
  up there, one transmit slot and one long-frame buffer are lost until reboot.
- Do not call `ipro_now_send()`, `_seek()`, `_survey()`, `_set_channel()` or `_deinit()` from the
  callbacks: they run in Wi-Fi tasks, and these calls refuse (`IPRO_NOW_ERR_STATE`) there.

## What the Wi-Fi stack needed

Found while building this, between two IPRO6M EVKs (2026-11-26/27):

- The receiving LMAC dropped a frame longer than one host buffer (1522 bytes) only after taking a
  host buffer, which it never gave back: each such frame - anyone's on the channel - cost one fhost
  RX buffer until reset, and reception stopped once they were gone (seen with 1532-byte IPRO NOW
  frames). It now checks the length first (`rxl_mpdu_transfer()`, counter `macsw_rxl_drop_too_long`),
  and IPRO NOW keeps its frames within the buffer (1480-byte payload).
- macsw copied a raw management frame into the descriptor's own 384-byte buffer whatever its length:
  a 1400-byte frame overwrote the next descriptors' policy tables (with several frames in flight the
  MAC stopped: `HW_ERR` PT_ERROR + AC_3_TX_DMA_DEAD) and 512 bytes of `tx_agg_desc_arena`. Longer frames
  now go into their own buffers (`CONFIG_WIFI_RAW_LONG_CNT`), which must be in Wi-Fi RAM: the MAC
  never sent a frame placed in the non-cacheable alias of ram_tcm.
- `CFG_TXFRAME_CNT` was only honoured by one of the two `rwnx_config.h` headers, so the LMAC kept 2
  descriptors.
- The remain-on-channel handler never set the bandwidth (the radio could sit at 40 MHz): fixed in
  fhost. Power save doubled the time per frame; IPRO NOW turns it off.
- Raw frames take a rate per frame (`fhost_send_80211_frame_raw()`), and the send path takes
  interrupts off around the LMAC lists it shares with the Wi-Fi task.

## Tests

```
sh components/wireless/ipro_now/test_host/run.sh
```
You should see `test_frame: all passed` (frames, peers, duplicates, channel choice, rates, widths,
the hello's channel).
