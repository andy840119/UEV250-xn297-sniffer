# XN297 / PAN125 2.4G 側錄韌體（nice!nano / nRF52840 Dongle）

這是給 nRF52840 板子用的韌體（nice!nano 和 nRF52840 Dongle PCA10059 各有一個版本），專門抓磐啟微 XN297 / XN297L 系列（含 PAN125 這類 SoC）的 2.4G 私有協定。

原理：nRF52840 用 Nordic 1M / 2M GFSK 模式接收，拿 XN297 固定的同步字 `71 0F 55` 當位址同步，關掉硬體 CRC，收下後面 32 bytes，再用軟體解擾（descramble）、驗 XN297 CRC。不需要先知道手把的位址。

> 這份韌體在電腦上用 4000 筆模擬 XN297 封包（一般 / Enhanced、有無擾碼、3~5 byte 位址）測試全部解對。實機上還沒測過，第一次用時請照下面「抓不到怎麼辦」排查。

## 檔案

| 檔案 | 用途 |
|---|---|
| `xn297_sniffer_nicenano.uf2` | **nice!nano 用**，拖進 UF2 磁碟機即可 |
| `xn297_sniffer_dfu.zip` | Dongle 內建 bootloader 用的 DFU 包（nrfutil） |
| `xn297_sniffer.hex` | 給 nRF Connect for Desktop「Programmer」用 |
| `CHANGELOG.md` | 每一版改了什麼、為什麼改 |
| `xn297_sniffer_source.zip` | 原始碼，含 git 歷史（解壓後 `git log` 可以看）。（TinyUSB 範例格式，放到 `tinyusb/examples/device/` 底下 `make BOARD=nrf52840dongle`；nice!nano 的板子設定在 `board_nicenano/`，複製到 `tinyusb/hw/bsp/nrf/boards/nicenano/` 後 `make BOARD=nicenano all uf2`） |

## 燒錄到 nice!nano（UF2 拖曳）

1. 用 USB 線把 nice!nano 接上電腦。
2. 進入 bootloader：用鑷子或跳線把 **RST 和 GND 快速短接兩下**（double-tap）。成功時電腦會出現一個 USB 磁碟機（名稱通常是 `NICENANO`），藍燈慢慢閃。
3. 把 `xn297_sniffer_nicenano.uf2` 拖進那個磁碟機。複製完會自動重開，磁碟機消失是正常的。
4. 重開後會出現一個名為 **XN297 Sniffer** 的 USB 序列埠（新的 COM 號碼，不是原本 nRF Sniffer 的 COM11）。

注意事項：

- 這會**取代**目前 nice!nano 上的 nRF Sniffer for BLE 韌體（兩者都放在同一個位置，也就是 SoftDevice 原本的位址 0x1000）。UF2 bootloader 本身不會被動到。
- 想回到 BLE sniffer：一樣 double-tap 進 bootloader，把之前的 `sniffer_nrf52840dongle_4.1.0.uf2` 拖回去就好。
- 想回到一般 Arduino / ZMK 用途：先拖 SoftDevice s140 6.1.1 的 UF2 還原 SoftDevice，再刷你要的韌體。
- 韌體跑起來之後，也可以在終端機輸入 `bootloader`，直接重開進 UF2 磁碟機，不用再短接 RST。
- nice!nano 的藍燈：沒接上電腦時快閃，接上後每秒閃一次，收到有效封包時會閃一下。

## 燒錄到 nRF52840 Dongle（擇一）

Dongle 的 bootloader 不會被覆蓋，之後隨時可以用同樣方式刷回別的韌體。

1. 按一下 Dongle 側邊的 **RESET** 小按鈕（側推），紅燈開始呼吸閃爍 = 進入 bootloader，會出現一個新的 COM port。
2. 方法 A：nRF Connect for Desktop → **Programmer** → 選這個 Dongle → 把 `xn297_sniffer.hex` 拖進去 → **Write**。
3. 方法 B（命令列）：
   - 新版 nrfutil：`nrfutil nrf5sdk-tools dfu usb-serial -pkg xn297_sniffer_dfu.zip -p COMxx`
   - 舊版 nrfutil 6.x：`nrfutil dfu usb-serial -pkg xn297_sniffer_dfu.zip -p COMxx`

刷完會出現一個名為 **XN297 Sniffer** 的 USB 序列埠（新的 COM 號碼）。

## 已知結果：你的 PAN125 手把（2026-12-19）

- 協定：XN297 一般模式（非 Enhanced）、有擾碼、**1 Mbps**
- 位址：`CC CC CC CC CC`（5 byte），payload 10 byte + CRC16
- 會在很多頻道之間跳頻（ch 0~50、75~77 一帶），ch 8 收得最穩
- 特殊之處：手把在 `71 0F 55` 前面送的是一長段沒有調變的載波，沒有 0101 前導碼，所以 nRF52840 直接用 1M 模式收不到。韌體現在預設用 **2M 超取樣**（`os on`）：拿那段載波在 2M 下看起來像 0101 的特性來觸發，再每隔一個 bit 取樣還原成 1M，接著找 `71 0F 55` 並解碼。

Payload 格式（10 byte）：

| byte | 意義 |
|---|---|
| 0~6 | 固定 `42 4B 72 00 07 4E 00`（手把 ID / 型號） |
| 7 | 按鍵碼：低 6 bit = 哪顆鍵，高 2 bit = 按法（見下表） |
| 8 | 流水號，每包 +1 |
| 9 | 校驗和 = byte 0~8 相加取低 8 位 |

這是一支燈具遙控器。按鍵對照（2026-12-19 實測；還不確定同款的每支遙控器 ID 是否相同）：

| 按鍵 | 碼（低 6 bit） | 韌體顯示 |
|---|---|---|
| 開燈 | `00` | ON |
| 關燈 | `01` | OFF |
| 小夜燈 | `05` | NIGHT |
| 上 | `06` | UP |
| 左 | `07` | LEFT |
| 下 | `08` | DOWN |
| 右 | `09` | RIGHT |
| 中間 | `0D` | CENTER |

| 高 2 bit | 意義 |
|---|---|
| `00` | 短按（約送 2 包就停） |
| `40` | 偵測到長按 |
| `C0` | 長按持續中（會一直送，流水號持續增加） |

例如 `C6` = 上鍵長按中、`48` = 下鍵剛判定為長按、`0D` = 中間鍵短按。中間鍵和小夜燈長按時流水號幾乎不增加，可能這兩顆鍵長按只觸發一次動作。

最快的用法：韌體開機預設就停在 ch 8，連上序列埠後直接按手把，按鍵改變時會印一行，例如 `KEY C6  UP     hold`，放開約 0.5 秒後印 `KEY --`。想看完整封包就輸入 `pad off`。

## 使用

用任何序列埠終端機打開那個 COM port（PuTTY、Tera Term、Arduino Serial Monitor 都行；鮑率隨便填，但不要用 1200，1200 在 Dongle 上會讓它重開進 bootloader）。連上後會印出說明。

開機預設停在 ch 8（你的手把最穩的頻道）。輸入 `scan` 會改成自動掃描頻道 0~84，每個頻道停 40 ms。手把開機、一直按按鍵或推搖桿，讓它持續發送。

指令（輸入後按 Enter）：

| 指令 | 作用 |
|---|---|
| `scan` | 掃頻道 0~84，1M/2M 交替（預設） |
| `scan 1` / `scan 2` | 只用 1M 或 2M 掃 |
| `ch <n>` | 固定停在頻道 n（2400+n MHz） |
| `rate 1` / `rate 2` | 設定 1M / 2M |
| `alen 3`/`4`/`5` | XN297 位址長度（預設 5；Enhanced 封包會自動判斷） |
| `dwell <ms>` | 掃描時每個頻道停多久 |
| `raw on` / `off` | 連 CRC 不對的原始封包也印出來 |
| `quiet on` / `off` | 不印封包，只統計 |
| `stats` | 頻道與位址統計（最常用） |
| `clear` | 清除統計 |
| `rssi` | 能量掃描：每 2 秒印一行 2400~2500 MHz 各頻道的訊號強度圖，看手把在哪些頻道發射（跟協定無關） |
| `syncword XXXXXX` | 改用自訂的 3 byte 同步字並印出原始資料（不加參數 = 回到 `710F55`） |
| `os on` / `off` | 2M 超取樣解 1M XN297（預設 on，PAN125 手把必須開著）。改 `rate`、`sync`、`syncword` 時會自動關掉 |
| `rawlen <32-255>` | 同步字後面要擷取幾個 byte（預設 32；找未知協定時用 255） |
| `minrssi <dBm>` | 忽略比這個弱的封包（濾掉雜訊），例如 `minrssi -60`；不加參數 = 關閉 |
| `pad on` / `off` | 手把按鍵檢視：只在按鍵碼改變時印 `KEY xx`（預設 on）；off 會印完整封包 |
| `dedup on` / `off` | 只在 payload 改變時才印（預設 on，按下 / 放開按鍵就會各印一行） |
| `sync 0`~`3` | 切換同步字的位元 / 位元組順序（0 是預設；解不出東西時依序試 1、2、3） |

解得出來的封包會**即時印出**，不用打 `stats`。預設只在 payload 有變化時才印，所以按一個鍵會看到一行，放開又是一行。

### 輸出範例

```
  12345678 +  4012 ch= 37 1M rssi= -48 ENH pid=2 S=Y A=A1B2C3D4E5 P(8)= 80 80 80 80 00 00 00 00
```

- `+4012`：距離上一筆有效封包幾 µs（看得出發送週期）
- `ENH` / `NRM`：XN297 Enhanced 模式或一般模式
- `S=Y`：有擾碼
- `A=`：手把的 XN297 位址
- `P(8)=`：解出來的 payload，這就是要逆向的按鍵 / 搖桿資料

### 建議流程

1. 預設掃描跑 1~2 分鐘，期間一直動手把，然後打 `stats`。次數最多、出現在好幾個頻道的那個位址就是手把（只出現一兩次的是雜訊）。`stats` 也會列出它用了哪些頻道，就是跳頻表。
2. 用 `ch <那些頻道之一>` 和 `rate 1/2` 固定下來，逐一按每個按鍵、推每個搖桿方向，對照 payload 哪個 byte / bit 在變。
3. 如果位址長度看起來不對（例如 payload 頭幾個 byte 永遠不變），試試 `alen 3` 或 `alen 4`。

## 抓不到怎麼辦

- **`stats` 顯示有 sync 但 0 valid**：依序輸入 `sync 1`、`sync 2`、`sync 3`，每個都跑一兩輪掃描再看 `stats`。
- **完全沒有輸出**：打 `raw on`。如果看得到 RAW 行但沒有解出來的封包，可能是位址長度或模式不同，把幾行 RAW 貼給我。
- **連 RAW 都沒有**：手把可能用 **250 kbps**（nRF52840 硬體不支援這個速率），或 PAN125 用的不是 XN297 封包格式。這時就要改用 SDR（HackRF / PlutoSDR）。
- 手把要離 Dongle 近一點（< 1 m），並確定手把在「已配對、正在發送」的狀態。如果 USB 接收器拔掉後手把不太發送，就讓接收器保持插著。

## 授權

解碼部分移植自 [DIY-Multiprotocol-TX-Module](https://github.com/pascallanger/DIY-Multiprotocol-TX-Module)（XN297Dump / XN297_EMU），所以本韌體採 GPLv3。USB 部分使用 [TinyUSB](https://github.com/hathach/tinyusb)（MIT）。
