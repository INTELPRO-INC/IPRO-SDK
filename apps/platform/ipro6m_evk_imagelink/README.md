# ipro6m_evk_imagelink — camera to LCD over Wi-Fi between two IPRO6M EVKs

tracker/ipro6#76. One IPRO6M EVK films with its OV5640 and sends JPEG frames over Wi-Fi. A second
EVK decodes them band by band straight to its ILI9341 LCD, so no buffer ever holds a whole decoded
picture. Both boards run the same firmware; you choose the role on the BOOT key or in the shell.

The two boards reach each other in one of two ways:

- **IPRO NOW** (the BOOT key, `link tx now`, `link rx now`): no access point and no association. The
  frames go straight from the camera to the receiver as unicast Wi-Fi action frames
  ([components/wireless/ipro_now](../../../components/wireless/ipro_now/README.md)), and the receiver
  pairs with the nearest camera by itself. This is the faster link; see
  [IPRO NOW](#ipro-now-no-access-point).
- **Soft-AP** (`link tx`, `link rx`): the camera opens an access point, the receiver joins it, and the
  frames go as UDP datagrams. The rest of this section describes it.

| Same two EVKs, same desk, 2026-11-27, 60 s each | IPRO NOW | Soft-AP |
|---|---|---|
| Frames on the receiver's LCD | **30 fps** (the camera's full rate) | 12.5 fps |
| Frames lost | **0** of 2168 (and 0 of 18,550 in 10 minutes) | 11 % |
| A frame's first datagram → its last band on the LCD | **18 ms** on average | 68 ms |
| Channel | 3 (the camera chose it) | 6 (fixed) |

```
 camera EVK (OV5640)                                         receiver EVK (ILI9341)
 320x180 YUYV, 30 fps                                        8-row bands -> RGB565 -> DBI DMA
   │ MJPEG encode, Q70, 320x176 (1.5 ms)                            ▲ MJPEG decode, kick mode (16 ms)
   │ room in the TX queue for the whole frame? else skip it        │ display task: oldest of <= 3 waiting
   ▼ 3-10 KB per frame, depending on the scene                     │ network task: socket -> 5 buffers
 UDP 5600, 1400-byte fragments ──── soft-AP IPRO6M-LINK ────▶ reassembly (whole frames only)
 192.168.4.1 (AP + DHCP)        ◀──── "IL-HELLO" every 1 s ──── 192.168.4.2 (fixed address)
```

| Measured 2026-11-26, two EVKs side by side on a desk (RSSI −6 dBm), channel 6 | Result |
|---|---|
| Frames on the receiver's LCD | 22.4–26.8 fps in 25–51 s windows (camera sending 26–28.7 fps) |
| Frames lost (one datagram missing → the whole frame is lost) | 1–2.8 % |
| A frame's first datagram → its last band on the LCD | 36–47 ms on average |
| Decode + colour conversion + panel, per frame | 15.7–16.6 ms (14.4 ms on one board, `evk jpeg loop`) |
| Decode errors | 0 |
| Frame size at Q70 | 3.5 KB (dark room) to 8–10 KB (lit desk) |
| `link rx` → first picture, camera already running | about 6 s, including Wi-Fi start-up |
| Same camera to a PC through an office access point (`link tx lan`) | 25.0 fps over 70 s, 1752/1752 valid JPEG, 1.9 % lost |

The 2.4 GHz channel is shared, and the rate follows it. In one 3-minute run the channel got worse for a
while: retries rose, the camera sent 11.8 fps and the LCD showed 9.8 fps with 5 % lost. The link came
back to 26 fps by itself, without a reset.

**Where the time goes.** Every aggregate (A-MPDU) the camera's soft-AP sends waits about 20 ms for its
block acknowledgement from the receiver; with an office access point at the other end the same
board saw 3.7 ms. The stack keeps one aggregate in flight, so the link manages about 50 aggregates a
second. A frame usually goes out in two, which is the ~27 fps ceiling. Neither the JPEG quality
(Q40–Q70 gave the same rate), the aggregate hold time (1–5 ms), a deeper aggregate pipeline (worse at
4), the receiver's power save nor the crystal trim (capcode 16–48) moved it. The cause is in the Wi-Fi
MAC and is followed up separately.

**How the app copes with a bursty link.**
- *Camera*: the datagrams wait in lwIP's heap until the Wi-Fi sends them. Before a frame is sent, the
  camera waits up to 25 ms for room for all of it, and otherwise skips the frame (`skipped`). Starting
  a frame it could not finish would waste the link on a frame the receiver has to drop.
- *Receiver*: the Wi-Fi often hands over two or three frames within a few ms. A network task keeps the
  socket empty and assembles frames into five buffers. A display task shows them oldest first from a
  queue of three, and skips one only when the queue overflows or it waited more than 50 ms behind a
  newer one (`skipped`, `stale`). The picture never runs far behind the camera. With one task doing
  both, 20 datagrams (about three frames) were seen waiting in the socket. Showing only the newest frame
  cut the LCD to 17 fps of 25 received.

**Why the camera is the access point.** With this Wi-Fi stack, an IPRO6 soft-AP sends to a station
five to ten times faster than it receives from one. `rw_iperf` UDP between two EVKs, two runs:
station → soft-AP 0.28 and 0.75 Mbit/s, soft-AP → station 2.5–3.6 Mbit/s with almost no loss. With the receiver as the AP
the link carried 3–5 fps, so the picture now flows AP → station. The station → AP direction carries
only the 8-byte hello. For the same reason the receiver takes the fixed address `LINK_RX_IP` instead
of DHCP: on the soft-AP its DHCP requests were often lost, and each loss cost a rejoin.

## What you need

| | Camera board | Receiver board |
|---|---|---|
| Board | IPRO6M EVK | IPRO6M EVK |
| Fitted | OV5640 module on the CAM connector, `SW_CAM` on CAM | 2.8" ILI9341 LCD |
| Without the other part | works without an LCD: the blue LED shows the state | works without a camera |

Commands below run from the SDK root. The board's console is the probe's USB serial port at 115200
baud (on macOS use `/dev/cu.*`).

## Steps

1. **Build.**

   ```bash
   make -C apps/platform/ipro6m_evk_imagelink
   ```

   You should see `Generate .../build/build_out/ipro6m_evk_imagelink_IPRO6.bin` at the end.

2. **Flash both boards** with IntelProCube, once per board's port:

   ```bash
   cd <IntelProCube folder> && ./ipro_iot_tool_macos --chipname ipro6 --chip-variant IPRO6S --port <port> --baudrate 2000000 --firmware <SDK>/apps/platform/ipro6m_evk_imagelink/build/build_out/ipro6m_evk_imagelink_IPRO6.bin --pt chips/ipro6/partition/partition_cfg_fw_direct.toml
   ```

   You should see `All Success`. After the reset the LCD shows the start screen
   `IPRO6M IMAGE LINK (NOW)` with `BOOT SHORT: RECEIVER` and `BOOT HOLD: CAMERA`. The BOOT key starts
   the roles over IPRO NOW: for that link go on at [IPRO NOW](#ipro-now-no-access-point). The steps
   below are the soft-AP link, started from the console.

3. **Start the camera**: type `link tx` on its console. The console prints:

   ```
   [link] camera: soft-AP IPRO6M-LINK on 192.168.4.1, waiting for the receiver
   ```

   The blue LED blinks once a second while the camera waits for a receiver.

4. **Start the receiver**: type `link rx` on its console. The LCD shows
   `LOOKING FOR IPRO6M-LINK`, then `WAITING FOR THE CAMERA`, then the picture. The console prints:

   ```
   [link] receiver: looking for the camera's soft-AP IPRO6M-LINK
   [link] receiver on 192.168.4.2, UDP port 5600 (camera's soft-AP IPRO6M-LINK)
   [link] rx: shown 45, skipped 7, lost 2, late 0, bad 0, errors 0, resyncs 0
   ```

   The camera's console adds `[link] camera: receiver at 192.168.4.2`, and its blue LED stays on
   while it sends. Either board can be started first: a receiver started first keeps looking until
   the camera's soft-AP appears.

5. **Check the numbers.** The receiver's LCD shows `RX <fps> FPS <KB> KB` above the picture and
   `FROM 192.168.4.1  LOST <n> OF <m>` below it. On either console, `link stat` prints the totals.
   Receiver:

   ```
   role receiver, ip 192.168.4.2, frames 1444, avg 3487 B, max 4966 B, errors 0 (last 0), skipped 109, not sent 0, queue waits 0 ms (errno 0), Wi-Fi drops 0
   per frame: decode + panel 15666 us (max 38291), first datagram -> on screen 39306 us (max 4271971); skipped stale 3
   rx: packets 4847, frames 1553, lost 14, late 0, dup 0, bad 0, resyncs 0
   ```

   Camera:

   ```
   role camera, ip 192.168.4.1, frames 1552, avg 3481 B, max 4966 B, errors 0 (last 0), skipped 213, not sent 5, queue waits 5698 ms (errno 12), Wi-Fi drops 0
   per frame: encode 1552 us (max 4401), send 4731 us
   ```

   | Field | Camera | Receiver |
   |---|---|---|
   | `frames` | sent | shown on the LCD (`rx: frames` counts the complete ones) |
   | `skipped` | no room in the TX queue for the whole frame within 25 ms | complete but not shown: queue full, or `stale` (waited > 50 ms behind a newer one) |
   | `not sent` | given up part-way: the TX queue stayed full for 300 ms | — |
   | `queue waits` | total time spent waiting for room in the TX queue | — |
   | `lost` | — | incomplete: a datagram never came |
   | `first datagram -> on screen` | — | time from a frame's first datagram to its last band on the LCD (the max includes start-up) |

## IPRO NOW (no access point)

The camera holds one channel and announces itself there. The receiver listens on every channel for
announcements, pairs with the nearest camera that has no receiver yet, and says hello every second.
The camera then sends to it. Nothing is joined, nothing is addressed by IP, and no address has to be
typed in.

```
 camera EVK                                                     receiver EVK
 channel: LINK_NOW_CHANNEL, or 0 = the least busy at start      pairing: listens 400 ms on each of
 "IL-CAM" broadcast: 60 a second without a receiver,  ────────▶ channels 1..11 for "IL-CAM", takes the
   1 every 0.5 s while it sends (state + its channel)           strongest free camera (one stronger
   │ JPEG, 1400-byte fragments (same datagrams as UDP)          than -45 dBm at once)
   ▼ ipro_now_send(), up to 4 in flight                         ▲ IPRO NOW receive callback: reassembly
 unicast action frames, HT MCS7, MAC ACK + retries ─────────────┘ straight into the frame buffers
 fragments not acknowledged: sent again (2 rounds)   ◀──────── "IL-HELLO" every 1 s (names the receiver)
```

The link runs on a **5 MHz channel by default** (`LINK_NOW_BW`): measured 28.7-30 fps, 0-1 frames
lost a minute, a frame on the screen 29 ms after its first fragment, with 6.6-7.3 KB frames. The
numbers below were taken at 20 MHz.

What makes it faster than the soft-AP: each fragment is one frame with its own MAC acknowledgement,
so there is no aggregate waiting ~20 ms for a block acknowledgement, and up to 4 frames are in flight.
The camera sends a frame in 5-6 ms and is back for the next one long before the camera has it.

Measured 2026-11-27, two EVKs side by side (RSSI −11 to −14 dBm), Q70, 11.4-12.9 KB per frame:

| | Result |
|---|---|
| Frames on the receiver's LCD | 30 fps, the camera's full rate |
| Frames lost, without sending again | 0.9 % (19 of 2148); 0.6 % of the fragments were not acknowledged after all of the MAC's retries |
| Frames lost, sending again (default) | 0 in a 10-minute soak: 18,550 frames sent, 18,550 shown; 218 of 165,928 fragments sent again |
| A frame's first datagram → its last band on the LCD | 18-20 ms on average |
| `link rx now` → paired, camera already running | 1.4 s in 4 of 4 tries with the camera on channel 11 (busy), 2.5 s in 5 of 5 on channel 3. The camera takes the receiver 0-1 s later |
| Receiver started first, camera 6 s later | paired 6.8 s after the camera was up |
| Camera reset mid-stream, then `link tx now` again | it came back on another channel (11 → 1); the receiver found it 3.1 s after it was up, 1 frame lost |

Steps 1-2 above (build and flash) are the same. Then:

1. **Start the camera**: hold BOOT on the camera board for about one second, or type `link tx now`
   on its console. (On a board whose eFuse boot pin is GPIO2, the BOOT key, holding BOOT while it
   powers up or resets enters download mode instead.) It measures how busy channels 1-11 are (about
   2 s) and takes the quietest. You should see:

   ```
   [link] camera: IPRO NOW on channel 11, mac c2:74:15:00:01:3d, waiting for the receiver
   ```

   Its LCD shows `IPRO NOW CHANNEL 11`, `WAITING FOR THE RECEIVER` and its address. The blue LED
   blinks once a second while it waits.

2. **Start the receiver**: short-press BOOT on the receiver board, or type `link rx now`. You should
   see, within a few seconds:

   ```
   [link] receiver: IPRO NOW, pairing with the nearest camera
   [link] receiver: listened 957 ms, 1 announcements, the first on channel 11 after 935 ms
   [link] receiver: paired with camera c2:74:15:00:01:3d
   [link] receiver: camera c2:74:15:00:01:3d on channel 11
   [link] rx: shown 132, skipped 0, lost 0, late 0, bad 0, errors 0, resyncs 0
   [link] rx now: datagrams 1190, dups 0, channel 11, gain rung 3, camera rssi -14 dBm, linked
   ```

   The LCD shows `LOOKING FOR A CAMERA`, then the picture, with `RX 30.0 FPS 12 KB` above it and
   `FROM c2:74:15:00:01:3d  LOST <n> OF <m>` below. `gain rung 3` means IPRO NOW has moved the
   receiver front end to low gain for a board this close. The camera's console adds
   `[link] camera: receiver c2:74:15:00:01:13`, and its blue LED stays on.

3. **Check the numbers.** Every 5 s the camera prints

   ```
   [link] tx now: datagrams 20913, acked 20834, not acked 79, resent 70, refused 0, channel 3, gain rung 3
   ```

   and `link stat` on either board prints the totals as in step 5 above. Over IPRO NOW the camera's
   `skipped` stays 0: a busy channel slows the camera task down instead, and the next frame it
   encodes is the newest.

**One particular camera.** `link rx now <camera mac>` (the address the camera prints) looks only for
that camera, by seek, without listening for announcements. For the BOOT key, put it in
`link_local_config.h` (see "Development with a PC" for the file) and rebuild:

```c
#define LINK_NOW_CAM_MAC "c2:74:15:00:01:3d"
```

**How pairing behaves**

- Either board can be started first: the receiver keeps listening until a camera is on a channel.
- Nearest wins: of the free cameras heard in one pass over the channels, the strongest. One stronger
  than −45 dBm (next to the receiver) ends the pass at once.
- A camera serves the first receiver that says hello for as long as it keeps saying it. It announces
  itself as busy, a pairing receiver never takes a busy camera, and the camera ignores another
  receiver's hellos meanwhile. So two pairs in one room keep to themselves. If two receivers pick the
  same camera at the same moment, the one the camera does not serve gets no pictures for 3 s and
  looks for another camera.
- If the camera goes away (3 hellos in a row not acknowledged and none for 3 s), the receiver looks
  for it again: by its address first (it may be on a new channel), then by listening, which finds it
  or another free camera.
- A receiver that has joined an access point since it was reset cannot take announcements (its MAC
  keeps the access point's BSSID): it prints `cannot take announcements`, its LCD says
  `CANNOT PAIR / RESET THIS BOARD`. Reset it, or give the camera's address.
- `LINK_BOOT_NOW 0` in `link_local_config.h` makes the BOOT key start the soft-AP link instead.

### At the edge of range

Through a wall the link loses frames long before it stops: on 5 MHz, with the receiver in the next
office (−59 dBm at the camera), 100 short frames from the camera came back acknowledged 30 % of the
time at HT MCS7, 79 % at MCS3 and 82 % at 6 Mbps. So the link does not keep one rate:

- The camera steps its data rate down the ladder MCS7, MCS5, MCS4, MCS3, MCS2, MCS1, MCS0 while
  more than 1 fragment in 10 stays unacknowledged after the MAC's retries, and tries the next faster
  rate after 1 s with none lost (2, 4, up to 8 s after each try that failed). Each step prints
  `[link] camera: data rate MCS7 -> MCS5 (12 of the last 35 fragments lost)` (a decision is taken
  every 32 fragments or more, about five frames), and the `tx now`
  line shows the rate in use. `LINK_NOW_RATE` is the fastest it uses; `LINK_NOW_RATE_ADAPT 0` keeps
  that one.
- The receiver sends its hellos, the only frames it sends, at 6 Mbps (`LINK_NOW_RX_RATE`).
- A paired camera counts its receiver as there while either the image link's hello or IPRO NOW's own
  (every 200 ms, 6 Mbps) reaches it, and the receiver counts the camera's datagrams as being on its
  channel: neither gives up on the other while pictures still get through.
- The time the camera waits for a burst's acknowledgements grows with the air time of the rate and
  width in use (a 1400-byte fragment at MCS0 on 5 MHz is on the air 7 ms).

At the slower rates fewer frames a second fit: 5 MHz carries about 7 Mbit/s at MCS7 and about
1.5 Mbit/s at MCS0, against 2 Mbit/s for 30 frames of 8.5 KB.

**Changing the width of a running pair.** `link bw <20|10|5> [qdB]` on the camera sends `IL-BW` to its
receiver (up to 5 tries); once the receiver's MAC has acknowledged it, both change, and `qdB` also sets
the TX gain step of the narrow widths (`ipro_now_set_tx_offset()`; IPRO NOW's defaults are -6 at
10 MHz and 0 at 5 MHz). You should see on the camera
`[link] camera: receiver c2:74:15:00:01:13 takes 10 MHz; changing too`, and on the receiver
`[link] receiver: the camera asks for 10 MHz`. A receiver that hears nothing from the camera for 6 s
after a change (the acknowledgement was lost and the camera stayed) goes back. The change is not
stored: at power-up both start at `LINK_NOW_BW` again.

Measured with it, 30 s each (the camera's console; frames sent and fragments acknowledged):

| Width (TX step) | 10 m | the next office, through a wall |
|---|---|---|
| 20 MHz | 27.7 fps, 96 %, MCS0-3 | 5.6 fps, 52 %, MCS0 |
| 10 MHz (-6) | 29.8 fps, 97 %, MCS4-7 | 2.2 fps, 39 %, MCS0 |
| 5 MHz (0) | 29.5 fps, 99 %, MCS7 | 1.8 fps, 62 %, MCS0 |
| 5 MHz (-24) | not measured | 0.9-1.0 fps, 23-25 %, MCS0 |

Through the wall even 20 MHz at MCS0 loses half the fragments while the camera reads the receiver at
-57 to -61 dBm, so it is not the signal level alone; see the IPRO NOW README.

### Pairing kept across power cycles

Once a camera and a receiver have linked over IPRO NOW, each board stores the pairing in flash: its
role, the other board's address and the camera's channel (EasyFlash, the 24 KB at `0x1F8000` that
the no-boot2 layout leaves free, so flashing new firmware keeps it). From then on, at every power-up
or reset:

- the camera starts by itself on the stored channel (no survey) and serves only its receiver: it
  announces itself as busy and ignores other receivers' hellos;
- the receiver starts by itself and looks only for its camera, from the stored channel.

There is nothing to press. You should see on each console, the first line about 1.3 s after
power-up and the second 1-3 s later:

```
[link] paired: this board is the receiver, with c2:74:15:00:01:3d, channel 11: starting by itself (`link forget`, or BOOT held 3 s, unpairs)
[link] receiver: camera c2:74:15:00:01:3d on channel 11
```

and on the camera `[link] camera: receiver c2:74:15:00:01:13`, then the picture. The first time two
boards link, each prints `paired with ... kept across power cycles` once.

Measured 2026-11-27 on the two EVKs (reset by `tools/probe_dl.py <port> reset`):

| Reset | Receiver has found the camera | Camera serves the receiver |
|---|---|---|
| Both boards (3 tries) | 2.3-4.0 s after the reset | 4.0-4.2 s after; then 30 fps |
| Camera only | (it never lost the pairing) | 3.3 s after; 30 fps |
| Receiver only | 1.2 s after | at once; 30 fps |

To unpair, so that a board pairs anew (or takes the other role):
- `link forget` on its console, then reset it; or
- hold BOOT for 3 s while it runs, then release it: it forgets the pairing and restarts. It waits
  for BOOT to be released before restarting, because on a board whose boot pin is GPIO2 a reset with
  BOOT held would enter download mode.

Either way the board then shows the start screen again. Unpair both boards of a pair: a receiver
that still has its pairing keeps looking for that camera only. `link pair` shows what is stored.
`LINK_AUTO_RECONNECT 0` turns all of this off. Only the IPRO NOW roles are kept, not the soft-AP or
LAN ones.

Not tested yet: a power cut (rather than a reset) in the middle of the one flash write a pairing
takes (EasyFlash keeps the old record until the new one is complete), the 3 s BOOT hold by hand, and
a third board trying to take a paired camera.

### Shell command

| Command | What it does |
|---|---|
| `link rx` / `link rx lan` | Receiver on the camera's soft-AP / on `LINK_LAN_SSID` |
| `link rx now` | Receiver over IPRO NOW, pairing with the nearest free camera (also BOOT short) |
| `link rx now <camera mac>` | Receiver over IPRO NOW, looking only for that camera |
| `link tx` / `link tx lan <ip>` | Camera with its own soft-AP / on `LINK_LAN_SSID`, sending to `<ip>` |
| `link tx now` | Camera over IPRO NOW, announcing itself, sending to the receiver that says hello (also BOOT hold) |
| `link join` / `link join lan` | Station only, no stream: for measuring the link with `rw_iperf` |
| `link q <1-100>` | JPEG quality (default `LINK_QUALITY`, 70) |
| `link preview <0\|1>` | Camera: also show the sent picture on its own LCD (default 1; 0 on a board without one) |
| `link flip <0\|1>` | On the camera: turn the picture over on both LCDs (default `LINK_CAM_VFLIP`). On the receiver: turn its whole LCD round, text and picture (default `LINK_LCD_ROTATE`) |
| `link stat` | Totals, as in step 5 |
| `link bw <20\|10\|5> [qdB]` | On the camera: change the pair's channel width (and the TX step of 10 / 5 MHz) together; see "At the edge of range" |
| `link pair` | The stored pairing: `paired: this board is the camera, with <mac>, channel <n>`, or `not paired` |
| `link forget` | Remove the stored pairing; after a reset the board shows the start screen. A camera takes any receiver again at once |

A role is set once per boot: reset the board to change it.

## Development with a PC

`tools/wifi/imagelink/imagelink.py` stands in for either board (standard-library Python, see
[its README](../../../tools/wifi/imagelink/README.md)). The PC and the board share an existing
network:

```bash
cp apps/platform/ipro6m_evk_imagelink/link_local_config.h.example apps/platform/ipro6m_evk_imagelink/link_local_config.h
```

Edit `LINK_LAN_SSID` and `LINK_LAN_PSK` in it and rebuild. The file is gitignored: the password never
reaches the repository.

- **Camera → PC**: on the PC `python3 tools/wifi/imagelink/imagelink.py recv --save frames`; on the
  camera board `link tx lan <PC address>`. The PC prints one line a second
  (`30.0 fps  9.4 KB  lost 17 ...`) and saves the frames as `.jpg`.
- **PC → receiver**: on the receiver board `link rx lan` (it prints its address); on the PC
  `python3 tools/wifi/imagelink/imagelink.py send --to <board address> --dir frames`.

## Measuring the link

With `CONFIG_WIFI_IPERF=y` (set in this app's `.config`), any two boards can measure the Wi-Fi link
without the picture stream:

```
camera board:    link tx                        (soft-AP up; it sends nothing until a receiver says hello)
second board:    link join                      -> [link] joined IPRO6M-LINK, ip 192.168.4.2 (no stream; measure with rw_iperf)
second board:    rw_iperf -s -u -i 2
camera board:    rw_iperf -c 192.168.4.2 -u -b 6M -t 10 -i 2
```

Swap `-s` and `-c` (client `-c 192.168.4.1` on the second board) to measure the station → AP
direction.

## Settings

`src/link_config.h` holds the defaults. Any of them can be overridden in `link_local_config.h`:

| Setting | Default | |
|---|---|---|
| `LINK_AP_SSID` / `LINK_AP_PSK` | `IPRO6M-LINK` / `ipro6m-link` | the camera's soft-AP (WPA2) |
| `LINK_AP_CHANNEL` | 6 | |
| `LINK_RX_IP` | `192.168.4.2` | the receiver's fixed address; DHCP leases are .100–.109 |
| `LINK_QUALITY` | 70 | JPEG quality at start-up; `link q` changes it |
| `LINK_CAM_VFLIP` | 0 | camera: 1 = draw the picture bottom-up on both LCDs (the board library's default, for a camera module that sits upside down); `link flip` on the camera changes it |
| `LINK_LCD_ROTATE` | 1 | receiver: 1 = its whole LCD turned round 180° (text and picture), for a board looked at the other way up; `link flip` on the receiver changes it |
| `LINK_LAN_SSID` / `LINK_LAN_PSK` | empty | only for the `lan` modes |
| `LINK_NOW_CHANNEL` | 0 | IPRO NOW: the camera's channel, 1–11, or 0 = the least busy when it starts |
| `LINK_NOW_RATE` | `IPRO_NOW_RATE_MCS7` | IPRO NOW: the camera's data rate, the fastest one with `LINK_NOW_RATE_ADAPT` (see "At the edge of range") |
| `LINK_NOW_RATE_ADAPT` | 1 | camera: step the rate down to MCS0 while fragments go unacknowledged, and back up; 0 = always `LINK_NOW_RATE` |
| `LINK_NOW_RX_RATE` | `IPRO_NOW_RATE_6M` | receiver: the rate of its hellos, the only frames it sends |
| `LINK_NOW_BW` | `IPRO_NOW_BW_5MHZ` | IPRO NOW channel width: IPRO6's narrow 5 MHz channel (more range, a quarter of the rate; 28.7-30 fps measured), `IPRO_NOW_BW_10MHZ`, or the standard `IPRO_NOW_BW_20MHZ`. Both boards must be built the same, and a board built before this setting existed (20 MHz) does not hear a 5 MHz one. `inow bw 20\|10\|5` on both changes it while running |
| `LINK_NOW_RESENDS` | 2 | IPRO NOW: rounds of sending again the fragments the receiver did not acknowledge |
| `LINK_BOOT_NOW` | 1 | the BOOT key starts the roles on IPRO NOW; 0 = on the soft-AP |
| `LINK_NOW_CAM_MAC` | not set | the receiver started by BOOT looks only for this camera instead of pairing |
| `LINK_AUTO_RECONNECT` | 1 | IPRO NOW: keep the pairing in flash and start the paired role by itself at power-up (see "Pairing kept across power cycles"); 0 = off |

IPRO NOW needs these lines in `.config`, which this app has: `CONFIG_COMPONENTS_IPRO_NOW_ENABLE=y`,
`CONFIG_WIFI_RAW_LONG_CNT=4`, `CONFIG_WIFI_RAW_TXFRAME_CNT=6`. The stored pairing needs
`CONFIG_EASYFLASH4=y`, `CONFIG_EASYFLASH4_FIXED_PARTITION=y`,
`CONFIG_EASYFLASH4_FIXED_PARTITION_OFFSET=2064384` (0x1F8000) and
`CONFIG_EASYFLASH4_FIXED_PARTITION_SIZE=24576`.

The picture is the middle 320×176 of the camera's 320×180, because 4:2:2 JPEG needs a height that is
a multiple of 8.

## Protocol

`src/link_proto.h` has the datagram layout; `tools/wifi/imagelink/linkproto.py` is the same in
Python. Each datagram is a 16-byte big-endian header plus up to 1400 bytes of one JPEG:

| Offset | Field |
|---|---|
| 0 | `u16` magic `0x494C` ("IL") |
| 2 | `u8` version 1 |
| 3 | `u8` flags: bit 0 = picture upside down |
| 4 | `u16` frame id (wraps) |
| 6 | `u8` fragment index |
| 7 | `u8` fragment count (at most 32) |
| 8 | `u32` JPEG length |
| 12 | `u16` width |
| 14 | `u16` height |

Over IPRO NOW the same datagrams are the payload of one IPRO NOW frame each, from the camera's
address to the receiver's; the hello is the same 8 bytes. The camera's announcement is an IPRO NOW
broadcast of 9 bytes: `IL-CAM`, version 1, state (0 = no receiver, 1 = sending to one) and the
camera's channel, which the receiver uses: a camera this close is also heard on the channels next to
its own. A fragment the camera sends again arrives
twice when only its acknowledgement was lost; the receiver counts it as `dup` or `late` and drops it.

The receiver shows a frame only when every fragment arrived. A newer frame id abandons an unfinished
frame and an older id is ignored, so nothing is ever late on the screen. After 16 late datagrams in a
row the receiver assumes the sender restarted and follows it. The receiver sends the 8 bytes
`IL-HELLO` to the camera every second. The camera sends to whoever said hello last, and goes back to
waiting after 3.5 s without one.

## Tests

```bash
sh apps/platform/ipro6m_evk_imagelink/test_host/run.sh
python3 -m unittest discover -s tools/wifi/imagelink/tests
```

You should see `OK: link_proto 68 checks, 0 failed`, `link_pair_test: all passed`,
`link_rate_test: all passed` and `OK` (10 tests).
None needs a board.

## Troubleshooting

| Symptom | Cause | Fix |
|---|---|---|
| Receiver stays on `LOOKING FOR IPRO6M-LINK` | The camera is not running or is out of range | Start the camera (`link tx`). Its console must show `soft-AP IPRO6M-LINK on 192.168.4.1`. |
| Camera console: `camera start failed`; its LCD: `CAMERA NOT FOUND` | No OV5640, or `SW_CAM` not on CAM | Fit the module and set the switch, then reset. |
| `link stat` on the camera: `skipped` / `not sent` rise fast, the LCD rate drops | The Wi-Fi TX queue stays full: a busy channel, a weak signal, or the receiver left | Try another `LINK_AP_CHANNEL` away from other 2.4 GHz networks; bring the boards closer if they are far apart. A lower quality does not help here: the link is limited by aggregates per second, not by bytes. |
| Camera console: `no word from the receiver for 3500 ms, waiting` | The receiver was reset or left the soft-AP | It resumes by itself when the receiver comes back. |
| `link tx lan` / `link rx lan`: `Wi-Fi failed`; LCD: `CHECK LINK_LAN_SSID` | `link_local_config.h` is missing or wrong | Steps under "Development with a PC". |
| `link rx`: `a role is already running: reset to change` | A role was already chosen in this boot | Reset the board. |
| `link rx now`: LCD stays on `LOOKING FOR A CAMERA` | No camera runs IPRO NOW (`link tx now`), or every camera in range already has a receiver | Start a camera, or reset the receiver the camera serves. |
| `link rx now <mac>`: LCD stays on `LOOKING FOR THE CAMERA` | That camera is not running `link tx now`, or the address is not the camera's | Check the address against the camera's `[link] camera: IPRO NOW on channel ..., mac ...` line. |
| Receiver LCD: `CANNOT PAIR / RESET THIS BOARD` | It joined an access point since its last reset (`link rx`, `link join`) | Reset it, then `link rx now`. |
| IPRO NOW: `not acked` and `resent` rise fast, `lost` grows | A busy channel or a weak signal | Set `LINK_NOW_CHANNEL` to a quieter channel, or bring the boards closer. To see how busy each channel is, on a board that has no role yet: `inow init 1`, then `inow survey`, then reset it. |
| A board starts a role by itself at power-up that you did not want | It is paired (`link pair`) | `link forget`, or hold BOOT 3 s, then reset. |
| A paired receiver stays on `LOOKING FOR THE CAMERA` | Its camera is off, or was unpaired and serves another receiver | Start the camera, or unpair the receiver too (`link forget`) and pair again. |
| A board stays silent after a reset, no start screen | Its eFuse boot pin is GPIO2 (the BOOT key) and GPIO2 was high at reset: download mode | Release BOOT and reset it again (RST, or `python3 tools/probe_dl.py <port> reset`). |
