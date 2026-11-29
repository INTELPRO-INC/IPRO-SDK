# IPRO SDK Logging System

IPRO SDK 的日誌系統提供了完整的日誌記錄功能，支援多種日誌等級、彩色輸出、時間戳記、執行緒 ID 等功能。

## 特性

- **多等級日誌**: ERROR, WARN, INFO, DEBUG, VERBOSE
- **彩色輸出**: 支援終端機彩色輸出，提高可讀性
- **時間戳記**: 自動添加時間戳記
- **執行緒安全**: 在 FreeRTOS 環境下支援執行緒安全
- **模組標籤**: 支援模組標籤，便於追蹤日誌來源
- **Buffer 轉存**: 支援十六進位和 ASCII 格式的 buffer 轉存
- **效能測量**: 提供效能測量宏，方便程式效能分析
- **編譯時最佳化**: 根據日誌等級進行編譯時最佳化

## 使用方法

### 1. 初始化日誌系統

```c
#include "ipro_log.h"

// 使用預設配置初始化
ipro_log_config_t config = IPRO_LOG_DEFAULT_CONFIG();
config.global_level = IPRO_LOG_LEVEL_DEBUG;
ipro_log_init(&config);
```

### 2. 使用日誌宏

```c
#define LOG_TAG "MY_MODULE"

// 不同等級的日誌
IPRO_LOGE(LOG_TAG, "This is an error message: %d", error_code);
IPRO_LOGW(LOG_TAG, "This is a warning message");
IPRO_LOGI(LOG_TAG, "This is an info message");
IPRO_LOGD(LOG_TAG, "This is a debug message: %s", debug_info);
IPRO_LOGV(LOG_TAG, "This is a verbose message");
```

### 3. Buffer 轉存

```c
uint8_t data[16] = {0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07,
                    0x08, 0x09, 0x0A, 0x0B, 0x0C, 0x0D, 0x0E, 0x0F};

// 十六進位格式轉存
IPRO_LOG_BUFFER_HEX(LOG_TAG, data, sizeof(data));

// 十六進位 + ASCII 格式轉存
IPRO_LOG_BUFFER_HEXDUMP(LOG_TAG, data, sizeof(data));
```

### 4. 效能測量

```c
IPRO_LOG_PERF_START(LOG_TAG, function_name);
// 執行需要測量的程式碼
some_function();
IPRO_LOG_PERF_END(LOG_TAG, function_name);
```

### 5. 動態日誌等級控制

```c
// 設定新的日誌等級
ipro_log_set_level(IPRO_LOG_LEVEL_INFO);

// 檢查日誌等級是否啟用
if (ipro_log_level_enabled(IPRO_LOG_LEVEL_DEBUG)) {
    // 只有在 DEBUG 等級啟用時才執行
    expensive_debug_operation();
}
```

## 配置選項

### Kconfig 配置

在 `menuconfig` 中可以配置以下選項：

- `CONFIG_IPRO_LOG_ENABLE`: 啟用日誌系統
- `CONFIG_LOG_DEFAULT_LEVEL`: 預設日誌等級
- `CONFIG_LOG_COLORS`: 啟用彩色輸出
- `CONFIG_LOG_TIMESTAMP`: 啟用時間戳記
- `CONFIG_LOG_THREAD_ID`: 啟用執行緒 ID
- `CONFIG_LOG_BUFFER_SIZE`: 日誌緩衝區大小
- `CONFIG_IPRO_LOG_DICT`: 字典模式，預設關閉（見下方「字典模式」）
- `CONFIG_IPRO_LOG_DICT_RECORD_MAX`／`_STR_MAX`／`_SYNC_MS`: 字典模式的單筆上限（160 位元組，144–255）、`%s` 上限（64 位元組）、build id 重送間隔（2000 ms；另外每 64 筆也重送一次）

### 編譯時配置

```c
// 在編譯時定義日誌等級
#define CONFIG_LOG_DEFAULT_LEVEL 4  // DEBUG level

// 啟用/停用特定功能
#define CONFIG_LOG_COLORS 1
#define CONFIG_LOG_TIMESTAMP 1
```

## 輸出格式

預設的日誌輸出格式為：

```
LEVEL (timestamp) [thread_id] TAG: message
```

範例：
```
I (1234) [123456] BLE_DEMO: BLE advertising started successfully
E (1235) [123456] BLE_DEMO: Failed to start advertising (status: 1)
D (1236) [123456] BLE_DEMO: Current state = 2
```

## 字典模式（CONFIG_IPRO_LOG_DICT）

預設關閉。開啟後 `IPRO_LOGE/W/I/D/V` 不再印文字，改送一筆短的二進位紀錄：等級、時間戳記、task、TAG、
格式字串的 ID 和原始參數。格式字串放在 ELF 裡一個不載入的 section（`.ipro_logfmt`），不佔 flash；
IPRO Workbench 的序列埠監看用這次建置的 ELF，把紀錄還原成和文字模式一樣的行。

2026-11-28 在 IPRO7 上的實測：

| app | 文字模式 flash | 字典模式 flash | 差異 |
|---|---|---|---|
| `ipro_ble_remote` | 437,936 B | 428,056 B | −9,880 B（−2.3%） |
| `ipro_unit_test` | 381,936 B | 378,152 B | −3,784 B（−1.0%） |

預建庫（BLE controller）裡的 log、直接呼叫 `ipro_log_write()` 的地方照舊是文字，所以省下的只算 SDK 原始碼裡的呼叫；
幾乎不用 `IPRO_LOGx` 的 app 反而會多出編碼器本身（約 0.8 KB）。`ipro_ble_remote` 開機橫幅的 39 行在 UART 上是
3,735 B（文字）對 772 B（字典），以這次建置的字串 ID 計算。

**上板實測**（2026-11-28，IPRO7AI Reef V4，`ipro_ble_remote` 的 `defconfig_reef` 加 `CONFIG_IPRO_LOG_DICT=y`，
`partition_cfg_2M_remote_ab.toml`＋boot2 v0.6.0）：

- flash：574,608 B → 560,416 B（−14,192 B，−2.5%）。
- 開機後 12 秒的 UART（從 `Build:` 那行起算）：文字模式 20,041 B，字典模式 16,387 B，少 18%。BLE controller 預建庫與
  printf 的文字兩邊一樣多，省下的都來自 `IPRO_LOGx`。
- 字典模式那段共 63 筆紀錄：build id 和 ELF 相符，還原 60 行（其餘是身分紀錄），0 筆損壞；資料切成 61 B 一段餵給監看，
  被切開的紀錄也照樣接回。和文字模式同一段開機逐行比對（不比時間戳記），`IPRO_LOGx` 的內容與順序完全相同。
- 用文字模式的 ELF 解同一段：只顯示 `... has no dictionary (built without CONFIG_IPRO_LOG_DICT) ...`，沒有印出錯的文字。

### 1. 開啟並建置

在 app 的 `.config` 加一行 `CONFIG_IPRO_LOG_DICT=y`；或直接用 `ipro_ble_remote` 附的設定檔：

```bash
make -C apps/bluetooth/ble/ipro_ble_remote DEFCONFIG=defconfig_dictlog
```

應看到：建置結尾印出 `flash: 428056 B`（文字模式是 `437936 B`），輸出在 `build_dictlog/build_out/`。

### 2. 確認格式字串不在 flash

```bash
/opt/toolchain/riscv_ipro7/bin/riscv64-unknown-elf-readelf -S apps/bluetooth/ble/ipro_ble_remote/build_dictlog/build_out/ipro_ble_remote_IPRO7.elf | grep ipro_logfmt
```

應看到一行 `.ipro_logfmt  PROGBITS  00000000 ...`：位址是 0，旗標欄是空的（沒有 `A`），代表不會燒進板子。

### 3. 看 log

- **IPRO Workbench**：建置、燒錄後開序列埠監看，會自動帶這次建置的 ELF。監看標題行寫著
  `dictionary log decoded with ipro_ble_remote_IPRO7.elf (build 1a2b3c4d)`，log 行和文字模式一樣：
  `I (1234) [285287232] REMOTE: ...`。
- **命令列**：Workbench 內附的 `ipro-serial`（安裝資料夾的 `app/ipro-serial/ipro-serial.js`）加 `--dict-elf <ELF>`：

  ```bash
  ELECTRON_RUN_AS_NODE=1 "/Applications/IPRO Workbench.app/Contents/MacOS/IPRO Workbench" \
      "/Applications/IPRO Workbench.app/Contents/Resources/app/ipro-serial/ipro-serial.js" monitor \
      --port /dev/cu.usbmodem1102 --dict-elf build_dictlog/build_out/ipro_ble_remote_IPRO7.elf
  ```

一般終端機（不是 Workbench 的監看）看到的紀錄是二進位亂碼，printf 的文字照常可讀。

### 4. 板子上跑的不是這個 ELF 時

韌體開機時、之後每 2 秒（`CONFIG_IPRO_LOG_DICT_SYNC_MS`）或每 64 筆送一次 GNU build id。監看拿它和 ELF 比對：

- 相同：照常顯示。剛開監看、還沒收到 build id 前的紀錄先暫存，收到後一起顯示（最多等 2 秒）。
- 不同：不印出錯的文字，只顯示一行說明，Workbench 另外跳出提示，按「燒錄這個建置」即可：

  ```
  --- the board runs build 582dce391265e522, not the build of ipro_ble_remote_IPRO7.elf (...): its dictionary log lines are not shown. ... ---
  ```

- ELF 不是字典模式建的、或沒給 ELF：顯示 `--- the board sends dictionary log records, but ...: they are not shown ---`。
- 紀錄在傳輸中壞掉（CRC 不符，例如重開機把一筆切斷）：顯示 `--- a damaged dictionary log record was skipped ---`，
  只丟掉紀錄開頭，後面接著讀，所以緊接著的開機或當機文字不會跟著消失（壞紀錄剩下的位元組可能顯示成亂碼）。
- 時間戳記倒退（板子重開機）時，監看先暫停顯示，等新的 build id 核對過再顯示，不會拿舊 ELF 解新韌體。

### 5. 限制

- 格式要是字串常值。`IPRO_LOGI(TAG, fmt_var)`、`IPRO_LOGI(TAG, ok ? "a" : "b")` 會編譯失敗；這種檔案在
  `#include "ipro_log.h"` 之前加 `#define IPRO_LOG_DICT_DISABLE`，該檔照舊印文字。
- 超過 12 個參數的呼叫、C++ 檔照舊印文字，和紀錄混在同一條 UART 上。
- `%s` 送字串內容，最長 `CONFIG_IPRO_LOG_DICT_STR_MAX`（64）位元組，截斷時監看顯示 `…`。`char *` 一律當字串送，
  拿它給 `%p` 會顯示文字，要位址請轉成 `(void *)`；`uint8_t *` 也當字串送，除非這次呼叫的格式裡有 `%p`
  （編譯時判斷），那時當位址。不支援 `long double`。
- `%lld` 和浮點照原值送出，由電腦端格式化，不受韌體 `snprintf` 不支援 `%lld` 的影響。
- 紀錄和 printf 共用同一把重入鎖：一邊正在輸出時，另一個 task 或中斷的輸出會被丟掉（文字模式的 IPRO_LOG
  也走 printf，本來就是這樣），不會插進紀錄中間。
- 紀錄只送 UART，USB console 鏡像（`CONFIG_DEBUG_CONSOLE_USB`）收不到。`ipro_log_set_output_func()`
  只收得到文字模式的呼叫；要把紀錄送到別處，在 app 裡定義
  `int ipro_log_dict_output(const uint8_t *frame, uint32_t len)`（預設是 weak，回傳寫出的位元組數）。
- 需要 SDK 共用的 linker script（`bsp/board/linker/ipro{6,7}_common.ld.in`）。app 自帶 `.ld` 的，連結會出現
  `undefined reference to __ipro_build_id_start`：照共用 script 在 rodata 加上 `__ipro_build_id_start`、
  `KEEP(*(.note.gnu.build-id))`、`__ipro_build_id_end` 三行。
- 字典模式改變 `.text` 長度，可能讓 ld 多印 `LOAD segment with RWX permissions`；這是 `.tcmcode`／`.tcmdata`
  相鄰時本來就有的警告，文字模式長度剛好不同也會出現，不影響執行。

### 6. 紀錄格式與主機測試

紀錄格式寫在 `include/ipro_log_dict_enc.h`。主機測試用真的巨集和編碼器，不需要板子和工具鏈：

```bash
sh components/utils/test_host/run.sh
```

應看到最後一行 `PASS`。加一個資料夾參數會寫出 `stream.bin`、`dict.bin`、`expected.json`，就是 IPRO Workbench
`tools/ipro-serial/test/data/dictlog` 的測試資料。

## 最佳實務

1. **使用有意義的模組標籤**：使用簡短但描述性的標籤
2. **適當的日誌等級**：
   - ERROR: 錯誤條件，需要立即關注
   - WARN: 警告條件，可能導致問題
   - INFO: 一般資訊，正常操作流程
   - DEBUG: 除錯資訊，開發時使用
   - VERBOSE: 詳細除錯資訊，非常詳細的追蹤

3. **避免在中斷中使用日誌**：日誌系統可能會阻塞，不適合在中斷服務程式中使用

4. **使用效能測量**：利用 `IPRO_LOG_PERF_*` 宏來測量關鍵函數的執行時間

5. **編譯時最佳化**：在正式版本中使用較低的日誌等級以提高效能

## 與舊系統的遷移

如果您的專案目前使用 `printf`，可以按照以下步驟遷移：

1. 包含 `ipro_log.h`
2. 定義模組標籤 `#define LOG_TAG "MODULE_NAME"`
3. 將 `printf` 替換為對應的日誌宏
4. 在應用程式啟動時初始化日誌系統

範例遷移：
```c
// 舊的程式碼
printf("Device connected, id: %d\n", conn_id);
printf("ERROR: Failed to initialize\n");

// 新的程式碼
IPRO_LOGI(LOG_TAG, "Device connected, id: %d", conn_id);
IPRO_LOGE(LOG_TAG, "Failed to initialize");
```
