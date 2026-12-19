# 修改紀錄

這份紀錄照時間順序寫下每一版改了什麼、為什麼改。

v1~v7 是在建 git repo 之前做的，當時沒有逐版保存原始碼，所以 git 裡的第一個 commit 就是 v7 的完整狀態，前面幾版只留下這份文字紀錄。從 v7 之後，每次修改都會是一個獨立的 git commit（`git log` 可以看，`git show <commit>` 可以看到差異）。

---

## v1：第一版，用 Dongle 收標準 XN297（2026-12-19 16:25）

**背景**：手把沒有任何印字，拆開後看到主晶片是磐啟微 PAN125C5V。磐啟微就是做 XN297 / XN297L 的公司，所以推斷 PAN125 內建的是 XN297L 射頻核心。

**做法**：
- 以 TinyUSB 的 CDC 範例為底，做成一個 USB 序列埠裝置，用文字輸出結果、接收指令。
- nRF52840 的 RADIO 設成 Nordic 1M / 2M 模式，把 XN297 固定的同步字 `71 0F 55` 當成 3 byte 位址，關掉硬體 CRC，收下後面 32 byte。
- 解擾和 CRC 驗證移植自 DIY-Multiprotocol-TX-Module 的 XN297Dump（RC 玩具社群拿 nRF24L01 逆向 XN297 協定的工具）。支援一般模式和 Enhanced 模式、有無擾碼、3~5 byte 位址。
- 在電腦上用 4000 筆模擬封包測試解碼器，全部解對。
- 自動掃描頻道 0~84、1M / 2M 交替，加上 `stats` 統計。

## v2：支援 nice!nano（UF2）

**原因**：實際要用的是 nice!nano（Adafruit UF2 bootloader，用拖曳刷韌體），不是 Dongle。

**做法**：
- 新增 TinyUSB 板子設定 `nicenano`：LED 在 P0.15（高電位亮）。
- 程式放在 0x1000（取代 SoftDevice 的位置），跟 nRF Sniffer 的 UF2 一樣，family ID 0xADA52840。
- 新增 `bootloader` 指令（GPREGRET = 0x57），不用短接 RST 就能回到 UF2 磁碟機。

## v3：修正同步字的位元組順序

**問題**：`stats` 顯示 27 次 sync、0 筆有效封包。

**原因**：nRF52840 用 3 byte 位址（BALEN=2）時，BASE0 只用 [31:16]，而且空中是從 bit 16 開始送。原本照 Nordic ESB 函式庫的 5 byte 換算方式寫，結果實際在等的是 `71 55 0F`，那 27 次都是雜訊剛好對上。

**做法**：改成 BASE0 = rbit(0x55)<<24 | rbit(0x0F)<<16。另外加上 `sync 0~3` 指令，可以在不重刷的情況下切換 4 種位元 / 位元組順序，當作保險。

## v4：能量掃描、自訂同步字、去重

**問題**：修正後還是收不到。需要確認手把到底有沒有在發射、在哪個頻道。

**做法**：
- `rssi`：不管協定，直接量 2400~2500 MHz 每個頻道的訊號強度，每 2 秒印一行強度圖。
- `syncword XXXXXX`：可以換成任意 3 byte 同步字，並印出原始資料，用來找未知的同步字。
- `dedup`：payload 沒變就不印。

**結果**：手把只在按鍵時發射，而且在 ch 0~50、75~77 很多頻道之間跳頻，ch 8 最強。

## v5：強訊號過濾

**問題**：固定在 ch 8 抓原始資料時，出現的幾行 rssi 都只有 -96~-98，是雜訊不是手把。

**做法**：加 `minrssi <dBm>`，比這個弱的封包直接丟掉。

**結果**：用 `syncword AAAAAA` / `555555` 在 1M 下只收到一整排 `FF`；在 2M 下則看到很長的 `55 55 55…`，後面接著像是真資料的內容。

## v6：加大擷取長度

**問題**：2M 下前導碼很長，32 byte 的視窗被前導碼塞滿，看不到後面的內容。

**做法**：加 `rawlen <32-255>`，最多可以擷取 255 byte。

## v7：2M 超取樣解 1M XN297、按鍵檢視（目前版本）

**分析**：拿 255 byte 的 2M 原始資料逐 bit 看，發現前導碼之後的資料每個 bit 都重複兩次，代表其實是 **1M 的訊號被 2M 取樣**。每隔一個 bit 取出來，就看到 `71 0F 55`，後面的封包 CRC 也驗證通過：XN297 一般模式、有擾碼、1M，位址 `CC CC CC CC CC`，payload 10 byte。

**為什麼 1M 模式直接收不到**：手把在 `71 0F 55` 前面送的是一長段沒有調變的載波，沒有 0101 前導碼，nRF52840 的 1M 接收器就沒辦法鎖定（在 1M 下看起來是一整排 `FF`）。但這段載波在 2M 解調時剛好會變成 `0101…`。

**做法**：
- 新增 `os` 模式並設為預設：RADIO 設 2M、同步字 `55 55 55`、擷取 160 byte，接著用軟體以兩種相位做 2:1 抽取，找 `71 0F 55`，再交給原本的 XN297 解碼器。
- 分析 payload 格式：byte 0~6 固定（ID），byte 7 是按鍵碼，byte 8 是流水號，byte 9 是 byte 0~8 的總和（校驗和）。
- 新增 `pad` 檢視並設為預設：只在按鍵碼改變時印 `KEY xx`，停止收到封包 500 ms 後印 `KEY --`。
- 開機預設固定在 ch 8。

## v8：按鍵名稱對照

**資料來源**：使用者用 v7（commit d5dc458）把每顆鍵短按、長按各試兩次，整理出 KEY 碼。

**分析**：這是一支燈具遙控器。按鍵碼的低 6 bit 是哪顆鍵（開燈 00、關燈 01、小夜燈 05、上 06、左 07、下 08、右 09、中間 0D），高 2 bit 是按法：00 短按、40 剛判定為長按、C0 長按持續中。短按大約只送 2 包（流水號 +2）；長按先送 40，約 10 包後變成 C0，並持續送出。

**做法**：`pad` 檢視直接印出按鍵名稱和按法，例如 `KEY C6  UP     hold`。README 加上對照表。

## v9：學習、重送、匯出（專案改為專注在這支燈具遙控器）

**原因**：使用者決定這個專案專注在這支遙控器的協定上，並希望其他人拿到工具時能照四個步驟使用：學習遙控器 → 測試 → 用 nRF52840 發送相同指令給燈泡 → 匯出不同遙控器之間有差異的部分。

**做法**：
- `learn`：引導使用者按住遙控器按鍵，掃描 ch 0~100（每頻道 100 ms、2 輪），自動記錄位址、payload 前 7 byte 的 ID、有收到封包的頻道。結束後停在收到最多封包的頻道。
- profile：位址 + ID + 擾碼與否 + 頻道清單。`export` 印成一行，`profile ...` 可以載入。開機預設是開發時那支遙控器的位址和 ID。
- `send <key> [short|long [ms]]`：新增 XN297 編碼器（`xn297_encode`），已和實際擷取的封包逐 byte 比對一致。發送時用 1M、位址 `55 55 55` 當長前導碼，payload 放 `55 55 71 0F 55` 加編碼後的封包；每個流水號在所有頻道上輪流送 90 ms。短按送 2 個流水號；長按先送 10 個 `0x40`，之後送 `0xC0` 直到指定時間結束。TX 功率 +8 dBm。
- 開機說明改成四步驟引導。
- 文件重整：README 只講用法，研究內容移到 `docs/`（protocol、research-log、advanced），編好的韌體放在 `firmware/`。

**尚未驗證**：燈泡是否接受 `send` 送出的封包（例如需不需要遙控器那段長載波、會不會檢查流水號）。

## v1.0.0：完結版（2026-12-19）

**背景**：使用者實測 `send` 可以控制燈泡，決定這個 repo 到此告一段落，並發布 release 讓其他人不用自己編譯。

**做法**：
- README 加上完整指令表（常用 / 進階），使用者不用先接遙控器就知道有哪些指令。
- 新增 `docs/explain-2.4g-pairing-and-ir-differences.md`：配對原理、重新配對會不會改變遙控器送出的資料、安全性、和紅外線遙控的差異。
- 打 tag `v1.0.0`，release 附上 nice!nano 的 uf2 / bin / hex，以及 Dongle 的 hex / bin / DFU zip。韌體內容和 v9 相同。

## v1.0.1：文件（2026-12-19）

**原因**：研究紀錄是寫給已經懂協定的人看的，新手看不懂為什麼 nRF52840 收得到、為什麼要縮小範圍、怎麼找線索。另外 docs 的檔名看不出內容。

**做法**：
- 新增 `docs/beginner-guide-sniff-2.4g-remote-with-nrf52840.md`：接收器要對上哪些參數、為什麼 nRF52840 能收別家晶片、查晶片 → 能量掃描找頻道 → 濾雜訊 → 用 0101 硬抓原始資料 → 讀 bit 樣式 → 用 CRC 確認並解讀 payload。
- docs 改名：`protocol.md` → `light-remote-protocol-spec.md`、`research-log.md` → `reverse-engineering-log-this-remote.md`、`pairing.md` → `explain-2.4g-pairing-and-ir-differences.md`、`advanced.md` → `analyze-other-2.4g-remotes-and-verify-send.md`，並更新所有連結。韌體沒有變。

---

## 建置方式

這個專案是 TinyUSB 範例的格式：

```
git clone https://github.com/hathach/tinyusb
cd tinyusb && python tools/get_deps.py nrf
git clone https://github.com/andy840119/UEV250-xn297-sniffer examples/device/xn297_sniffer
cp -r examples/device/xn297_sniffer/board_nicenano hw/bsp/nrf/boards/nicenano
cd examples/device/xn297_sniffer
make BOARD=nicenano all uf2          # nice!nano → _build/nicenano/xn297_sniffer.uf2
make BOARD=nrf52840dongle all        # Dongle    → _build/nrf52840dongle/xn297_sniffer.hex
```

需要 `arm-none-eabi-gcc`。
