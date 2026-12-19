# xn297-sniffer：2.4G 燈具遙控器學習與重送工具

用一塊 nRF52840 板子（nice!nano 或 nRF52840 Dongle）去**學習**一支 2.4G 燈具遙控器（磐啟微 PAN125 / XN297 協定）、**即時顯示**按下的按鍵，並且**模仿遙控器發送**同樣的指令。

- 新手教學，nRF52840 怎麼對上 2.4G 遙控器並抓到資料：[docs/beginner-guide-sniff-2.4g-remote-with-nrf52840.md](docs/beginner-guide-sniff-2.4g-remote-with-nrf52840.md)
- 協定細節：[docs/light-remote-protocol-spec.md](docs/light-remote-protocol-spec.md)
- 研究過程紀錄（給已經懂協定、想看實際數據的人）：[docs/reverse-engineering-log-this-remote.md](docs/reverse-engineering-log-this-remote.md)
- 配對原理、和紅外線遙控的差異：[docs/explain-2.4g-pairing-and-ir-differences.md](docs/explain-2.4g-pairing-and-ir-differences.md)
- 分析其他遙控器的流程：[docs/analyze-other-2.4g-remotes-and-verify-send.md](docs/analyze-other-2.4g-remotes-and-verify-send.md)
- 每版修改紀錄：[CHANGELOG.md](CHANGELOG.md)

> 目前只用一支遙控器測試過。解碼已經實機驗證；發送（`send`）的編碼和實際擷取到的封包逐 byte 一致，但燈泡是否接受還沒測試過。

## 需要的東西

- nice!nano（nRF52840，UF2 bootloader）或 nRF52840 Dongle（PCA10059）
- 一個序列埠終端機：PuTTY、Tera Term、VS Code「Serial Monitor」擴充等

## 安裝韌體

到 [Releases](https://github.com/andy840119/UEV250-xn297-sniffer/releases/latest) 下載編好的檔案（repo 裡的 [`firmware/`](firmware/) 資料夾也有同樣的檔案），或依下方「自己編譯」自己產生。

| 檔案 | 用途 |
|---|---|
| `xn297_sniffer_nicenano.uf2` | nice!nano：拖進 UF2 磁碟機 |
| `xn297_sniffer_nicenano.bin` / `.hex` | nice!nano：用 SWD 燒錄器燒（起始位址 0x1000，需保留 MBR） |
| `xn297_sniffer.hex` | Dongle：nRF Connect Programmer |
| `xn297_sniffer_dfu.zip` | Dongle：nrfutil DFU |
| `xn297_sniffer_dongle.bin` | Dongle 的原始 binary（起始位址 0x1000） |

### nice!nano（UF2 拖曳）

1. 用 USB 接上電腦，把 **RST 和 GND 快速短接兩下**，電腦會出現 `NICENANO` 磁碟機。
2. 把 `xn297_sniffer_nicenano.uf2` 拖進去，複製完會自動重開。
3. 出現一個名為 **XN297 Sniffer** 的新 COM port 就完成了。

這會取代板子上原本的韌體（程式放在 0x1000，也就是 SoftDevice 的位置），UF2 bootloader 本身不受影響。想回到原本的用途，重新刷那個韌體的 UF2 即可（Arduino / ZMK 需要先刷回 SoftDevice s140 6.1.1）。韌體跑起來後，輸入 `bootloader` 也能直接回到 UF2 磁碟機。

### nRF52840 Dongle

按 Dongle 側邊的 RESET，紅燈呼吸閃爍後擇一：

- nRF Connect for Desktop → Programmer → 寫入 `xn297_sniffer.hex`
- `nrfutil nrf5sdk-tools dfu usb-serial -pkg xn297_sniffer_dfu.zip -p COMxx`

## 使用：四個步驟

用終端機打開 **XN297 Sniffer** 的 COM port（鮑率任意，但不要用 1200）。連上後會印出步驟說明。全部指令見下方[所有指令](#所有指令)。

### 1. 學習遙控器：`learn`

輸入 `learn`，然後**按住遙控器任一鍵不放**（長按時遙控器會一直發送），讓它掃描大約 20 秒：

輸出範例：

```
  remote found: addr CCCCCCCCCC id 424B7200074E00
  + ch 8
  + ch 23
  ...
== learn done ==
channels seen (18): 2-5,8,11,...
```

沒抓到的話：遙控器靠近板子（1 公尺內）、全程按住、確認電池有電，再跑一次。

### 2. 測試：按遙控器

學完會停在收到最多封包的頻道。每次按鍵狀態改變就會印一行：

```
KEY 06  UP     short (id 42 4B 72 00 07 4E 00, seq 9A, ch 8, rssi -53)
KEY --   (released / no packets for 500 ms)
KEY 46  UP     long  (...)
KEY C6  UP     hold  (...)
```

`short` 短按、`long` 剛判定為長按、`hold` 長按持續中。遙控器會把同一包在很多頻道上輪流送，而板子只在一個頻道上收，所以偶爾漏掉一次短按是正常的（原理見[新手教學](docs/beginner-guide-sniff-2.4g-remote-with-nrf52840.md)）。

### 3. 發送：`send`

```
send ON              短按「開燈」
send OFF
send UP long 2000    長按「上」2 秒
send CENTER
```

按鍵名稱：`ON` `OFF` `NIGHT` `UP` `DOWN` `LEFT` `RIGHT` `CENTER`（也可以直接打 hex 碼，例如 `send 0D`）。發送會在學到的頻道上輪流送；還沒 learn 過的話，就在 ch 0~80 全部送。

### 4. 匯出設定：`export`

```
profile CCCCCCCCCC 424B7200074E00 S 2-5,8,11,...
```

這一行就是「這支遙控器和別支不同的部分」：位址、ID、頻道。之後直接把整行貼回終端機就能載入，不用重新 learn。韌體開機時預設載入開發時那支遙控器的位址和 ID（頻道清單為空）。

## 所有指令

指令名稱和按鍵名稱不分大小寫（`on` / `off` 這類參數請用小寫），輸入後按 Enter。開機或連上終端機時也會印出簡短說明。

### 常用

| 指令 | 作用 |
|---|---|
| `help` 或 `?` | 印出指令說明 |
| `learn` | 引導式學習：按住遙控器任一鍵，掃描 ch 0~100（每頻道 100 ms、掃 2 輪），記錄位址、ID、頻道 |
| `send <key> [short\|long [ms]]` | 用目前的 profile 發送。key：`ON` `OFF` `NIGHT` `UP` `DOWN` `LEFT` `RIGHT` `CENTER`，或 hex 碼（`0D`）。不寫按法 = 短按；`long` 預設 1500 ms，最長 10000 |
| `export` | 印出目前的 profile 一行 |
| `profile <addr> <id> [S\|N] [頻道]` | 載入 profile，例如 `profile CCCCCCCCCC 424B7200074E00 S 0-50,75-77` |
| `status` | 目前設定 |
| `bootloader` | （nice!nano）重開進 UF2 磁碟機 |

### 收訊與分析（進階）

分析流程見 [docs/analyze-other-2.4g-remotes-and-verify-send.md](docs/analyze-other-2.4g-remotes-and-verify-send.md)。

| 指令 | 作用 |
|---|---|
| `scan` | 自動換頻道掃描 ch 0~84（`os off` 時會 1M / 2M 交替） |
| `ch <n>` | 固定在頻道 n（2400 + n MHz） |
| `rate 1` / `rate 2` | 1M / 2M（會自動關閉 `os`） |
| `os on` / `off` | 2M 超取樣解 1M XN297（預設 on，這支遙控器必須開著） |
| `pad on` / `off` | 按鍵檢視：只在按鍵碼改變時印 `KEY` 行（預設 on）。off 會印完整解碼封包 |
| `dedup on` / `off` | 完整封包模式下，只在 payload 改變時才印 |
| `alen 3`/`4`/`5` | XN297 位址長度（預設 5） |
| `raw on` / `off` | 連 CRC 不對的原始資料也印出 |
| `rawlen <32-255>` | 同步字之後擷取幾個 byte |
| `syncword XXXXXX` | 自訂 3 byte 同步字，只印原始資料（不加參數 = 回到 `710F55`） |
| `sync 0`~`3` | 1M 直收時，同步字的位元 / 位元組順序變體 |
| `minrssi <dBm>` | 忽略比這個弱的封包（濾雜訊） |
| `rssi` | 能量掃描：每 2 秒印一行 2400~2500 MHz 的強度圖 |
| `stats` / `clear` | 頻道與位址統計 / 清除 |
| `quiet on` / `off` | 不印封包，只統計 |
| `dwell <ms>` | 掃描時每個頻道停多久 |

## 自己編譯

這個專案是 TinyUSB 範例的格式，需要 `arm-none-eabi-gcc`：

```
git clone https://github.com/hathach/tinyusb
cd tinyusb && python tools/get_deps.py nrf
git clone https://github.com/andy840119/UEV250-xn297-sniffer examples/device/xn297_sniffer
cp -r examples/device/xn297_sniffer/board_nicenano hw/bsp/nrf/boards/nicenano
cd examples/device/xn297_sniffer
make BOARD=nicenano all uf2        # → _build/nicenano/xn297_sniffer.uf2
make BOARD=nrf52840dongle all      # → _build/nrf52840dongle/xn297_sniffer.hex
```

## 授權

XN297 解碼與編碼移植自 [DIY-Multiprotocol-TX-Module](https://github.com/pascallanger/DIY-Multiprotocol-TX-Module)（XN297Dump / XN297_EMU），因此本專案採 **GPLv3**。USB 部分使用 [TinyUSB](https://github.com/hathach/tinyusb)（MIT）。
