# 進階：側錄指令與未知遙控器排查

一般使用只需要 README 裡的四個步驟。這份文件是給想看底層資料、或者要分析**另一種**遙控器的人。

## 所有指令

| 指令 | 作用 |
|---|---|
| `learn` | 引導式學習：按住遙控器任一鍵，掃描 ch 0~100（每頻道 100 ms、掃 2 輪），記錄位址、ID、頻道 |
| `send <key> [short\|long [ms]]` | 用目前的 profile 發送。key 可用名稱或 hex 碼（`0D`） |
| `export` | 印出目前的 profile 一行 |
| `profile <addr> <id> [S\|N] [頻道]` | 載入 profile，例如 `profile CCCCCCCCCC 424B7200074E00 S 0-50,75-77` |
| `scan` | 自動跳頻掃描 ch 0~84（`os off` 時會 1M / 2M 交替） |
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
| `status` | 目前設定 |
| `bootloader` | （nice!nano）重開進 UF2 磁碟機 |

## 分析一支未知的 2.4G 遙控器

這也是當初分析這支遙控器的流程，詳細經過見 [research-log.md](research-log.md)。

1. **確認在哪裡發射**：`rssi`，比較按鍵和不按鍵時的強度圖，找出多出來的頻道。
2. **固定頻道、過濾雜訊**：`ch N`、`minrssi -60`。
3. **找同步方式**：
   - 先試標準 XN297：`os off`、`rate 1`、`raw on`，看有沒有解碼行；不行的話依序試 `sync 1`~`3`。
   - 用前導碼硬抓原始資料：`syncword AAAAAA` 或 `syncword 555555`、`rawlen 255`，`rate 1` 和 `rate 2` 都試。
4. **離線分析原始 bit**：找每一行都重複出現的 bit 樣式；如果每個 bit 都出現兩次，就代表是 1M 訊號被 2M 取樣（每隔一個 bit 取出來再分析）。
5. 確定格式後，再改韌體的解碼和 `pad` 檢視。

## 用 nRF52840 Dongle 驗證 `send`

燈泡沒反應時，可以用第二塊板子確認 nice!nano 發出的封包是否正確：

1. Dongle 刷這個韌體（見 README）。
2. 因為 `send` 送出的封包前面是正常的 0101 前導碼（不是遙控器那種長載波），Dongle 要改用 1M 直收：`os off`、`rate 1`、`ch 8`、`pad off`。
3. nice!nano 執行 `send ON`。Dongle 應該會印出位址 `CCCCCCCCCC` 的解碼封包。沒有的話，在 Dongle 上依序試 `sync 1`~`3`。

## 原始碼結構

| 檔案 | 內容 |
|---|---|
| `src/xn297.c` | XN297 解碼（解擾、CRC、一般 / Enhanced 模式）與編碼 |
| `src/main.c` | RADIO 設定、各種收發模式、learn / send / profile、序列埠指令 |
| `board_nicenano/` | nice!nano 的 TinyUSB 板子設定 |
