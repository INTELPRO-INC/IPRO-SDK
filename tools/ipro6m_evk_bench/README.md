# evk_bench.py — Wi-Fi throughput and power measurement for the IPRO6M EVK

PC side of [`apps/platform/ipro6m_evk_bench`](../../apps/platform/ipro6m_evk_bench/README.md). The tool
talks to the board's console, runs iperf 2 on the PC, holds each power state on the board while a
meter measures it, and writes the results as Markdown, CSV and JSON. macOS, Windows and Linux,
Python 3.9 or later.

## Install

```bash
python3 -m pip install -r requirements.txt     # pyserial; ppk2-api only for the PPK2
```

For the Wi-Fi tests the PC needs **iperf 2** (not iperf 3, which cannot talk to iperf 2):

- macOS: `brew install iperf`, then `iperf -v` should print `iperf version 2...`
- Linux: `sudo apt install iperf`
- Windows: the iperf 2 binary from the iperf2 project on SourceForge; put `iperf.exe` on the PATH
  or pass `--iperf C:\path\iperf.exe`.

## Use

```bash
python3 evk_bench.py ports                     # find the board's console port
python3 evk_bench.py info --port /dev/cu.usbmodemXXXX
```

Wi-Fi throughput, four tests of 30 s (TCP and UDP, board to PC and PC to board):

```bash
python3 evk_bench.py wifi --port /dev/cu.usbmodemXXXX --wifi-file wifi_local.txt
```

`wifi_local.txt` holds the network name on line 1 and its password on line 2. `--ssid` with the
environment variable `IPRO_WIFI_PASSWORD` works too; `--password` also works but other users of the
computer can see command lines, so prefer the file or the variable. The password is masked in every
log the tool writes.

Power, with a Nordic PPK2 in ampere-meter mode in series at JP_IDD (R_IDD removed):

```bash
python3 evk_bench.py power --port /dev/cu.usbmodemXXXX --meter ppk2 --ppk2-port /dev/cu.usbmodemYYYY --wifi-file wifi_local.txt
```

With any other meter, `--meter manual` holds each state and asks you for the average you read.
`--meter none` only holds the states (for a meter that logs on its own). `--states` picks the
states (default `idle,cpu,pds,rx,ps,dtim1,dtim3,dtim10,hbn`), `--seconds` the hold (default 30).
The average leaves out the first `--settle` (3) and the last `--guard` (1) seconds of each hold.

Each run writes to `results/<date_time>/`:

| File | |
|---|---|
| `wifi.md` / `power.md` | the result table with the test conditions |
| `wifi.csv`, `wifi.json` / `power.csv`, `power.json` | the same for spreadsheets and scripts |
| `trace_<state>.csv` | PPK2 only: the current in 1 ms steps |
| `console.log` | everything the board printed |

## Tests

```bash
python3 -m pytest tests          # no board, PPK2 or iperf needed
```
