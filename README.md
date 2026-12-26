# CheatTW 繁中金手指

大氣層（Atmosphere）用的繁體中文金手指工具：

- **Tesla overlay**：遊戲中直接開關碼、切換碼庫組合、記憶體數值搜尋
- **碼庫合併工具**：每天把 12 個開源碼庫合併成一份，重複的碼自動整合

> 專案名稱 CheatTW 是暫定的，之後可以整個換掉。

## 收錄的碼庫

排越前面優先權越高（名稱衝突時以前面的為主），設定在 `tools/sources.json`。

| id | 碼庫 | 種類 | 說明 |
|---|---|---|---|
| tomvita | tomvita/MyNXCheats | git | Breeze 作者，含特殊碼 |
| 60fps | ChanseyIsTheBest/NX-60FPS-RES-GFX-Cheats | git | 60FPS、解析度、畫質 |
| bad1dea | bad1dea/NXCheats | git + IPS | MIT 授權，部分遊戲需要 IPS 修補檔，會一起收錄 |
| arch9sk7 | Arch9SK7/MyNXCheats | git | |
| enterprisefreak | EnterpriseFreak/nsw-atmos-cheats | git | |
| edizon | WerWolv/EdiZon_CheatsConfigsAndScripts | git | EdiZon 官方碼庫 |
| hamlet | HamletDuFromage/switch-cheats-db | release zip | GBAtemp 主檔 + 60FPS（AIO Updater 用的） |
| sthetix | sthetix/nx-cheats-db | release zip | 目前最大，含 CheatSlips |
| exploitz86 | exploitz86/switch-cheats-db | release zip | SwitchBlade 用的 |
| costelacnx | CostelaCNX/switch-cheats-db | release zip | |
| ibnux | ibnux/switch-cheat | git | 舊版整合碼庫 |
| othmanead | othmanead/switch-cheats | git | ibnux 分支 |

後面幾個是整合型碼庫，內容大量重複，合併時會自動去重。
**授權**：大部分沒有標示授權，公開發佈前請先徵求作者同意；每條碼都保留來源標記。

路徑一律自動辨識：只要長得像 `…/{TID}/cheats/{BID}.txt` 或 `…/{TID}/{BID}.txt` 就收，
所以 `atmosphere/titles/`、`contents/`、`遊戲名稱/TID/` 這些不同的資料夾結構都能讀。
某個來源抓不到（網址失效、改名）只會在 `report.json` 記一筆，不會影響其他來源。

## 資料夾

```
CheatTW/
├─ common/                 共用核心（overlay 和之後的主程式 .nro 都用這份）
│  ├─ include/dmntcht.h        dmnt:cht 服務 IPC（大氣層金手指引擎）
│  ├─ include/cheat_core.hpp   金手指檔解析、序列化、中文翻譯
│  ├─ include/search_engine.hpp 記憶體搜尋引擎（固定記憶體用量）
│  └─ tests/                   電腦上就能跑的單元測試
├─ overlay/                Tesla overlay（.ovl）
│  ├─ source/main.cpp          所有畫面
│  ├─ source/cheat_session.*   連線管理、開關、載入碼庫組合、修補檔
│  └─ source/search_task.*     背景執行緒跑搜尋、接 dmnt 讀記憶體
├─ data/
│  ├─ translations/zh_TW.tsv   中英對照表（英文<TAB>中文<TAB>分類）
│  └─ titles_zh.tsv            手動補充中文遊戲名（其他從 titledb 自動抓）
├─ tools/
│  ├─ merge_cheats.py          碼庫合併工具
│  ├─ sources.json             碼庫來源清單
│  └─ tests/                   合併測試與範例資料
└─ .github/workflows/          每天自動合併並發佈到 gh-pages
```

## 操作流程（overlay）

```
首頁 ─┬─ 分類（全部／戰鬥／金錢／道具／移動／畫面／其他）→ 開關金手指
      ├─ 全部關閉
      ├─ 線上碼庫 → 選組合載入（主碼不同的碼不能混用，所以分成組合）
      └─ 進階搜尋 → 輸入數值 → 搜尋 → 遊戲裡讓數值變化 → 接著搜尋 → 鎖定數值
```

流暢度的做法：

- 畫面只建一次，數字有變才更新（用 generation 計數判斷），不會每幀重算
- 讀 dmnt 的碼一次只拿 16 條，碼再多也不會卡
- 搜尋在背景執行緒跑，畫面可以照常操作，隨時可以取消
- overlay 隱藏時立刻釋放 dmnt 連線，不跟 Breeze／EdiZon-SE 搶（背景搜尋中例外）

## 相簿圖示

安裝包裡多了 `switch/CheatTW/CheatTW.nro`，在相簿會看到 CheatTW 的圖示（記憶體晶片＋金字）。
打開只顯示說明：你的 Tesla 組合鍵（讀 `config/tesla/config.ini`）、功能、插件／Tesla 選單／nx-ovlloader 有沒有裝好。
它不碰金手指，Tesla 插件的用法完全不變。

## 一鍵生成金手指

首頁「更多」→「一鍵生成金手指」：

1. 選項目：金錢／血量／道具／經驗值／其他
2. **先查碼庫**：本機碼庫（目前載入的和其他組合）裡名稱有相關字的碼（例如血量：血、生命、HP、無敵…，繁簡英文都比對）會先列出來，按 A 直接開啟；在別的組合裡的按 A 換成那個組合。都不是就選「自己找」
3. **引導搜尋**：輸入畫面上的數字 → 回遊戲讓它變一下 → 輸入新的數字，通常 2～3 次就找到
   - 自動用智慧搜尋（不用選型別）；遊戲資料區找不到會自動改搜全部記憶體
   - 剩 1 筆，或剩 4 筆以內而且一次都篩不掉（同一個值存了好幾份）就算找到
   - 數字一直變的可以改用自動追蹤
   - **血條模式**（畫面上沒有數字，例如格鬥遊戲的血條、氣條）：選「看不到數字（血條）」→ 保持不動，記下目前記憶體 → 回遊戲後只要回答「變少了（被打）／變多了（補血）／沒變（刻意不動）」；剩 1 筆就跳出輸入鎖定數值。先用小數找，找不到自動改用整數重來；剩 40 筆以內可以查看結果按 Y 試改。需要幾百 MB 的 SD 空間；格鬥遊戲建議在訓練模式做
4. 輸入要鎖定的數值，產生「[一鍵] 血量 鎖定 120」，規則跟自動追蹤按 Y 一樣（主程式 → 固定位址碼；遊戲資料區 → 指標碼，重開遊戲再做一次會自動驗證），加入後保持關閉

只輸入名稱、完全不玩就找到，大部分遊戲做不到（記憶體裡沒有變數名稱）。

## 進階搜尋

| 功能 | 用途 | 怎麼用 |
|---|---|---|
| 智慧搜尋（預設） | 不知道數值怎麼存 | 輸入畫面上的數字，同時試整數、float、double、×10、×100、2 bytes，結果標出存法 |
| 群組搜尋 | 最快，常常一次找到 | 輸入 2～3 個相關數字（例如血量 120、最大血量 150），只找彼此在 ±256 bytes 內的位置 |
| 未知數值 | 血條、體力條這類沒有數字的 | 先「記下目前記憶體」存到 SD，之後選變大了／變小了／沒變；剩 200 萬筆以下自動轉成一般結果 |
| 試改（Y） | 剩幾筆時確認是哪一個 | 結果上按 Y 暫時改成 999，回遊戲看畫面；再按一次或離開頁面自動改回 |
| 指標搜尋 | 重開遊戲也能用的碼 | 結果 → A →「指標搜尋」；重開遊戲後重新搜到新位址，用「用這個位址篩選指標」 |
| 跨版本移植 | 你的版本沒有碼 | 線上碼庫 →「從其他版本移植」，用多條碼投票找出新起點 |
| 自動追蹤 | 邊玩邊找，不用一直輸入數字 | 模式選「自動追蹤」→ 輸入目前數值 → 開始追蹤；縮成小浮層後回遊戲一直讓數值變動，剩 1 筆時浮層變綠色閃爍 |

### 自動追蹤

- 追蹤時遊戲不暫停，按鍵照常交給遊戲；小浮層預設在左上角，**按住 − 再按十字鍵**移動，位置記在 `switch/CheatTW/hud.txt`
- 按 Tesla 組合鍵（一次）打開完整畫面：A 回到小浮層、X 停止並看結果、B 停止並返回
- 剩 3 筆以下浮層變黃色；剩 1 筆、或剩下的幾筆數值和變化完全一樣（同一個值存了好幾份）時變綠色閃爍
- 淘汰規則：完全沒變、變太快（平均不到 1.5 秒變一次，例如計時器）、規律變化（連續 4 次間隔一樣）、太久沒動（別人還在變，它 30 秒以上沒變）、讀不到
- 1.6 萬筆以內放記憶體、每 0.5 秒一輪；超過時走 SD 卡、每 2.5 秒一輪，縮小後自動切回；第一次結果超過 20 萬筆要先縮小
- 小浮層只能在 Tesla 畫面範圍內（畫面左側約三分之一）移動
- 追蹤結束後在完整畫面按 **Y 產生大氣層金手指**：選項目 → 輸入數值 → 寫進 `atmosphere/contents/TID/cheats/BID.txt`（加入後保持關閉）
  - 位址在主程式：固定位址碼，重開遊戲也有效
  - 在遊戲資料區：自動指標搜尋，產生「（未驗證）」指標碼；重開遊戲後再追蹤一次按 Y，篩選通過就換成「（已驗證）」
  - 找不到指標：產生「（本次有效）」的固定位址碼

搜尋進度存在 `switch/CheatTW/search/`，退出 overlay 再進來可以接著搜。
記錄檔：`switch/CheatTW/search.log`、`switch/CheatTW/download.log`。

### 速度

- 一次跟系統要 512KB 記憶體（原本 64KB）；大區塊讀不到時自動改成 64KB 一塊一塊讀，不會漏掉
- 比對前先把每種存法換算成整數範圍，每個位置只讀一次；讀到 0 的位置直接跳過
- 接著搜尋、自動追蹤：位址相近的候選合併成一次讀取，只讀需要的範圍
- 未知數值：整段沒變的記憶體整段判斷，也不寫回快照
- 指標搜尋：記憶體只掃 1 遍，同時把像指標的值存成表（SD 卡），第 2、3 層改讀表；SD 卡寫不下時退回原本的做法
- 驗證指標、跨版本移植：同一段記憶體只讀一次
- 查碼庫：建名稱索引 `db/TID/BID.names.tsv`，在背景查詢；碼庫更新後自動重建
- 所有搜尋都顯示百分比和預估剩下的時間，按 B 取消

電腦上用假記憶體（288MB）量的結果：

| 功能 | 改前 | 改後 |
|---|---|---|
| 智慧搜尋（第一次） | CPU 4.5 秒、讀取 4608 次 | CPU 1.0 秒、讀取 576 次 |
| 接著搜尋（1.8 萬筆候選） | 讀取 229 MB | 讀取 76 MB |
| 指標搜尋 | 讀取 864 MB（掃 3 遍） | 讀取 288 MB（掃 1 遍） |
| 自動追蹤 5 輪（2 萬筆候選） | 讀取 88560 次 | 讀取 34665 次 |

### 記憶體用量（固定，跟結果多寡無關）

| 項目 | 大小 |
|---|---|
| 搜尋引擎本身（區段表等） | 約 16 KB（全域） |
| 搜尋緩衝（讀取區塊 512KB、SD 讀寫 2×128KB、合併讀取暫存 64KB；未知數值再加快照比對與位元表） | 約 0.8～1.4 MB，只在搜尋時配置，配置不到自動改小 |
| 指標搜尋（讀取區塊 512KB＋每層最多 4096 個節點） | 最多約 0.8 MB，只在搜尋時配置 |
| 背景執行緒 stack | 64 KB |
| 候選位址、記憶體快照、指標路徑 | 都存在 SD 卡 |

保護：結果超過 200 萬筆就停並保留上次結果；未知數值先確認 SD 卡空間；讀不到的頁面跳過；
搜尋時暫停遊戲、做完一定恢復。

### 金手指碼格式（產生的碼）

```
固定位址：  0TMR00AA AAAAAAAA VVVVVVVV         T=寬度 M=0主程式/1heap/2alias/3aslr
指標：      580F0000 AAAAAAAA                  F = [主程式 + A]
            580F1000 AAAAAAAA                  F = [F + A]（每層一條）
            780F0000 AAAAAAAA                  F += 最後偏移
            6T0F0000 VVVVVVVV VVVVVVVV         [F] = 數值
```

## 編譯 overlay

需要 devkitPro（devkitA64 + libnx）。

```bash
cd overlay
git submodule add https://github.com/WerWolv/libtesla libs/libtesla
make
```

輸出 `CheatTW.ovl`，放到 `sdmc:/switch/.overlays/`。
把 `data/translations/zh_TW.tsv` 複製到 `sdmc:/switch/CheatTW/zh_TW.tsv`。

**中文字型**：原版 libtesla 用系統內建字型，中文能不能完整顯示要實機確認。
如果出現方塊字，改用有支援中日韓字型的 libtesla 分支（例如 Ultrahand 維護的版本），換 submodule 就好。

## 電腦上的測試

```bash
# 核心解析與翻譯
cd common/tests
g++ -std=c++17 -I../include test_core.cpp ../source/cheat_core.cpp -o test_core && ./test_core

# 搜尋引擎（假記憶體）
g++ -std=c++17 -I../include test_search.cpp ../source/search_engine.cpp ../source/cheat_core.cpp -o test_search && ./test_search

# 碼庫合併
cd tools
python3 -m unittest tests/test_merge.py
python3 merge_cheats.py --out dist          # 實際抓全部碼庫跑一次（要網路）
python3 merge_cheats.py --out dist --only tomvita 60fps   # 只跑幾個來源
```

## 合併規則

| 情況 | 處理方式 |
|---|---|
| TitleID 相同、BuildID 不同 | 不合併（不同版本位址不同） |
| 碼的內容完全一樣 | 只留一條，`sources` 記錄所有來源 |
| 名稱一樣、內容不同 | 兩條都留，名稱加 `[來源]` |
| master code 不同 | 分成不同組合：`{BID}.txt`（推薦）、`{BID}.alt1.txt`… |
| 沒有 master code 的碼 | 放進每一組 |
| 只有標題沒有內容（分隔線） | 移除 |
| 超過 256 個字組的碼 | dmnt 載不進去，直接略過 |
| 超過 128 條 | 照樣輸出，索引標記 `over_limit` |
| 需要 IPS 修補檔 | 修補檔一起輸出，overlay 載入時自動裝到 `exefs_patches/cheattw_{來源}/`，重開遊戲後生效 |

輸出（`dist/`）：

```
index.json                 總索引（小）：中文／英文遊戲名、每個版本有幾組幾條
db/{TID}/{BID}.txt         標準大氣層格式，EdiZon-SE／Breeze 也能讀
db/{TID}/{BID}.alt1.txt    其他組合
db/{TID}/{BID}.meta.tsv    overlay 用的組合清單（簡單 TSV，不用解析 JSON）
db/{TID}/index.json        這款遊戲的詳細清單（中文名、分類、來源）
db/{TID}/patches/…         IPS 修補檔
report.json                每個來源讀到幾個檔、格式警告
```

App 只需要下載總索引和正在玩的那款遊戲的資料夾。

## 進度

- [x] dmnt:cht IPC、金手指解析、中文翻譯（已測試）
- [x] overlay：分類、開關、全部關閉、碼庫組合切換、修補檔安裝
- [x] 進階搜尋：固定記憶體、背景執行緒、7 種比較、鎖定／改值（引擎已測試）
- [x] 碼庫合併：12 個來源、自動辨識路徑、zip、IPS、中文遊戲名（已用範例資料測試）
- [ ] 實機編譯測試（overlay 只用替身標頭做過語法檢查）
- [ ] 實際跑一次全部碼庫的合併（這邊沒有網路，要在 GitHub Actions 或你的電腦跑）
- [ ] 下載功能（overlay 記憶體不夠跑 curl，交給主程式 .nro）
- [ ] 主程式 .nro：中文搜尋、下載碼庫
- [ ] 擴充中英對照表
- [x] 智慧搜尋、群組搜尋、未知數值、試改、指標搜尋、跨版本移植（引擎已測試，待實機）

## 致謝

dmnt:cht 介面參考 Atmosphère 與 EdiZon / EdiZon-SE（WerWolv、tomvita）。
所有碼的著作權屬於原作者，合併後每條碼都保留來源標記。
