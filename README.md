# xn297-sniffer：2.4G 燈具遙控器學習與重送工具

用一塊 nRF52840 板子（nice!nano 或 nRF52840 Dongle）去**學習**一支 2.4G 燈具遙控器（磐啟微 PAN125 / XN297 協定）、**即時顯示**按下的按鍵，並且**模仿遙控器發送**同樣的指令。

- 協定細節：[docs/protocol.md](docs/protocol.md)
- 研究過程：[docs/research-log.md](docs/research-log.md)
- 進階指令與分析其他遙控器：[docs/advanced.md](docs/advanced.md)
- 每版修改紀錄：[CHANGELOG.md](CHANGELOG.md)

> 目前只用一支遙控器測試過。解碼已經實機驗證；發送（`send`）的編碼和實際擷取到的封包逐 byte 一致，但燈泡是否接受還沒測試過。

## 需要的東西

- nice!nano（nRF52840，UF2 bootloader）或 nRF52840 Dongle（PCA10059）
- 一個序列埠終端機：PuTTY、Tera Term、VS Code「Serial Monitor」擴充等

## 安裝韌體

編好的檔案放在 [`firmware/`](firmware/) 資料夾，也可以依下方「自己編譯」自己產生。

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

用終端機打開 **XN297 Sniffer** 的 COM port（鮑率任意，但不要用 1200）。連上後會印出步驟說明。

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

`short` 短按、`long` 剛判定為長按、`hold` 長按持續中。因為遙控器會跳頻，板子只在一個頻道上收，所以偶爾漏掉一次短按是正常的。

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

## 自己編譯

這個專案是 TinyUSB 範例的格式，需要 `arm-none-eabi-gcc`：

```
git clone https://github.com/hathach/tinyusb
cd tinyusb && python tools/get_deps.py nrf
git clone https://github.com/andy840119/xn297-sniffer examples/device/xn297_sniffer
cp -r examples/device/xn297_sniffer/board_nicenano hw/bsp/nrf/boards/nicenano
cd examples/device/xn297_sniffer
make BOARD=nicenano all uf2        # → _build/nicenano/xn297_sniffer.uf2
make BOARD=nrf52840dongle all      # → _build/nrf52840dongle/xn297_sniffer.hex
```

## 授權

XN297 解碼與編碼移植自 [DIY-Multiprotocol-TX-Module](https://github.com/pascallanger/DIY-Multiprotocol-TX-Module)（XN297Dump / XN297_EMU），因此本專案採 **GPLv3**。USB 部分使用 [TinyUSB](https://github.com/hathach/tinyusb)（MIT）。
