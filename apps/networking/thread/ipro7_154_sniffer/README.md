# ipro7_154_sniffer — 802.15.4 sniffer for Wireshark

An IPRO7 board receives every 802.15.4 frame on one channel (11–26) and sends it to the PC over
the console UART. IPRO Workbench (**IPRO → 802.15.4 Packet Capture (Wireshark)…**) or its serial
helper writes the frames to a pcapng file that Wireshark opens, with the channel, RSSI and LQI of
each frame.

The radio runs promiscuous with auto-ACK off: the sniffer never transmits, so it does not disturb
the network it listens to. Frames with a bad FCS are kept by default (Wireshark marks them).

## Build and flash

```bash
make -C apps/networking/thread/ipro7_154_sniffer
```

Flash `build/build_out/ipro7_154_sniffer_IPRO7.bin` as any application (IPRO Workbench: select the
application, then **Build, Flash and Monitor**). The console runs at **2,000,000 baud**
(`CONFIG_PLATFORM_UART_BAUDRATE`); a monitor at 115200 shows nothing readable.

Built 2026-11-28 (EVB configuration): flash 109,256 B (10.4 %), OCRAM 57,808 B (22.1 %), HBNRAM 2,460 B (60.1 %).

## Capture

In IPRO Workbench: open the page, pick the probe's UART port and the channel, **Start Capture**,
then **Stop**. The file goes to `~/IPRO/captures/802154-ch<N>-<date>-<time>.pcapng` unless another
file is chosen, and Wireshark opens it when it is installed.

Without the IDE, the serial helper (in the Workbench's `tools/ipro-serial`, run with the app's own
runtime as `ELECTRON_RUN_AS_NODE=1 <Workbench executable> ipro-serial.js`, or with Node 22+):

```bash
node ipro-serial.js capture --port /dev/cu.usbmodem1102 --channel 15 --out ch15.pcapng
```

Type `stop` (or Ctrl+C) to end it; `channel 20` moves to another channel while it runs.

## Shell commands

| Command | |
|---|---|
| `sniff start [11-26]` | start capturing (on that channel) |
| `sniff stop` | stop; the receiver is switched off |
| `sniff ch <11-26>` | change the channel, also while capturing |
| `sniff status` | print the state and send a STATUS record |
| `sniff badfcs on\|off` | keep frames with a bad FCS (default on) |
| `sniff multirate on\|off` | also receive the IPRO 500K / 1M / 2M rates (frames up to 127 bytes) |
| `sniff rx std\|cont` | `cont`: the PHY stays in continuous RX (enhanced promiscuous mode) |

The host types each command one character at a time: the SDK shell drops a line that arrives in one piece.

## Stream format (protocol version 1)

Binary records and shell text share the UART. Every record is

```
A5 15 | type u8 | len u16 | payload[len] | crc u16
```

little endian, `crc` = CRC-16/CCITT-FALSE (poly 0x1021, init 0xFFFF) over `type`, `len` and the
payload. A reader looks for `A5 15`, checks the length (at most 271) and the CRC, and on a failure
resumes the search one byte after that sync: bytes lost on the link cost the records they touch.

**FRAME** (type 0x01), one received frame:

| Offset | Size | Field |
|---|---|---|
| 0 | 4 | sequence number: every frame since `sniff start`, sent or dropped; a gap = frames lost |
| 4 | 8 | timestamp, µs on the 802.15.4 MAC clock, end of the SFD |
| 12 | 1 | channel |
| 13 | 1 | RSSI, dBm (signed) |
| 14 | 1 | LQI |
| 15 | 1 | flags: bit 0 FCS good; bits 1–2 data rate (0 = 250K, 1 = 500K, 2 = 1M, 3 = 2M); bit 3 timestamp estimated (see below) |
| 16 | n | PSDU as received, FCS included (n = PHR value) |

**STATUS** (type 0x02), on start, stop, channel or option change, `sniff status`, and once a second while capturing:

| Offset | Size | Field |
|---|---|---|
| 0 | 1 | protocol version (1) |
| 1 | 1 | 1 = capturing |
| 2 | 1 | channel |
| 3 | 1 | options: bit 0 bad-FCS frames kept, bit 1 multi-rate, bit 2 continuous RX |
| 4 | 8 | MAC clock now, µs (the host maps board time to wall time with it) |
| 12 | 4 | frames sent since start |
| 16 | 4 | frames dropped: the ring was full (UART too slow) or a UART write gave up |
| 20 | 4 | frames with a bad FCS since start |

The encoder is `src/sniffer_proto.c`; `sh test_host/run.sh` checks it on the PC.

## How it works

- `rf_set_bz_mode(ZB_ONLY)` before `ieee802154_init()`, else the demodulator stays in BLE mode and hears nothing.
- `ieee802154_init()` with `.promiscuous = true`, `.auto_ack = false` (no imm-ACK, and the HAL arms no Enh-ACK); `lmac154_enableRxPromiscuousMode()`
  picks standard or continuous RX. In promiscuous mode the lmac154 interrupt re-arms RX after every frame, ACKs of other
  devices included.
- Frames with a bad FCS: the MAC normally drops them silently. `ieee802154_hal_set_rx_bad_fcs_observer()`
  (HAL) sets the RX accept policy to "all" and hands those frames to the application.
- Timestamps: the end of the SFD from the MAC's RX_END time minus the air time. A reception that fails its
  CRC does not always latch RX_END, so for those frames the HAL takes RX_START + 159 µs when RX_END is older
  than RX_START. As a last guard, a timestamp more than 20 ms older than the radio interrupt is replaced by the
  interrupt's time minus the air time and flag bit 3 is set (Workbench adds a packet comment in the pcapng).
- The radio interrupt copies each frame into a ring of `CONFIG_SNIFFER_RING_SLOTS` (32) slots; a task writes
  them to UART0 between console lines (`CONFIG_NEWLIBC_CONSOLE_GUARD`). A full ring drops the frame and counts it.

## Board test (2026-11-28)

IPRO7AI Reef V4 through the IPRO Debug Probe UART, this image (EVB configuration, `partition_cfg_2M.toml`),
IntelProCube 0.7.0.1, the PC side `ipro-serial capture`:

- Boots and answers at 2 Mbaud; `sniff stop` / `badfcs` / `start` each confirmed by a STATUS record.
- Channel 15 for 20 s: 5 frames (all bad FCS, office 2.4 GHz noise); 0 missing, 0 dropped, 0 link errors.
- Channels 11 → 26 changed every 3 s while capturing: every `sniff ch` confirmed; 8 frames, one with a good FCS:
  a Thread MLE frame on channel 24 (fe80::… → ff02::1, 113 B) that Wireshark decodes; 0 missing, dropped or
  link errors.
- Wireshark 4.6 (capinfos, tshark) reads both files as "IEEE 802.15.4 Wireless with TAP pseudo-header" with
  channel, RSSI and LQI. The good frame's timestamp matched the PC clock within 14 ms.
- Found there: some bad-FCS frames carried an RX_END time seconds old (identical for frames 12 s apart); hence
  the RX_START fallback and the 20 ms guard above.
- With that fix, same board and day: channel 24 → 16 → 24 over 63 s gave 11 frames, all with a good FCS, their
  times increasing and matching when they arrived; channels 14–19, 7 s each over 90 s, gave 17 frames (15 with
  a bad FCS) with strictly increasing times, no repeats, each inside its channel's dwell. One frame carried the
  estimated-timestamp flag and shows its packet comment in Wireshark.

## Limits

- The 32-bit RX timestamp is widened against the 64-bit MAC clock; the PC places it in wall time from the
  STATUS of the start (accurate to the USB latency, a few ms; spacing between frames is exact).
- Frames longer than 127 bytes at the IPRO high rates need `CONFIG_IEEE802154_HIGH_RATE=y`.
- 802.15.4 2.4 GHz O-QPSK only; no Sub-GHz, no BLE.
