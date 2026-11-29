# ipro6m_evk_bench — Wi-Fi throughput and power measurement on the IPRO6M EVK

Firmware for measuring the IPRO6M EVK V1.0: Wi-Fi throughput with iperf 2 (TCP and UDP, both
directions) and the chip's current in seven power states, from full-speed CPU down to hibernate.
The PC side, which runs iperf and a power analyser and writes the result tables, is
[`tools/ipro6m_evk_bench`](../../../tools/ipro6m_evk_bench/README.md).

| Command | What it does |
|---|---|
| `bench` / `bench info` | Firmware version, chip, package, flash, MAC, sleep clock, free heap, Wi-Fi link |
| `bench join <ssid> [password]` | Join a 2.4 GHz network with DHCP (WPA2/WPA3 or open). Quote an SSID with spaces: `bench join "My AP" pw` |
| `bench leave` | Disconnect |
| `bench pwr` | List the power states |
| `bench pwr <state> [seconds]` | Hold one power state, 1–3600 s, default 30 |
| `iperf ...` | iperf 2 compatible client and server on port 5001 (`iperf -s`, `iperf -c <ip>`, `-u`, `-b <Mbit/s>`, `-t`, `-i`; `iperf -a` stops it) |
| `wifi_scan`, `wifi_state`, `wifi_sta_rssi`, `free`, `ps`, `reboot` | The SDK's own shell commands |

## Power states

| State | Wi-Fi | CPU | What it is for |
|---|---|---|---|
| `cpu` | not connected | busy loop at 240 MHz | the highest current without the radio |
| `idle` | not connected | waits for interrupts (WFI) | run mode with nothing to do |
| `rx` | connected, power save off | idle | the receiver always on (worst case while connected) |
| `ps` | connected, Wi-Fi power save | idle, no PDS | the radio sleeps between beacons, the chip stays powered |
| `dtim1` … `dtim10` | connected, DTIM standby | PDS between wakes | the standby current of a connected product: PDS, waking for every n-th beacon |
| `pds` | not connected | PDS, timer wake | sleep with RAM kept; the chip restarts afterwards |
| `hbn` | off | hibernate | the lowest current; the chip restarts when the time is up |

Every state prints one start line and one end line, so a script (or you, with a meter) knows when it
is held:

```
ipro /> bench pwr dtim10 20
bench: pwr dtim10 start hold 20 s
bench: pwr dtim10 end 20009 ms ok
bench: pwr dtim10 pds_wakes 3 parks 2
```

`pds_wakes` counts the wakes of the main firmware from PDS; listening to each beacon is done by the
low-power stage-1 image and is not counted. `parks` is the number of standby stretches.

- `idle`, `cpu`, `pds` and `hbn` disconnect first if the board is on a network; `rx`, `ps` and
  `dtim<n>` need `bench join` first.
- DTIM standby sleeps in stretches of at most 15 s and sends one ARP announcement between them, so
  the access point does not drop a silent station. The association listen interval is 10 beacons,
  which covers every `dtim<n>`.
- `hbn` has no end line: the chip restarts and prints its banner with `bench: boot reason Power-On`.
- `pds` prints its end line and then restarts the chip (`bench: boot reason Software`): PDS powers the
  radio down, and without an association there is nothing to restore it from, so a scan after it never
  completes.
- The console's UART is off in PDS and in hibernate: typing during a hold does nothing, and the
  shell answers again when the state ends.
- The IPRO6M EVK has no 32.768 kHz crystal, so sleep timing uses the chip's RC oscillator
  (`CONFIG_LP_FORCE_RC32K=y`).

## Build

From the SDK root:

```bash
make -C apps/platform/ipro6m_evk_bench
```

You should see the link end with the memory table and
`apps/platform/ipro6m_evk_bench/build/build_out/ipro6m_evk_bench_IPRO6.bin` (about 1.1 MB):

```
Memory region         Used Size  Region Size  %age Used
           flash:     1128124 B         2 MB     53.79%
         ram_tcm:       95168 B       280 KB     33.19%
        ram_wifi:      153088 B       160 KB     93.44%
```

The build also builds the low-power stage-1 image (`apps/platform/ipro6_lpfw`) and embeds it.
The low-power code itself is `apps/platform/ipro6_demo/demo/soc/lowpower`, the same as
`ipro6_tls_upload_bench`.

## Flash

With IntelProCube (0.7.0.1 or later), from the tool's folder, the IPRO Debug Probe on J_UART:

```bash
./ipro_iot_tool_macos --chipname ipro6 --chip-variant IPRO6S --port /dev/cu.usbmodemXXXX --baudrate 2000000 --pt chips/ipro6/partition/partition_cfg_fw_direct.toml --firmware <SDK>/apps/platform/ipro6m_evk_bench/build/build_out/ipro6m_evk_bench_IPRO6.bin
```

You should see `[All Success]` at the end. The tool exits with 0 even when it fails, so look for
that line. Close every other program that has the port open first.

## Try it

Open the console at 115200 baud (on macOS `/dev/cu.*`, not `/dev/tty.*`). After a reset:

```
IPRO6M EVK bench firmware 1.0.0 (Wi-Fi performance and power measurement)
bench: boot reason Power-On
bench: type "bench help"
bench: wifi ready
```

Then, with an access point and a PC with iperf 2 on the same network:

```
ipro /> bench join MyAP
bench: joining MyAP
bench: link up ssid MyAP ch 2 rssi -22 dBm ip 192.168.68.69 gw 192.168.68.1
ipro /> iperf -c <PC IP> -t 30 -i 1
```

(An open network; for a secured one, `bench join MyAP <password>`.)

On the PC, `iperf -s -i 1` shows what arrives. `iperf -a` stops the board's iperf: a TCP server at
once, a UDP server within its 30 s receive timeout; `iperf exit` says it has stopped. `bench pwr dtim10 60` then holds DTIM standby for a
minute while a meter in series at JP_IDD measures it (R_IDD removed, see the board user guide).

## Host tests

```bash
sh apps/platform/ipro6m_evk_bench/test_host/run.sh
```

You should see `bench_parse: 124 checks, 0 failed`.

## Files

| File | |
|---|---|
| `main.c` | Platform, heap, shell, Wi-Fi start, banner |
| `src/bench_cmd.c` | The `bench` shell command |
| `src/bench_wifi.c` | Station: join, leave, link report |
| `src/bench_pwr.c` | The power states, run by their own task while the shell waits |
| `src/bench_parse.c` | State names and argument checks (host-tested) |
| `.config` | Wi-Fi station, iperf, low power (`CONFIG_HAL_LP`, tickless idle), board library (eFuse read-out only) |
