# IPRO6M EVK 量測套件 V1.0 ／ IPRO6M EVK Bench Kit V1.0

量測 IPRO6M EVK 的 Wi-Fi 吞吐量與晶片電流。完整步驟見《IPRO6M EVK 開發板使用手冊》V1.3 的「Wi-Fi 性能量測」與「功耗量測」兩章。

Measures the Wi-Fi throughput and the chip current of the IPRO6M EVK. The full steps are in the IPRO6M EVK Board User Guide V1.3,
chapters "Wi-Fi Throughput Measurement" and "Power Measurement".

| 檔案 / File | 說明 / Description |
|---|---|
| `firmware/ipro6m_evk_bench_IPRO6.bin` | 量測韌體 / bench firmware |
| `pc_tool/` | 量測工具 `evk_bench.py`（Python 3.9 以上）/ measurement tool (Python 3.9 or later) |
| `source/ipro6m_evk_bench/` | 量測韌體原始碼（以 IPRO-SDK V2.4.0 之後的版本建置）/ firmware source (builds with IPRO-SDK releases after V2.4.0) |
| `SHA256SUMS.txt` | 每個檔案的 SHA-256 / SHA-256 of every file |

## 1. 燒錄 / Flash

IntelProCube 0.7.0.1 以上，在工具資料夾執行（序列埠換成 IPRO Debug Probe 的 UART 埠）：
IntelProCube 0.7.0.1 or later, from the tool's folder (with the UART port of the IPRO Debug Probe):

```
./ipro_iot_tool_macos --chipname ipro6 --chip-variant IPRO6M --port /dev/cu.usbmodemXXXX --baudrate 2000000 --pt chips/ipro6/partition/partition_cfg_fw_direct.toml --firmware <kit>/firmware/ipro6m_evk_bench_IPRO6.bin
```

最後一行應為 `[All Success]`。開啟 console（115200 bps），按 RESET，應看到 `bench: wifi ready`。
The last line should be `[All Success]`. Open the console (115200 bps), press RESET, and wait for `bench: wifi ready`.

## 2. 量測工具 / The tool

```
cd pc_tool
python3 -m pip install -r requirements.txt
python3 evk_bench.py ports
python3 evk_bench.py wifi  --port <console> --wifi-file wifi_local.txt
python3 evk_bench.py power --port <console> --meter ppk2 --ppk2-port <ppk2> --wifi-file wifi_local.txt
```

`wifi_local.txt`：第一行為 Wi-Fi 名稱，第二行為密碼（範例見 `wifi_local.txt.example`）。Wi-Fi 量測需要電腦安裝 iperf 2（不是 iperf 3）。
`wifi_local.txt`: the Wi-Fi name on line 1, its password on line 2 (see `wifi_local.txt.example`). The Wi-Fi tests need iperf 2 (not iperf 3) on the computer.

結果寫在 `pc_tool/results/<日期_時間>/`。/ Results go to `pc_tool/results/<date_time>/`.

## 3. Console 指令 / Console commands

```
bench info                       firmware, chip, MAC, Wi-Fi link
bench join <ssid> [password]     join a 2.4 GHz network
bench pwr                        list the power states
bench pwr <state> [seconds]      idle | cpu | rx | ps | dtim1..dtim10 | pds | hbn
iperf -s | -c <ip> [-u -b <Mbit/s>] [-t <s>] [-i <s>]
```
