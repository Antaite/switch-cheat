// CheatTW — 繁中金手指 Tesla overlay
//
// 畫面：
//   首頁 ─┬─ 分類 → 金手指列表（開關）
//         ├─ 全部關閉
//         ├─ 線上碼庫 → 選組合載入（master code 不同的分成不同組合）
//         └─ 進階搜尋 → 數值編輯 / 搜尋結果 → 鎖定數值、產生金手指碼
//
// 流暢度原則：
//   - 畫面元件只建一次，數字變動用 setValue 更新，不重建整個列表
//   - 用 session().generation() 判斷有沒有變，沒變就什麼都不做
//   - 記憶體搜尋在背景執行緒跑，畫面照常操作，可以隨時取消
#define TESLA_INIT_IMPL
#include <tesla.hpp>
#include <cstdlib>
#include <cstring>
#include <atomic>
#include <functional>
#include "cheat_session.hpp"
#include "search_task.hpp"
#include "downloader.hpp"
#include "ui.hpp"
#include "keyword_match.hpp"

using namespace cheattw;

static const char *kCategories[] = { "全部", "戰鬥", "金錢", "道具", "移動", "畫面", "其他" };
constexpr int kCategoryCount = sizeof(kCategories) / sizeof(kCategories[0]);

// 錯誤碼用 Switch 慣用的 2XXX-YYYY 格式，回報問題時好查
static std::string errorCode(Result rc) {
    char buf[16];
    std::snprintf(buf, sizeof(buf), "%04u-%04u", 2000 + (rc & 0x1FF), (rc >> 9) & 0x1FFF);
    return buf;
}

static void mainStatus(std::string &text, ui::Tone &tone) {
    auto &s = session();
    if (!s.isOpen()) {
        text = "dmnt 連不上（錯誤 " + errorCode(s.lastError()) + "）";
        tone = ui::Tone::Error;
    } else if (!s.hasGame()) {
        text = "目前沒有執行中的遊戲";
        tone = ui::Tone::Warn;
    } else if (s.cheats().empty()) {
        text = "這個遊戲版本還沒有金手指";
        tone = ui::Tone::Warn;
    } else {
        text = "dmnt 已連線 · 已開啟 " + std::to_string(s.enabledCount()) + " / " +
               std::to_string(s.cheats().size()) + " 條";
        tone = ui::Tone::Ok;
    }
}

// 只要 A 鍵的點擊處理
template <typename F>
static void onA(tsl::elm::ListItem *item, F fn) {
    item->setClickListener([fn](u64 keys) {
        if (!(keys & HidNpadButton_A)) return false;
        fn();
        return true;
    });
}

// ═══════════════ 數值輸入：數字鍵盤 ═══════════════
class GuiValueEdit : public tsl::Gui {
public:
    GuiValueEdit(std::string title, std::string initial, bool allowFloat,
                 std::function<void(const std::string &)> done)
        : title_(std::move(title)), initial_(std::move(initial)), allowFloat_(allowFloat), done_(std::move(done)) {}

    tsl::elm::Element *createUI() override {
        auto frame = new tsl::elm::OverlayFrame(title_, "用十字鍵選數字按 A，或直接點螢幕");
        frame->setContent(new ui::Keypad(initial_, allowFloat_, done_));
        return frame;
    }

private:
    std::string title_, initial_;
    bool allowFloat_;
    std::function<void(const std::string &)> done_;
};

static bool parseValue(ValueType t, const std::string &s, u64 &out) {
    if (s.empty() || s == "-" || s == ".") return false;
    char *end = nullptr;
    if (t == ValueType::F32 || t == ValueType::F64) {
        double v = std::strtod(s.c_str(), &end);
        if (*end) return false;
        out = encodeValue(t, v);
    } else if (s[0] == '-') {
        long long v = std::strtoll(s.c_str(), &end, 10);
        if (*end) return false;
        out = encodeValue(t, (double)v);
    } else {
        unsigned long long v = std::strtoull(s.c_str(), &end, 10);
        if (*end) return false;
        const size_t w = valueSize(t);
        out = w == 8 ? v : (v & ((1ull << (w * 8)) - 1));
    }
    return true;
}

// ═══════════════ 進階功能共用 ═══════════════
static bool parseDouble(const std::string &s, double &out) {
    if (s.empty() || s == "-" || s == ".") return false;
    char *end = nullptr;
    out = std::strtod(s.c_str(), &end);
    return end && *end == '\0';
}

static bool isFloatType(ValueType t) { return t == ValueType::F32 || t == ValueType::F64; }

// UI 直接讀記憶體用（不需要區段表）
struct DirectReader : MemoryReader {
    size_t regions(Region *, size_t) override { return 0; }
    bool read(uint64_t addr, void *buf, size_t size) override {
        return R_SUCCEEDED(dmntchtReadCheatProcessMemory(addr, buf, size));
    }
};

// 背景工作的進度文字
static std::string jobProgress() {
    auto &t = searchTask();
    const u64 total = t.progress().total, done = t.progress().done;
    const int pct = total ? (int)(done * 100 / total) : 0;
    std::string what, detail;
    switch (t.runningJob()) {
        case JobKind::Scan:
            what = "搜尋中";
            detail = t.engine().started() && !t.engine().inSnapshot()
                ? std::to_string(done) + " / " + std::to_string(total) + " 筆"
                : std::to_string(done >> 20) + " / " + std::to_string(total >> 20) + " MB";
            break;
        case JobKind::PointerSearch: what = "指標搜尋中"; detail = std::to_string(done >> 20) + " / " + std::to_string(total >> 20) + " MB"; break;
        case JobKind::PointerFilter: what = "篩選指標中"; detail = std::to_string(done) + " / " + std::to_string(total) + " 條"; break;
        case JobKind::Port:          what = "移植中"; detail = std::to_string(done) + " / " + std::to_string(total) + " 條"; break;
        default: return "";
    }
    const std::string eta = t.etaText();
    return what + " " + std::to_string(pct) + "%（" + detail + "）" + (eta.empty() ? "" : " " + eta) + "・按 B 取消";
}

// 搜尋類畫面共用：背景工作在跑時，按 B 是取消工作（不是離開）；自動追蹤除外（它本來就在背景跑）
static bool cancelOnB(u64 down) {
    if (!(down & HidNpadButton_B)) return false;
    auto &t = searchTask();
    if (!t.running() || t.runningJob() == JobKind::Track) return false;
    t.cancel();
    return true;
}

// ═══════════════ 指標：單一路徑的操作 ═══════════════
class GuiPtrAction : public tsl::Gui {
public:
    bool handleInput(u64 down, u64, const HidTouchState &, HidAnalogStickState, HidAnalogStickState) override {
        return cancelOnB(down);
    }
    explicit GuiPtrAction(PtrChain c) : chain_(c) {}

    tsl::elm::Element *createUI() override {
        enc_ = searchTask().pointerEncoding();
        DirectReader rd;
        u64 addr = 0;
        cur_ = 0;
        const bool ok = PointerSearch::resolve(rd, session().extents().mainBase, chain_, addr) &&
                        rd.read(addr, &cur_, valueSize(enc_.type));
        auto frame = new tsl::elm::OverlayFrame(PointerSearch::describe(chain_),
                                                ok ? "目前數值 " + formatEncoded(enc_, cur_) : "這條路徑現在讀不到");
        auto list = new tsl::elm::List();
        list->addItem(new ui::StatusBar([this](std::string &t, ui::Tone &tone) {
            t = msg_.empty() ? "產生的金手指重開遊戲也能用" : msg_;
            tone = msgTone_;
        }));
        lockNow_ = new tsl::elm::ListItem("鎖定為目前數值");
        onA(lockNow_, [this, ok]() { if (ok) make(cur_); else setMsg("這條路徑現在讀不到", false); });
        list->addItem(lockNow_);
        lockCustom_ = new tsl::elm::ListItem("鎖定為自訂數值…");
        onA(lockCustom_, [this]() {
            tsl::changeTo<GuiValueEdit>("鎖定數值", formatEncoded(enc_, cur_), isFloatType(enc_.type) || enc_.scale > 1,
                [this](const std::string &s) {
                    double d;
                    if (parseDouble(s, d)) make(encodeDisplay(enc_, d)); else setMsg("數值格式不對", false);
                });
        });
        list->addItem(lockCustom_);
        frame->setContent(new ui::SplitView(list, new ui::HelpBox([this]() -> std::string {
            auto *f = getFocusedElement();
            if (f == lockNow_) return "產生一條指標金手指，讓這個數值一直維持現在的值。重開遊戲也有效，可以分享給別人。";
            if (f == lockCustom_) return "先輸入想要的數字（例如金錢 999999），再產生指標金手指一直維持這個值。";
            return "路徑的意思：從主程式固定位置出發，每個「→ +數字」是讀一次指標再往後加的偏移。";
        }), 170));
        return frame;
    }

private:
    void setMsg(const std::string &m, bool ok) { msg_ = m; msgTone_ = ok ? ui::Tone::Ok : ui::Tone::Error; }
    void make(u64 raw) {
        Cheat c = PointerSearch::makeCheat("[指標] 鎖定 " + formatEncoded(enc_, raw), chain_, enc_.type, raw);
        std::string m;
        const Result rc = session().addOwnCheat(c, true, m);
        setMsg(m, R_SUCCEEDED(rc));
    }

    PtrChain chain_;
    Encoding enc_{ValueType::U32, 1};
    u64 cur_ = 0;
    tsl::elm::ListItem *lockNow_ = nullptr, *lockCustom_ = nullptr;
    std::string msg_;
    ui::Tone msgTone_ = ui::Tone::Ok;
};

// ═══════════════ 指標：結果列表 ═══════════════
class GuiPtrResults : public tsl::Gui {
public:
    tsl::elm::Element *createUI() override {
        auto &task = searchTask();
        const size_t total = task.pointerCount();
        const Encoding enc = task.pointerEncoding();
        auto frame = new tsl::elm::OverlayFrame("指標搜尋結果", "共 " + std::to_string(total) + " 條");
        auto list = new tsl::elm::List();
        static PtrChain buf[kShow];
        const size_t n = PointerSearch::read(task.pointerPath(), buf, kShow, 0);
        DirectReader rd;
        for (size_t i = 0; i < n; ++i) {
            u64 addr = 0, v = 0;
            const bool ok = PointerSearch::resolve(rd, session().extents().mainBase, buf[i], addr) &&
                            rd.read(addr, &v, valueSize(enc.type));
            auto item = new tsl::elm::ListItem(PointerSearch::describe(buf[i]), ok ? formatEncoded(enc, v) : "讀不到");
            const PtrChain c = buf[i];
            onA(item, [c]() { tsl::changeTo<GuiPtrAction>(c); });
            list->addItem(item);
        }
        if (n == 0) list->addItem(new tsl::elm::ListItem("沒有找到指標路徑"));
        const bool many = total > 20;
        frame->setContent(new ui::SplitView(list, new ui::HelpBox([many]() {
            return std::string("每條是一個從主程式到數值的路徑，右邊是現在讀到的值。層數越少越穩定，建議選上面幾條。") +
                   (many ? "\n路徑還很多：重開遊戲後重新搜到這個數值，在結果上選「用這個位址篩選指標」，剩下的就是每次都有效的路徑。" : "");
        }), 200));
        return frame;
    }

private:
    static constexpr size_t kShow = 40;
};

// ═══════════════ 進階搜尋：單一結果的操作 ═══════════════
class GuiResultAction : public tsl::Gui {
public:
    bool handleInput(u64 down, u64, const HidTouchState &, HidAnalogStickState, HidAnalogStickState) override {
        return cancelOnB(down);
    }
    GuiResultAction(u64 addr, u64 current, Encoding enc) : addr_(addr), current_(current), enc_(enc) {}

    tsl::elm::Element *createUI() override {
        auto &task = searchTask();
        u8 region = 1;
        u64 offset = 0;
        std::string where;
        const bool known = task.locate(addr_, region, offset, where);

        auto frame = new tsl::elm::OverlayFrame(known ? where : "未知區段",
                                                "目前數值 " + formatEncoded(enc_, current_) + "（" + encodingName(enc_) + "）");
        auto list = new tsl::elm::List();
        list->addItem(new ui::StatusBar([this](std::string &t, ui::Tone &tone) {
            if (searchTask().running()) { t = jobProgress(); tone = ui::Tone::Warn; return; }
            t = msg_.empty() ? "選擇要怎麼處理這個位址" : msg_;
            tone = msgTone_;
        }));

        const bool allowDot = isFloatType(enc_.type) || enc_.scale > 1;
        if (known) {
            lockNow_ = new tsl::elm::ListItem("鎖定為目前數值");
            onA(lockNow_, [this, region, offset, where]() { makeLock(region, offset, where, current_); });
            list->addItem(lockNow_);

            lockCustom_ = new tsl::elm::ListItem("鎖定為自訂數值…");
            onA(lockCustom_, [this, region, offset, where, allowDot]() {
                tsl::changeTo<GuiValueEdit>("鎖定數值", formatEncoded(enc_, current_), allowDot,
                    [this, region, offset, where](const std::string &s) {
                        double d;
                        if (parseDouble(s, d)) makeLock(region, offset, where, encodeDisplay(enc_, d));
                        else setMsg("數值格式不對", false);
                    });
            });
            list->addItem(lockCustom_);
        }

        writeOnce_ = new tsl::elm::ListItem("只改一次（不鎖定）…");
        onA(writeOnce_, [this, allowDot]() {
            tsl::changeTo<GuiValueEdit>("改成", formatEncoded(enc_, current_), allowDot, [this](const std::string &s) {
                double d;
                if (!parseDouble(s, d)) { setMsg("數值格式不對", false); return; }
                const u64 bits = encodeDisplay(enc_, d);
                const Result rc = dmntchtWriteCheatProcessMemory(addr_, &bits, valueSize(enc_.type));
                setMsg(R_SUCCEEDED(rc) ? "已寫入" : "寫入失敗", R_SUCCEEDED(rc));
            });
        });
        list->addItem(writeOnce_);

        list->addItem(new tsl::elm::CategoryHeader("重開遊戲也能用"));
        ptrSearch_ = new tsl::elm::ListItem("指標搜尋", "約 1～3 分鐘");
        onA(ptrSearch_, [this]() {
            std::string why;
            if (!searchTask().startPointerSearch(addr_, enc_, &why)) setMsg("無法開始：" + why, false);
        });
        list->addItem(ptrSearch_);

        ptrFilter_ = new tsl::elm::ListItem("用這個位址篩選指標", searchTask().pointerCount() ? std::to_string(searchTask().pointerCount()) + " 條" : "還沒有");
        onA(ptrFilter_, [this]() {
            std::string why;
            if (!searchTask().startPointerFilter(addr_, &why)) setMsg("無法開始：" + why, false);
        });
        list->addItem(ptrFilter_);

        ptrView_ = new tsl::elm::ListItem("查看指標結果");
        onA(ptrView_, []() { if (searchTask().pointerCount() && !searchTask().running()) tsl::changeTo<GuiPtrResults>(); });
        list->addItem(ptrView_);

        frame->setContent(new ui::SplitView(list, new ui::HelpBox([this]() { return help(); }), 190));
        return frame;
    }

    void update() override {
        if (!searchTask().takeFinished()) return;
        const SearchResult r = searchTask().lastResult();
        setMsg(r == SearchResult::Ok ? searchTask().summary() : std::string(searchResultText(r)), r == SearchResult::Ok);
        ptrFilter_->setValue(std::to_string(searchTask().pointerCount()) + " 條");
    }

private:
    std::string help() {
        auto *f = getFocusedElement();
        if (f == lockNow_) return "產生一條金手指，讓這個位址一直維持現在的值（例如血量不會再減少）。名稱開頭是 [自製]。";
        if (f == lockCustom_) return "先輸入想要的數字（例如金錢 999999），再產生金手指一直維持這個值。";
        if (f == writeOnce_) return "直接改成你輸入的值，不產生金手指；遊戲之後還是會照常改變它。";
        if (f == ptrSearch_) return "一般鎖定的位址每次開遊戲都會變。指標搜尋會找出「從主程式出發、經過幾層指標到這裡」的路徑，產生的碼重開遊戲也能用。搜尋時遊戲會暫停。";
        if (f == ptrFilter_) return "指標路徑通常會找到很多條。重開遊戲後重新搜到同一個數值的新位址，在這裡篩選：只留下仍然指到新位址的路徑。";
        if (f == ptrView_) return "看目前存著的指標路徑，選一條產生金手指。";
        return "選擇要怎麼處理這個位址。";
    }
    void setMsg(const std::string &m, bool ok) { msg_ = m; msgTone_ = ok ? ui::Tone::Ok : ui::Tone::Error; }
    void makeLock(u8 region, u64 offset, const std::string &where, u64 bits) {
        Cheat c = makeStaticWriteCheat("[自製] 鎖定 " + where + " = " + formatEncoded(enc_, bits), region, offset, enc_.type, bits);
        std::string m;
        const Result rc = session().addOwnCheat(c, true, m);
        setMsg(m, R_SUCCEEDED(rc));
    }

    u64 addr_, current_;
    Encoding enc_;
    tsl::elm::ListItem *lockNow_ = nullptr, *lockCustom_ = nullptr, *writeOnce_ = nullptr;
    tsl::elm::ListItem *ptrSearch_ = nullptr, *ptrFilter_ = nullptr, *ptrView_ = nullptr;
    std::string msg_;
    ui::Tone msgTone_ = ui::Tone::Ok;
};

// ═══════════════ 進階搜尋：結果列表（Y 試改） ═══════════════
class GuiResults : public tsl::Gui {
public:
    ~GuiResults() override {
        // 離開畫面時，試改過的全部改回原值
        for (size_t i = 0; i < n_; ++i)
            if (trying_[i]) dmntchtWriteCheatProcessMemory(candAddr(buf_[i]), &orig_[i], valueSize(encOf(i).type));
    }

    tsl::elm::Element *createUI() override {
        auto &task = searchTask();
        auto &eng = task.engine();
        auto frame = new tsl::elm::OverlayFrame("搜尋結果", "共 " + std::to_string(eng.count()) + " 筆，顯示前 " +
                                                std::to_string(std::min<u64>(eng.count(), kShow)) + " 筆");
        auto list = new tsl::elm::List();
        n_ = eng.peek(buf_, kShow, 0);
        DirectReader rd;
        for (size_t i = 0; i < n_; ++i) {
            const Encoding e = encOf(i);
            const u64 addr = candAddr(buf_[i]);
            cur_[i] = 0;
            ok_[i] = rd.read(addr, &cur_[i], valueSize(e.type));
            trying_[i] = false;
            std::string where;
            u8 r; u64 off;
            if (!task.locate(addr, r, off, where)) {
                char tmp[24];
                std::snprintf(tmp, sizeof(tmp), "%llX", (unsigned long long)addr);
                where = tmp;
            }
            items_[i] = new tsl::elm::ListItem(where, label(i));
            items_[i]->setClickListener([this, i](u64 keys) {
                if (keys & HidNpadButton_A) {
                    tsl::changeTo<GuiResultAction>(candAddr(buf_[i]), cur_[i], encOf(i));
                    return true;
                }
                if (keys & HidNpadButton_Y) { toggleTry(i); return true; }
                return false;
            });
            list->addItem(items_[i]);
        }
        if (n_ == 0) list->addItem(new tsl::elm::ListItem("沒有結果"));
        tooMany_ = eng.count() > kShow;
        frame->setContent(new ui::SplitView(list, new ui::HelpBox([this]() { return help(); }), 200));
        return frame;
    }

private:
    static constexpr size_t kShow = 40;

    Encoding encOf(size_t i) const { return searchTask().engine().encoding(candEnc(buf_[i])); }

    std::string label(size_t i) const {
        if (!ok_[i]) return "讀不到";
        const Encoding e = encOf(i);
        std::string v = trying_[i] ? "試改中 " : "";
        v += formatEncoded(e, cur_[i]);
        const SearchMode m = searchTask().engine().mode();
        if (m == SearchMode::Smart || m == SearchMode::Track) v += "・" + encodingName(e);
        return v;
    }

    // Y：暫時改成 999（本來就是 999 就改 777），回遊戲看畫面數字有沒有跟著變；再按一次改回來
    void toggleTry(size_t i) {
        if (!ok_[i]) return;
        const Encoding e = encOf(i);
        const u64 addr = candAddr(buf_[i]);
        const size_t w = valueSize(e.type);
        if (trying_[i]) {
            dmntchtWriteCheatProcessMemory(addr, &orig_[i], w);
            cur_[i] = orig_[i];
            trying_[i] = false;
        } else {
            orig_[i] = cur_[i];
            u64 test = encodeDisplay(e, 999);
            if (test == cur_[i]) test = encodeDisplay(e, 777);
            if (R_SUCCEEDED(dmntchtWriteCheatProcessMemory(addr, &test, w))) { cur_[i] = test; trying_[i] = true; }
        }
        items_[i]->setValue(label(i));
    }

    std::string help() {
        std::string h = "按 Y「試改」：暫時改成 999，回遊戲看畫面數字有沒有跟著變，有變就是它；再按一次 Y 改回原值（離開這頁也會自動改回）。按 A 鎖定或做指標搜尋。";
        auto *f = getFocusedElement();
        for (size_t i = 0; i < n_; ++i) {
            if (f != items_[i]) continue;
            int32_t offs[2];
            DirectReader rd;
            const int k = searchTask().engine().groupNeighbors(rd, candAddr(buf_[i]), offs);
            if (k > 0) {
                h += "\n群組：";
                for (int j = 0; j < k; ++j) h += (j ? "、" : "") + std::string(offs[j] > 0 ? "+" : "") + std::to_string(offs[j]) + " bytes 處有第 " + std::to_string(j + 2) + " 個數值";
            }
        }
        if (tooMany_) h += "\n結果還很多，建議回上一頁，在遊戲裡讓數值變化後再搜一次。";
        return h;
    }

    Candidate buf_[kShow];
    u64 cur_[kShow] = {}, orig_[kShow] = {};
    bool ok_[kShow] = {}, trying_[kShow] = {};
    tsl::elm::ListItem *items_[kShow] = {};
    size_t n_ = 0;
    bool tooMany_ = false;
};

// ═══════════════ 自動追蹤：小浮層／完整畫面 ═══════════════
// 小浮層：按鍵交還給遊戲（requestForeground(false)），只在角落畫一小塊；
//         暫時接手 Tesla 組合鍵，按一次就切到完整畫面（不用按兩次）。
// 按住 − 再按十字鍵移動浮層，位置存到 switch/CheatTW/hud.txt。
static SearchSettings g_ui;          // 數值存成 char[32]，可以直接存檔
static u64 g_realCombo = 0;          // 小浮層期間暫存的 Tesla 組合鍵
static bool g_miniActive = false;
static bool g_wantFull = false;      // overlay 被隱藏過（例如按了 HOME）：下次顯示時直接開完整畫面
constexpr u64 kNeverCombo = 1ull << 63;   // 不可能按出來的組合：讓 Tesla 暫時不處理組合鍵

static void restoreCombo() {
    if (g_miniActive) {
        tsl::cfg::launchCombo = g_realCombo;
        g_miniActive = false;
    }
}

// 產生金手指時選「這是什麼數值」，用在碼的名稱：[追蹤] 金錢 鎖定 999999
class GuiLabelPick : public tsl::Gui {
public:
    explicit GuiLabelPick(std::function<void(const std::string &)> done,
                          std::string title = "這是什麼數值？", std::string sub = "用在金手指的名稱")
        : done_(std::move(done)), title_(std::move(title)), sub_(std::move(sub)) {}
    tsl::elm::Element *createUI() override {
        auto frame = new tsl::elm::OverlayFrame(title_, sub_);
        auto list = new tsl::elm::List();
        for (const char *label : {"金錢", "血量", "道具", "經驗值", "其他"}) {
            auto *it = new tsl::elm::ListItem(label);
            const std::string l = label;
            onA(it, [this, l]() { picked_ = l; });   // 下一幀在 update() 才返回，避免在按鈕處理中把自己刪掉
            list->addItem(it);
        }
        frame->setContent(list);
        return frame;
    }
    void update() override {
        if (picked_.empty()) return;
        // 返回後這一頁就被刪掉了，所以先把要用的東西複製出來
        auto callback = done_;
        const std::string label = picked_;
        tsl::goBack();
        callback(label);
    }
private:
    std::function<void(const std::string &)> done_;
    std::string title_, sub_, picked_;
};

// ═══════════════ 產生大氣層金手指（自動追蹤、一鍵生成共用） ═══════════════
// 用目前搜尋結果的第一筆：位址在主程式 → 固定位址碼；
// 否則找從主程式出發的指標路徑（之前開遊戲搜過就先拿來驗證）；都不行 → 只在這次有效的碼。
// 碼的名稱：「{prefix} 金錢 鎖定 999999」，加入後保持關閉。
class CheatMaker {
public:
    explicit CheatMaker(std::string prefix) : prefix_(std::move(prefix)) {}

    bool busy() const { return gen_ != Gen::Idle; }
    bool done() const { return done_; }
    const std::string &msg() const { return msg_; }
    ui::Tone tone() const { return tone_; }
    void clear() { msg_.clear(); done_ = false; }

    static Candidate firstCandidate() {
        Candidate c{0, 0};
        searchTask().engine().peek(&c, 1, 0);
        return c;
    }

    // 選項目 → 輸入數值 → 產生
    void ask() {
        tsl::changeTo<GuiLabelPick>([this](const std::string &label) { askValue(label); });
    }

    void askValue(const std::string &label) {
        const Candidate c = firstCandidate();
        const Encoding e = searchTask().engine().encoding(candEnc(c));
        tsl::changeTo<GuiValueEdit>("鎖定成多少？", formatEncoded(e, c.value), isFloatType(e.type) || e.scale > 1,
            [this, label](const std::string &text) { generate(label, text); });
    }

    void generate(const std::string &label, const std::string &text) {
        done_ = false;
        double d;
        if (!parseDouble(text, d)) { set("數值格式不對", ui::Tone::Error); return; }
        const Candidate c = firstCandidate();
        pendAddr_ = candAddr(c);
        pendEnc_ = searchTask().engine().encoding(candEnc(c));
        pendRaw_ = encodeDisplay(pendEnc_, d);
        pendLabel_ = label;
        pendBase_ = prefix_ + " " + label + " 鎖定 " + formatEncoded(pendEnc_, pendRaw_);

        u8 region = 1;
        u64 off = 0;
        std::string where;
        const bool known = searchTask().locate(pendAddr_, region, off, where);
        if (known && region == 0) {
            // 位址在主程式裡：位置固定，直接產生固定位址碼，重開遊戲也有效
            add(makeStaticWriteCheat(pendBase_, 0, off, pendEnc_.type, pendRaw_), "", "");
            return;
        }
        std::string why;
        if (searchTask().pointerFromEarlierRun()) {
            // 之前那次開遊戲搜過指標：先用這次的位址篩，留下來的就是驗證過的路徑
            if (searchTask().startPointerFilter(pendAddr_, &why)) { gen_ = Gen::Filter; set("驗證之前的指標路徑中…", ui::Tone::Warn); return; }
        }
        startSearch();
    }

    // 畫面每幀呼叫
    void poll() {
        if (gen_ == Gen::Idle || searchTask().running()) return;
        searchTask().takeFinished();
        const bool ok = searchTask().lastResult() == SearchResult::Ok && searchTask().pointerCount() > 0;
        PtrChain chain;
        if (gen_ == Gen::Filter) {
            gen_ = Gen::Idle;
            if (ok && searchTask().bestPointer(chain)) {
                add(PointerSearch::makeCheat(pendBase_ + "（已驗證）", chain, pendEnc_.type, pendRaw_),
                    prefix_ + " " + pendLabel_ + " 鎖定", "未驗證");
                return;
            }
            startSearch();   // 舊路徑都不對了：重新找
            return;
        }
        gen_ = Gen::Idle;
        if (ok && searchTask().bestPointer(chain)) {
            add(PointerSearch::makeCheat(pendBase_ + "（未驗證）", chain, pendEnc_.type, pendRaw_), "", "");
            msg_ += "。下次重開遊戲再找一次並產生，會自動驗證";
            return;
        }
        fallbackThisRun("找不到指標路徑");
    }

    void cancel() { gen_ = Gen::Idle; }

private:
    enum class Gen : u8 { Idle, Filter, Search };

    void set(const std::string &m, ui::Tone t) { msg_ = m; tone_ = t; }

    void startSearch() {
        std::string why;
        if (searchTask().startPointerSearch(pendAddr_, pendEnc_, &why)) {
            gen_ = Gen::Search;
            set("找從主程式出發的指標路徑中（約 1～3 分鐘）…", ui::Tone::Warn);
        } else {
            gen_ = Gen::Idle;
            fallbackThisRun("無法開始指標搜尋：" + why);
        }
    }

    // 找不到指標：產生只在這次開遊戲有效的碼
    void fallbackThisRun(const std::string &reason) {
        u8 region = 1;
        u64 off = 0;
        std::string where;
        if (!searchTask().locate(pendAddr_, region, off, where)) { set(reason + "，這個位址也無法產生金手指", ui::Tone::Error); done_ = true; return; }
        add(makeStaticWriteCheat(pendBase_ + "（本次有效）", region, off, pendEnc_.type, pendRaw_), "", "");
        msg_ = reason + "：" + msg_ + "（重開遊戲後要重找）";
    }

    void add(const Cheat &c, const std::string &replacePrefix, const std::string &mark) {
        std::string m;
        const Result rc = replacePrefix.empty() ? session().addOwnCheat(c, false, m)
                                                : session().replaceOwnCheat(c, false, replacePrefix, mark, m);
        set(R_SUCCEEDED(rc) ? "已產生「" + c.name + "」，" + m : m, R_SUCCEEDED(rc) ? ui::Tone::Ok : ui::Tone::Error);
        done_ = true;
    }

    std::string prefix_;
    Gen gen_ = Gen::Idle;
    bool done_ = false;
    std::string msg_, pendLabel_, pendBase_;
    ui::Tone tone_ = ui::Tone::Ok;
    u64 pendAddr_ = 0, pendRaw_ = 0;
    Encoding pendEnc_{ValueType::U32, 1};
};

class GuiTrack;

class TrackView : public tsl::elm::Element {
public:
    explicit TrackView(GuiTrack *g) : gui_(g) {}
    void draw(tsl::gfx::Renderer *r) override;
    void layout(u16, u16, u16, u16) override {}
    tsl::elm::Element *requestFocus(tsl::elm::Element *, tsl::FocusDirection) override { return this; }
    void drawHighlight(tsl::gfx::Renderer *) override {}

private:
    GuiTrack *gui_;
};

class GuiTrack : public tsl::Gui {
public:
    static constexpr s32 kHudW = 300, kHudH = 112;

    GuiTrack() { loadPos(); }
    ~GuiTrack() override {
        if (g_miniActive) {
            restoreCombo();
            tsl::hlp::requestForeground(true);
        }
    }

    tsl::elm::Element *createUI() override {
        enterMini();
        return new TrackView(this);
    }

    void update() override {
        ++tick_;
        if (g_wantFull) { g_wantFull = false; full_ = true; }
        maker_.poll();
        if (tick_ % 6 == 0) stats_ = searchTask().trackStats();
        if (!searchTask().tracking() && !finished_ && searchTask().lastJob() == JobKind::Track) {
            finished_ = true;
            searchTask().takeFinished();
            stats_ = searchTask().trackStats();
            if (searchTask().engine().count() > 0) searchTask().persist(g_ui);   // 存檔，之後可以接著搜
        }
    }

    bool handleInput(u64 down, u64 held, const HidTouchState &, HidAnalogStickState, HidAnalogStickState) override {
        if (!full_) {
            // 小浮層：遊戲照常收到按鍵，這裡只看兩組按鍵，其他全部忽略
            if ((held & g_realCombo) == g_realCombo && (down & g_realCombo)) { enterFull(); return true; }
            if (held & HidNpadButton_Minus) {
                const s32 step = 6;
                if (held & HidNpadButton_AnyLeft)  x_ -= step;
                if (held & HidNpadButton_AnyRight) x_ += step;
                if (held & HidNpadButton_AnyUp)    y_ -= step;
                if (held & HidNpadButton_AnyDown)  y_ += step;
                clampPos();
                moved_ = true;
            } else if (moved_) {
                savePos();
                moved_ = false;
            }
            return true;
        }
        // 完整畫面
        if (down & HidNpadButton_Y) {                            // 產生大氣層金手指
            if (finished_ && !maker_.busy() && !searchTask().running() && searchTask().engine().count() > 0) maker_.ask();
            return true;
        }
        if (down & HidNpadButton_A) {
            if (searchTask().tracking()) enterMini();          // 回到小浮層繼續追蹤
            else openResults();
            return true;
        }
        if (down & HidNpadButton_X) {                            // 停止並查看結果
            stopAndWait();
            openResults();
            return true;
        }
        if (down & HidNpadButton_B) {                            // 停止並返回
            stopAndWait();
            tsl::goBack();
            return true;
        }
        return true;
    }

    // 給畫面用
    bool generating() const { return maker_.busy(); }
    const std::string &genMsg() const { return maker_.msg(); }
    ui::Tone genTone() const { return maker_.tone(); }
    bool full() const { return full_; }
    bool finished() const { return finished_; }
    const TrackStats &stats() const { return stats_; }
    s32 x() const { return x_; }
    s32 y() const { return y_; }
    u32 tick() const { return tick_; }

private:
    void enterMini() {
        full_ = false;
        if (!g_miniActive) {
            g_realCombo = tsl::cfg::launchCombo;
            tsl::cfg::launchCombo = kNeverCombo;
            g_miniActive = true;
        }
        tsl::hlp::requestForeground(false);
    }

    void enterFull() {
        restoreCombo();
        tsl::hlp::requestForeground(true);
        full_ = true;
    }

    void stopAndWait() {
        if (searchTask().running()) {
            searchTask().cancel();
            searchTask().join();   // 背景一輪最多約 50 毫秒就會停
        }
        maker_.cancel();
        searchTask().takeFinished();
        if (searchTask().engine().count() > 0) searchTask().persist(g_ui);
    }

    static void openResults() {
        restoreCombo();
        tsl::goBack();                 // 先回到搜尋頁，再開結果，按 B 才會回到搜尋頁
        tsl::changeTo<GuiResults>();
    }

    void clampPos() {
        x_ = std::max<s32>(0, std::min<s32>(x_, tsl::cfg::FramebufferWidth - kHudW));
        y_ = std::max<s32>(0, std::min<s32>(y_, tsl::cfg::FramebufferHeight - kHudH));
    }
    void loadPos() {
        if (FILE *f = std::fopen((std::string(kAppDir) + "/hud.txt").c_str(), "r")) {
            int a = 0, b = 0;
            if (std::fscanf(f, "%d %d", &a, &b) == 2) { x_ = a; y_ = b; }
            std::fclose(f);
        }
        clampPos();
    }
    void savePos() {
        mkdirs(kAppDir);
        if (FILE *f = std::fopen((std::string(kAppDir) + "/hud.txt").c_str(), "w")) {
            std::fprintf(f, "%d %d\n", (int)x_, (int)y_);
            std::fclose(f);
        }
    }

    bool full_ = false, finished_ = false, moved_ = false;
    CheatMaker maker_{"[追蹤]"};
    TrackStats stats_;
    s32 x_ = 12, y_ = 12;   // 預設左上角
    u32 tick_ = 0;
};

static std::string topValues(const TrackStats &st) {
    std::string s;
    for (int i = 0; i < st.topCount; ++i) {
        const Encoding e = searchTask().engine().encoding((uint8_t)(st.top[i].addr >> 56));
        if (i) s += "　";
        s += formatEncoded(e, st.top[i].value);
    }
    return s.empty() ? "—" : s;
}

static const char *stateText(const TrackStats &st, bool finished) {
    switch (st.state) {
        case TrackState::WaitingChange: return "請在遊戲裡讓數值變動";
        case TrackState::Narrowing:     return finished ? "已停止" : "追蹤中…";
        case TrackState::Near:          return finished ? "已停止" : "快找到了！";
        case TrackState::Found:         return "找到了！";
        case TrackState::Lost:          return "全部淘汰了，請重新搜尋";
    }
    return "";
}

void TrackView::draw(tsl::gfx::Renderer *r) {
    const TrackStats &st = gui_->stats();
    if (!gui_->full()) {
        // ── 小浮層：其他地方全部透明 ──
        r->clearScreen();
        const s32 x = gui_->x(), y = gui_->y(), w = GuiTrack::kHudW, h = GuiTrack::kHudH;
        tsl::Color bg = {0x0, 0x0, 0x0, 0xC}, fg = ui::kText;
        if (st.state == TrackState::Near) { bg = {0x5, 0x4, 0x0, 0xD}; fg = {0xF, 0xE, 0x8, 0xF}; }
        if (st.state == TrackState::Found) {
            const bool on = (gui_->tick() / 20) % 2 == 0;   // 綠色閃爍
            bg = on ? tsl::Color{0x0, 0x7, 0x3, 0xE} : tsl::Color{0x0, 0x4, 0x2, 0xD};
            fg = {0xD, 0xF, 0xD, 0xF};
        }
        if (st.state == TrackState::Lost) bg = {0x5, 0x1, 0x1, 0xD};
        r->drawRect(x, y, w, h, ui::a(bg));
        const std::string line1 = "自動追蹤　剩 " + std::to_string(st.alive) + " 筆" + (st.onSd ? "（慢速）" : "");
        r->drawString(line1.c_str(), false, x + 12, y + 28, 18, ui::a(fg));
        const std::string line2 = st.state == TrackState::Found ? "找到了！按 Tesla 組合鍵查看" : stateText(st, gui_->finished());
        r->drawString(line2.c_str(), false, x + 12, y + 58, 18, ui::a(fg));
        const std::string line3 = r->limitStringLength(topValues(st), false, 17, w - 24);
        r->drawString(line3.c_str(), false, x + 12, y + 90, 17, ui::a(ui::kSub));
        return;
    }

    // ── 完整畫面 ──
    r->fillScreen(ui::a(tsl::style::color::ColorFrameBackground));
    r->drawString("自動追蹤", false, 20, 50, 30, ui::a(ui::kText));
    r->drawString(stateText(st, gui_->finished()), false, 20, 80, 16, ui::a(ui::kSub));
    s32 y = 140;
    const std::string alive = "剩下 " + std::to_string(st.alive) + " 筆（第 " + std::to_string(st.round) + " 輪）";
    r->drawString(alive.c_str(), false, 20, y, 22, ui::a(ui::kText));
    y += 50;
    r->drawString("目前最可能的位址：", false, 20, y, 18, ui::a(ui::kSub));
    y += 36;
    for (int i = 0; i < st.topCount; ++i) {
        const Encoding e = searchTask().engine().encoding((uint8_t)(st.top[i].addr >> 56));
        std::string where;
        u8 rt; u64 off;
        if (!searchTask().locate(st.top[i].addr & kAddrMask, rt, off, where)) where = "?";
        const std::string line = where + "　" + formatEncoded(e, st.top[i].value) + "（變了 " + std::to_string(st.top[i].changes) + " 次）";
        r->drawString(line.c_str(), false, 30, y, 18, ui::a(ui::kText));
        y += 34;
    }
    y += 20;
    if (gui_->generating() || !gui_->genMsg().empty()) {
        const std::string msg = gui_->generating() && searchTask().running() ? gui_->genMsg() + "\n" + jobProgress() : gui_->genMsg();
        const ui::Tone t = gui_->generating() ? ui::Tone::Warn : gui_->genTone();
        const tsl::Color c = t == ui::Tone::Ok ? ui::kOkText : t == ui::Tone::Warn ? ui::kWarnText : ui::kErrText;
        for (const auto &line : ui::wrapText(r, msg, tsl::cfg::FramebufferWidth - 40, 17)) {
            r->drawString(line.c_str(), false, 20, y, 17, ui::a(c));
            y += 26;
        }
        y += 10;
    }
    const char *help = gui_->finished()
        ? "追蹤結束。按 Y 產生大氣層金手指（先選項目、再輸入數值，加入後保持關閉，到首頁開啟）；按 A 查看全部結果。"
        : "繼續在遊戲裡讓數值變動，追蹤會自動縮小範圍。剩 1 筆時浮層會變綠色閃爍。";
    for (const auto &line : ui::wrapText(r, help, tsl::cfg::FramebufferWidth - 40, 17)) {
        r->drawString(line.c_str(), false, 20, y, 17, ui::a(ui::kSub));
        y += 26;
    }
    const char *keys = gui_->generating() ? "產生中…　B 取消並返回"
                     : gui_->finished() ? "Y 產生金手指　A 查看結果　B 返回"
                                        : "A 回到小浮層　X 停止並看結果　B 停止並返回";
    r->drawRect(15, tsl::cfg::FramebufferHeight - 73, tsl::cfg::FramebufferWidth - 30, 1, ui::a(ui::kLine));
    r->drawString(keys, false, 30, tsl::cfg::FramebufferHeight - 30, 18, ui::a(ui::kText));
}

// ═══════════════ 進階搜尋：主畫面 ═══════════════

class GuiSearch : public tsl::Gui {
public:
    bool handleInput(u64 down, u64, const HidTouchState &, HidAnalogStickState, HidAnalogStickState) override {
        return cancelOnB(down);
    }
    tsl::elm::Element *createUI() override {
        // overlay 關掉再打開：接回上次的搜尋進度
        const RestoreResult rr = searchTask().restore(g_ui);
        if (rr == RestoreResult::Restored)
            setStatus("已接回上次的搜尋（" + std::to_string(searchTask().engine().count()) + " 筆），可以接著搜尋");
        else if (rr == RestoreResult::RestoredStale)
            setStatus("已接回上次的搜尋，但遊戲重開過，位址可能變了，建議「重新開始」", ui::Tone::Warn);

        auto frame = new tsl::elm::OverlayFrame("進階搜尋", "記憶體數值搜尋");
        auto list = new tsl::elm::List();
        list->addItem(new ui::StatusBar([this](std::string &t, ui::Tone &tone) {
            if (searchTask().running()) { t = jobProgress(); tone = ui::Tone::Warn; return; }
            t = statusText_;
            tone = statusTone_;
        }));

        list->addItem(new tsl::elm::CategoryHeader("條件"));
        mode_ = item("搜尋模式", [this]() {
            if (locked()) return;
            g_ui.mode = (SearchMode)(((int)g_ui.mode + 1) % 5);
            if (g_ui.mode == SearchMode::Unknown && !isFloatType(g_ui.type)) g_ui.type = ValueType::F32;   // 血條多半是小數
            g_ui.cond = Cond::Equal;
        }, list);
        type_ = item("資料型別", [this]() {
            if (locked() || autoType()) return;
            g_ui.type = (ValueType)(((int)g_ui.type + 1) % 6);
        }, list);
        cond_ = item("比較方式", [this]() {
            const auto conds = allowedConds();
            if (conds.size() <= 1) return;
            size_t i = 0;
            while (i < conds.size() && conds[i] != g_ui.cond) ++i;
            g_ui.cond = conds[(i + 1) % conds.size()];
        }, list);
        value_ = valueItem("數值", g_ui.value, sizeof(g_ui.value), list);
        value2_ = valueItem("第二個數值", g_ui.value2, sizeof(g_ui.value2), list);
        value3_ = valueItem("第三個數值", g_ui.value3, sizeof(g_ui.value3), list);
        scope_ = item("範圍", [this]() {
            if (locked()) return;
            g_ui.scope = (SearchScope)(((int)g_ui.scope + 1) % 3);
        }, list);

        list->addItem(new tsl::elm::CategoryHeader("動作"));
        action_ = item("", [this]() { onAction(); }, list);
        results_ = item("查看結果", []() {
            auto &e = searchTask().engine();
            if (e.started() && !e.inSnapshot() && !searchTask().running()) tsl::changeTo<GuiResults>();
        }, list);
        track_ = item("自動追蹤", [this]() {
            auto &e = searchTask().engine();
            if (searchTask().running()) return;
            if (!e.started() || e.inSnapshot()) { setStatus("請先搜尋一次目前的數值，再開始自動追蹤", ui::Tone::Warn); return; }
            startTracking();
        }, list);
        ptr_ = item("指標搜尋結果", []() {
            if (searchTask().pointerCount() && !searchTask().running()) tsl::changeTo<GuiPtrResults>();
        }, list);
        reset_ = item("重新開始", [this]() {
            searchTask().reset();
            g_ui.cond = Cond::Equal;
            setStatus("已清除，可以重新選模式");
        }, list);

        refreshLabels();
        frame->setContent(new ui::SplitView(list, new ui::HelpBox([this]() { return helpText(); }), 200));
        return frame;
    }

    void update() override {
        auto &task = searchTask();
        if (task.takeFinished()) {
            const SearchResult r = task.lastResult();
            if (task.lastJob() == JobKind::Scan) {
                if (r == SearchResult::Ok) {
                    task.persist(g_ui);   // 存檔，退出再進來也能接著搜
                    // 自動追蹤模式：第一次搜完直接開始追蹤，縮成小浮層
                    if (g_ui.mode == SearchMode::Track && !task.engine().inSnapshot() && task.engine().count() > 0 &&
                        task.engine().count() <= SearchTask::kTrackMax) {
                        startTracking();
                        return;
                    }
                    auto &e = task.engine();
                    if (e.inSnapshot())
                        setStatus("還有 " + std::to_string(e.count()) + " 個可能位置（" + task.summary() + "）。在遊戲裡讓它變化，再選「變大了／變小了」接著篩", ui::Tone::Ok);
                    else
                        setStatus("找到 " + std::to_string(e.count()) + " 筆（" + task.summary() + "）" +
                                  (e.count() > 0 && e.count() <= 10 ? "，可以查看結果並按 Y 試改" : ""));
                } else {
                    setStatus(std::string(searchResultText(r)) + "（" + task.summary() + "）", ui::Tone::Error);
                }
            } else {
                setStatus(r == SearchResult::Ok ? task.summary() : std::string(searchResultText(r)),
                          r == SearchResult::Ok ? ui::Tone::Ok : ui::Tone::Error);
            }
        }
        if (++tick_ % 15 == 0) refreshLabels();   // 數字有變時更新（不用每幀）
    }

private:
    template <typename F>
    tsl::elm::ListItem *item(const std::string &text, F fn, tsl::elm::List *list) {
        auto *it = new tsl::elm::ListItem(text, "");
        onA(it, [this, fn]() { fn(); refreshLabels(); });
        list->addItem(it);
        return it;
    }

    tsl::elm::ListItem *valueItem(const std::string &text, char *dst, size_t cap, tsl::elm::List *list) {
        auto *it = new tsl::elm::ListItem(text, "");
        onA(it, [this, it, dst, cap]() {
            if (!valueEnabled(it)) return;
            const bool f = autoType() || isFloatType(g_ui.type);
            tsl::changeTo<GuiValueEdit>(text_of(it), std::string(dst), f, [this, dst, cap](const std::string &s) {
                std::snprintf(dst, cap, "%s", s.c_str());
                refreshLabels();
            });
        });
        list->addItem(it);
        return it;
    }

    std::string text_of(tsl::elm::ListItem *it) const {
        return it == value2_ ? "第二個數值" : it == value3_ ? "第三個數值" : "搜尋數值";
    }

    // 智慧、自動追蹤都會自動試各種存法，不用選型別
    static bool autoType() { return g_ui.mode == SearchMode::Smart || g_ui.mode == SearchMode::Track; }

    bool locked() const { return searchTask().engine().started() || searchTask().running(); }
    bool started() const { return searchTask().engine().started(); }

    void startTracking() {
        std::string why;
        if (!searchTask().startTrack(&why)) { setStatus("無法開始追蹤：" + why, ui::Tone::Error); return; }
        setStatus("追蹤中：回遊戲讓數值變動，左上角浮層會顯示進度");
        tsl::changeTo<GuiTrack>();
    }

    std::vector<Cond> allowedConds() const {
        if (started()) return {Cond::Equal, Cond::Greater, Cond::Less, Cond::Increased, Cond::Decreased, Cond::Changed, Cond::Unchanged};
        switch (g_ui.mode) {
            case SearchMode::Normal:  return {Cond::Equal, Cond::Greater, Cond::Less};
            case SearchMode::Unknown: return {};
            default:                  return {Cond::Equal};
        }
    }

    bool valueEnabled(tsl::elm::ListItem *it) const {
        if (it == value_) return started() ? condNeedsValue(g_ui.cond) : (g_ui.mode != SearchMode::Unknown);
        return !started() && g_ui.mode == SearchMode::Group;   // 第二、第三個數值只有群組第一次用
    }

    void onAction() {
        auto &task = searchTask();
        if (task.running()) { task.cancel(); return; }
        ScanSpec spec;
        spec.mode = g_ui.mode;
        spec.type = g_ui.type;
        spec.cond = g_ui.cond;
        const bool first = !started();
        if ((first && g_ui.mode != SearchMode::Unknown) || (!first && condNeedsValue(g_ui.cond))) {
            if (!parseDouble(g_ui.value, spec.value)) { setStatus("數值格式不對", ui::Tone::Error); return; }
        }
        if (first && g_ui.mode == SearchMode::Group) {
            spec.extraCount = 0;
            for (const char *v : {g_ui.value2, g_ui.value3}) {
                double d;
                if (v[0] && parseDouble(v, d)) spec.extra[spec.extraCount++] = d;
            }
            if (spec.extraCount == 0) { setStatus("群組搜尋至少要輸入第二個數值", ui::Tone::Error); return; }
        }
        std::string why;
        if (!task.startScan(first, spec, g_ui.scope, &why)) setStatus("無法開始：" + why, ui::Tone::Error);
    }

    void refreshLabels() {
        auto &task = searchTask();
        auto &e = task.engine();
        const bool st = started();
        mode_->setValue(modeName(g_ui.mode), locked());
        type_->setValue(autoType() ? "自動（不用選）" : valueTypeName(g_ui.type),
                        locked() || autoType());
        const auto conds = allowedConds();
        if (!conds.empty() && std::find(conds.begin(), conds.end(), g_ui.cond) == conds.end()) g_ui.cond = conds[0];
        cond_->setValue(conds.empty() ? "第一次不用" : condName(g_ui.cond), conds.size() <= 1);
        value_->setValue(valueEnabled(value_) ? std::string(g_ui.value) : "（不用）", !valueEnabled(value_));
        value2_->setValue(valueEnabled(value2_) ? (g_ui.value2[0] ? std::string(g_ui.value2) : "按 A 輸入") : "（群組才用）", !valueEnabled(value2_));
        value3_->setValue(valueEnabled(value3_) ? (g_ui.value3[0] ? std::string(g_ui.value3) : "可不填") : "（群組才用）", !valueEnabled(value3_));
        static const char *scopeName[] = {"遊戲資料（建議）", "＋主程式", "全部記憶體"};
        scope_->setValue(scopeName[(int)g_ui.scope % 3], locked());
        action_->setText(task.running() ? "取消" : !st ? (g_ui.mode == SearchMode::Unknown ? "記下目前記憶體" :
                                                          g_ui.mode == SearchMode::Track ? "開始追蹤" : "開始搜尋") : "接著搜尋");
        track_->setValue(st && !e.inSnapshot() && e.count() <= SearchTask::kTrackMax ? "從目前結果開始" : "—",
                         !(st && !e.inSnapshot() && e.count() <= SearchTask::kTrackMax));
        if (!st) results_->setValue("—", true);
        else if (e.inSnapshot()) results_->setValue("還太多", true);
        else results_->setValue(std::to_string(e.count()) + " 筆");
        const size_t pc = task.pointerCount();
        ptr_->setValue(pc ? std::to_string(pc) + " 條" : "—", pc == 0);
        if (statusText_.empty())
            setStatus(st ? "在遊戲裡讓數值變化後，再接著搜尋" : "選好模式，輸入遊戲裡看到的數字，按「開始搜尋」");
    }

    void setStatus(const std::string &t, ui::Tone tone = ui::Tone::Ok) { statusText_ = t; statusTone_ = tone; }

    // 說明框內容：依游標所在的選項，說明用途和目前選的值代表什麼
    std::string helpText() {
        auto *f = getFocusedElement();
        const bool st = started();
        if (f == mode_) {
            static const char *desc[] = {
                "一般：自己指定資料型別搜尋。",
                "智慧（推薦）：不用選型別，同時試整數、float、double、×10、×100 等各種存法，結果會標出是哪一種。",
                "群組：輸入 2～3 個畫面上看得到、而且相關的數字（例如血量 120、最大血量 150），只找彼此靠在一起的位置，常常一次就找到。",
                "未知數值：給血條、體力條這類沒有數字的東西。先記下整份記憶體，之後選「變大了／變小了／沒變」慢慢縮小範圍。",
                "自動追蹤：輸入目前的數值後開始，畫面縮成左上角的小浮層，你回遊戲一直讓數值變動（買賣、撿錢），程式會自動縮小範圍，剩 1 筆時浮層變綠色閃爍。每次變動之間最好隔幾秒。",
            };
            return std::string("搜尋模式：按 A 切換，第一次搜尋後就不能改。\n目前：") + desc[(int)g_ui.mode];
        }
        if (f == type_) {
            if (autoType()) return "智慧模式會自動試各種存法，不用選型別。";
            static const char *desc[] = {
                "整數 1 byte（0～255）：等級、道具數量這類小數字。",
                "整數 2 bytes（0～65535）：中等大小的數字。",
                "整數 4 bytes：最常用，血量、金錢、經驗值大多是這種。",
                "整數 8 bytes：非常大的數字，少見。",
                "小數 float：有小數點的值，例如移動速度、計時器、血條比例。",
                "小數 double：精度更高的小數，少見。",
            };
            return std::string("資料型別：按 A 切換。\n目前：") + desc[(int)g_ui.type];
        }
        if (f == cond_) {
            if (!st && g_ui.mode == SearchMode::Unknown) return "未知數值的第一次只是把記憶體記下來，不用比較。";
            static const char *desc[] = {
                "等於：找跟輸入數值一樣的位址。",
                "大於：找比輸入數值大的位址。",
                "小於：找比輸入數值小的位址。",
                "變大了：跟上次比變大了（例如撿到錢之後）。不用輸入數值。",
                "變小了：跟上次比變小了（例如被打扣血之後）。不用輸入數值。",
                "有變：跟上次比有任何變化。",
                "沒變：跟上次比完全沒變，用來排除會亂跳的位址。",
            };
            return std::string("比較方式：按 A 切換。\n目前：") + desc[(int)g_ui.cond] +
                   (st ? "" : g_ui.mode == SearchMode::Normal ? "\n搜過一次後才有「變大了」這些。" : "\n這個模式第一次只能用「等於」。");
        }
        if (f == value_) return valueEnabled(value_) ? "數值：輸入遊戲畫面上看到的數字。按 A 開啟數字鍵盤。" : "數值：目前不需要輸入。";
        if (f == value2_ || f == value3_)
            return "群組搜尋用：再輸入 1～2 個跟第一個數值相關、畫面上看得到的數字（例如最大血量、魔力）。程式只找這幾個數字靠在一起的位置。";
        if (f == scope_) {
            static const char *desc[] = {
                "遊戲資料（Heap＋Alias）：血量、金錢幾乎都在這裡，大部分情況用這個。",
                "再加上主程式：少數遊戲把數值放在主程式裡，遊戲資料找不到時再試。",
                "全部可讀寫的記憶體：最完整但最慢，前兩個都找不到時才用。",
            };
            return std::string("範圍：按 A 切換，第一次搜尋後就不能改。\n目前：") + desc[(int)g_ui.scope % 3];
        }
        if (f == action_) {
            if (searchTask().running()) return "取消目前的工作，上一次的結果會保留。";
            if (!st && g_ui.mode == SearchMode::Track) return "開始追蹤：先用智慧搜尋找出等於這個數值的位址，接著自動縮成小浮層開始追蹤。搜尋那一下遊戲會暫停，追蹤時不會。";
            if (!st && g_ui.mode == SearchMode::Unknown) return "記下目前記憶體：存一份到 SD 卡（可能要幾百 MB，會先確認空間）。之後在遊戲裡讓血條變化，再選「變大了／變小了」接著搜尋。";
            return st ? "接著搜尋：在遊戲裡讓數值變化後按這裡，從上次的結果裡再篩一次。" : "開始搜尋：搜尋時遊戲會暫停，搜完自動繼續。結果存在 SD 卡，退出再進來也能接著搜。";
        }
        if (f == results_) return "查看結果：列出找到的位址（最多 40 筆）。按 Y 可以「試改」確認是哪一個，按 A 鎖定或做指標搜尋。";
        if (f == track_) return "自動追蹤：從目前的搜尋結果開始邊玩邊篩，不用每次輸入新數字。結果要在 20 萬筆以內。追蹤中按住 − 再按十字鍵可以移動浮層，按 Tesla 組合鍵打開完整畫面。";
        if (f == ptr_) return "指標搜尋的結果：從主程式到數值的路徑，產生的碼重開遊戲也能用。在搜尋結果上按 A →「指標搜尋」產生。";
        if (f == reset_) return "重新開始：清掉目前的結果，換模式、數值或型別時用。";
        return "建議：先用「智慧」模式輸入畫面上的數字；有兩三個相關數字時用「群組」最快；沒有數字的血條用「未知數值」。";
    }

    tsl::elm::ListItem *mode_ = nullptr, *type_ = nullptr, *cond_ = nullptr, *value_ = nullptr, *value2_ = nullptr,
                       *value3_ = nullptr, *scope_ = nullptr, *action_ = nullptr, *results_ = nullptr, *ptr_ = nullptr,
                       *track_ = nullptr,
                       *reset_ = nullptr;
    std::string statusText_;
    ui::Tone statusTone_ = ui::Tone::Ok;
    u32 tick_ = 0;
};

// ═══════════════ 一鍵生成（沒有數字）：血條、氣條 ═══════════════
// 用「未知數值」：先記下整份記憶體，之後只要回答「變少了／變多了／沒變」。
// 先用小數 float 找（血條最常見），找不到再改用整數重來。
class GuiQuickBar : public tsl::Gui {
public:
    bool handleInput(u64 down, u64, const HidTouchState &, HidAnalogStickState, HidAnalogStickState) override {
        return cancelOnB(down);
    }
    explicit GuiQuickBar(std::string label) : label_(std::move(label)) {}

    tsl::elm::Element *createUI() override {
        auto frame = new tsl::elm::OverlayFrame("一鍵生成：" + label_, "沒有數字的血條、氣條");
        auto list = new tsl::elm::List();
        list->addItem(new ui::StatusBar([this](std::string &t, ui::Tone &tone) {
            if (st_ == St::Scanning && searchTask().running()) { t = jobProgress(); tone = ui::Tone::Warn; return; }
            if (st_ == St::Generating && searchTask().running()) { t = maker_.msg() + " " + jobProgress(); tone = ui::Tone::Warn; return; }
            if (st_ == St::Generating || st_ == St::Done) { t = maker_.msg(); tone = maker_.tone(); return; }
            t = msg_;
            tone = tone_;
        }));
        action_ = item(list, [this]() { onAction(); });
        list->addItem(new tsl::elm::CategoryHeader("回遊戲後，「" + label_ + "」…"));
        dec_ = item(list, [this]() { answer(Cond::Decreased); });
        inc_ = item(list, [this]() { answer(Cond::Increased); });
        same_ = item(list, [this]() { answer(Cond::Unchanged); });
        list->addItem(new tsl::elm::CategoryHeader("其他"));
        results_ = item(list, [this]() {
            auto &e = searchTask().engine();
            if (st_ == St::Ask && !e.inSnapshot() && e.count() > 0 && e.count() <= 40) tsl::changeTo<GuiResults>();
        });
        restart_ = item(list, [this]() {
            if (searchTask().running() || maker_.busy()) return;
            searchTask().reset();
            maker_.clear();
            st_ = St::First;
            set(firstHint(), ui::Tone::Ok);
        });
        if (searchTask().running()) set("背景還有工作在跑（例如自動追蹤），請先到進階搜尋取消", ui::Tone::Error);
        else set(firstHint(), ui::Tone::Ok);
        refresh();
        frame->setContent(new ui::SplitView(list, new ui::HelpBox([this]() { return help(); }), 200));
        return frame;
    }

    void update() override {
        maker_.poll();
        if (st_ == St::Found && maker_.busy()) st_ = St::Generating;
        if ((st_ == St::Found || st_ == St::Generating) && maker_.done()) st_ = St::Done;
        if (st_ == St::Scanning && !searchTask().running() && searchTask().takeFinished()) onScanDone();
        if (askOnFound_) { askOnFound_ = false; maker_.askValue(label_); }
        if (++tick_ % 15 == 0) refresh();
    }

private:
    enum class St : u8 { First, Scanning, Ask, Found, Generating, Done };

    template <typename F>
    tsl::elm::ListItem *item(tsl::elm::List *list, F fn) {
        auto *it = new tsl::elm::ListItem("", "");
        onA(it, [this, fn]() { fn(); refresh(); });
        list->addItem(it);
        return it;
    }

    void set(const std::string &m, ui::Tone t) { msg_ = m; tone_ = t; }

    std::string firstHint() const {
        return std::string("先讓「") + label_ + "」保持不動，按 A 記下目前記憶體（用" +
               (type_ == ValueType::F32 ? "小數" : "整數") + "找；要幾百 MB 的 SD 空間）";
    }

    void onAction() {
        auto &task = searchTask();
        switch (st_) {
            case St::First: {
                if (task.running()) return;
                task.reset();
                ScanSpec spec;
                spec.mode = SearchMode::Unknown;
                spec.type = type_;
                std::string why;
                lastCount_ = 0;
                sameRounds_ = 0;
                if (task.startScan(true, spec, SearchScope::Data, &why)) { st_ = St::Scanning; firstScan_ = true; }
                else set("無法開始：" + why, ui::Tone::Error);
                break;
            }
            case St::Scanning: task.cancel(); break;
            case St::Found: maker_.askValue(label_); break;
            case St::Done:
                maker_.clear();
                task.reset();
                st_ = St::First;
                set(firstHint(), ui::Tone::Ok);
                break;
            default: break;
        }
    }

    void answer(Cond c) {
        if (st_ != St::Ask || searchTask().running()) return;
        ScanSpec spec;
        spec.cond = c;
        std::string why;
        lastCond_ = c;
        if (searchTask().startScan(false, spec, SearchScope::Data, &why)) { st_ = St::Scanning; firstScan_ = false; }
        else set("無法開始：" + why, ui::Tone::Error);
    }

    void onScanDone() {
        auto &e = searchTask().engine();
        const SearchResult r = searchTask().lastResult();
        if (r == SearchResult::Cancelled) {
            st_ = firstScan_ ? St::First : St::Ask;
            set(firstScan_ ? firstHint() : "已取消，這次的回答不算，可以重新回答", ui::Tone::Warn);
            return;
        }
        if (r != SearchResult::Ok) {
            st_ = firstScan_ ? St::First : St::Ask;
            set(std::string(searchResultText(r)) + (r == SearchResult::NoSpace ? "：SD 卡空間不夠，請清出空間再試" : ""),
                ui::Tone::Error);
            return;
        }
        if (firstScan_) {
            st_ = St::Ask;
            set("記好了。回遊戲讓「" + label_ + "」變一下（或刻意不動），再選下面對應的答案", ui::Tone::Ok);
            return;
        }
        const u64 n = e.count();
        if (n == 0) {
            // 這種存法找不到：小數換整數重來；整數也沒有就建議進階搜尋
            searchTask().reset();
            st_ = St::First;
            if (type_ == ValueType::F32) {
                type_ = ValueType::U32;
                set("用小數找不到，改用整數重來：" + firstHint(), ui::Tone::Warn);
            } else {
                type_ = ValueType::F32;
                set("小數、整數都找不到（可能回答錯了，或遊戲存法特殊），可以重來一次或用進階搜尋", ui::Tone::Error);
            }
            return;
        }
        if (e.inSnapshot()) {
            st_ = St::Ask;
            set("還有很多可能位置，繼續：回遊戲讓它變一下或刻意不動，再選答案", ui::Tone::Ok);
            return;
        }
        // 一次篩不掉（「沒變」本來就篩得少，不算）：同一個值存了好幾份
        if (lastCond_ != Cond::Unchanged) sameRounds_ = (n == lastCount_) ? sameRounds_ + 1 : 0;
        lastCount_ = n;
        if (n == 1 || (n <= 4 && sameRounds_ >= 2)) {
            st_ = St::Found;
            set("找到了！輸入要鎖定的數值就會產生金手指（建議用補滿時的數值）", ui::Tone::Ok);
            searchTask().persist(g_ui);
            askOnFound_ = true;
            return;
        }
        st_ = St::Ask;
        set("還有 " + std::to_string(n) + " 筆，繼續回答" + (n <= 40 ? "；也可以「查看結果」按 Y 試改確認" : ""), ui::Tone::Ok);
    }

    void refresh() {
        auto &e = searchTask().engine();
        const char *a = "";
        switch (st_) {
            case St::First:      a = "記下目前記憶體"; break;
            case St::Scanning:   a = "取消"; break;
            case St::Ask:        a = "（回答下面的問題）"; break;
            case St::Found:      a = "產生金手指"; break;
            case St::Generating: a = "產生中…"; break;
            case St::Done:       a = "再找一次"; break;
        }
        action_->setText(a);
        const bool ask = st_ == St::Ask;
        const bool hp = label_ == "血量";
        dec_->setText(hp ? "變少了（被打）" : "變少了（用掉）");
        inc_->setText(hp ? "變多了（補血）" : "變多了（集氣、撿到）");
        same_->setText("沒變（刻意不動）");
        dec_->setValue("", !ask);
        inc_->setValue("", !ask);
        same_->setValue("", !ask);
        const bool canView = ask && !e.inSnapshot() && e.count() > 0 && e.count() <= 40;
        results_->setText("查看結果（按 Y 試改）");
        results_->setValue(canView ? std::to_string(e.count()) + " 筆" : "—", !canView);
        restart_->setText("重新開始");
        restart_->setValue("", searchTask().running() || maker_.busy());
    }

    std::string help() {
        auto *f = getFocusedElement();
        if (f == same_) return "沒變：一段時間都沒讓它變（不被打、不用招），用來排除一直在變的位址。多按幾次很有用，每次隔幾秒。";
        if (f == dec_ || f == inc_) return "照實回答剛剛的變化。答錯會把正確的位址篩掉，不確定就按「重新開始」。";
        if (f == results_) return "剩 40 筆以內可以列出來，按 Y 暫時改成 999，回遊戲看血條有沒有變，確認是哪一個。";
        if (f == restart_) return "重新開始：清掉這次的記錄，從記下記憶體重來。";
        return "步驟：\n1. 保持不動，記下目前記憶體\n2. 回遊戲：被打一下 → 選「變少了」；一陣子不動 → 選「沒變」\n3. 重複幾次，剩 1 筆就自動跳出輸入鎖定數值\n\n"
               "格鬥遊戲建議在訓練模式做（關掉自動回血）。先用小數找，找不到會自動改用整數。\n"
               "產生的碼加入後保持關閉，到首頁開啟。鎖血只適合單機或訓練模式。";
    }

    std::string label_, msg_;
    ui::Tone tone_ = ui::Tone::Ok;
    St st_ = St::First;
    ValueType type_ = ValueType::F32;
    Cond lastCond_ = Cond::Decreased;
    bool firstScan_ = true, askOnFound_ = false;
    u64 lastCount_ = 0;
    int sameRounds_ = 0;
    u32 tick_ = 0;
    CheatMaker maker_{"[一鍵]"};
    tsl::elm::ListItem *action_ = nullptr, *dec_ = nullptr, *inc_ = nullptr, *same_ = nullptr, *results_ = nullptr,
                       *restart_ = nullptr;
};

// ═══════════════ 一鍵生成：選項目 → 先查碼庫 → 引導搜尋 → 產生大氣層金手指 ═══════════════
// 引導搜尋：只要輸入畫面上的數字，模式、型別、範圍全部自動（智慧搜尋，找不到再自動擴大範圍）。
// 剩 1 筆（或剩幾筆一直篩不掉、數值都一樣）就算找到，接著輸入要鎖定的數值，用 CheatMaker 產生。
class GuiQuick : public tsl::Gui {
public:
    bool handleInput(u64 down, u64, const HidTouchState &, HidAnalogStickState, HidAnalogStickState) override {
        return cancelOnB(down);
    }
    explicit GuiQuick(std::string label) : label_(std::move(label)) {}

    tsl::elm::Element *createUI() override {
        auto frame = new tsl::elm::OverlayFrame("一鍵生成：" + label_, "只要輸入畫面上的數字");
        auto list = new tsl::elm::List();
        list->addItem(new ui::StatusBar([this](std::string &t, ui::Tone &tone) {
            if (st_ == St::Scanning && searchTask().running()) { t = jobProgress(); tone = ui::Tone::Warn; return; }
            if (st_ == St::Generating && searchTask().running()) { t = maker_.msg() + " " + jobProgress(); tone = ui::Tone::Warn; return; }
            if (st_ == St::Generating || st_ == St::Done) { t = maker_.msg(); tone = maker_.tone(); return; }
            t = msg_;
            tone = tone_;
        }));
        action_ = new tsl::elm::ListItem("");
        onA(action_, [this]() { onAction(); });
        list->addItem(action_);
        track_ = new tsl::elm::ListItem("看不到數字（血條）／數字一直變");
        onA(track_, [this]() { onTrack(); });
        list->addItem(track_);
        restart_ = new tsl::elm::ListItem("重新開始");
        onA(restart_, [this]() {
            if (searchTask().running() || maker_.busy()) return;
            st_ = St::AskFirst;
            set("畫面上的「" + label_ + "」現在是多少？按 A 輸入", ui::Tone::Ok);
            refresh();
        });
        list->addItem(restart_);

        if (searchTask().running()) set("背景還有工作在跑（例如自動追蹤），請先到進階搜尋取消", ui::Tone::Error);
        else set("畫面上的「" + label_ + "」現在是多少？按 A 輸入", ui::Tone::Ok);
        refresh();
        frame->setContent(new ui::SplitView(list, new ui::HelpBox([this]() { return help(); }), 200));
        return frame;
    }

    void update() override {
        maker_.poll();
        if (st_ == St::Found && maker_.busy()) st_ = St::Generating;
        if ((st_ == St::Found || st_ == St::Generating) && maker_.done()) st_ = St::Done;
        if (st_ == St::Scanning && !searchTask().running() && searchTask().takeFinished()) onScanDone();
        if (askOnFound_) { askOnFound_ = false; maker_.askValue(label_); }
        if (++tick_ % 15 == 0) refresh();
    }

private:
    enum class St : u8 { AskFirst, Scanning, AskNext, AskWide, Found, Generating, Done };

    void set(const std::string &m, ui::Tone t) { msg_ = m; tone_ = t; }

    void onAction() {
        switch (st_) {
            case St::AskWide:
                startFirst(value_, SearchScope::All);
                set("搜全部記憶體中…", ui::Tone::Warn);
                break;
            case St::AskFirst:
            case St::AskNext:
                if (searchTask().running()) return;
                tsl::changeTo<GuiValueEdit>("「" + label_ + "」現在是多少？", "", true, [this](const std::string &text) {
                    double d;
                    if (!parseDouble(text, d)) { set("數值格式不對，請再輸入一次", ui::Tone::Error); return; }
                    if (st_ == St::AskFirst) startFirst(d, SearchScope::Data); else startNext(d);
                });
                break;
            case St::Scanning: searchTask().cancel(); break;
            case St::Found: maker_.askValue(label_); break;
            case St::Done:
                maker_.clear();
                st_ = St::AskFirst;
                set("畫面上的「" + label_ + "」現在是多少？按 A 輸入", ui::Tone::Ok);
                break;
            default: break;
        }
        refresh();
    }

    void startFirst(double v, SearchScope scope) {
        searchTask().reset();
        ScanSpec spec;
        spec.mode = SearchMode::Smart;   // 自動試整數、×10、×100、float、double…
        spec.cond = Cond::Equal;
        spec.value = v;
        value_ = v;
        scope_ = scope;
        first_ = true;
        prev_ = 0;
        std::string why;
        if (searchTask().startScan(true, spec, scope, &why)) st_ = St::Scanning;
        else set("無法開始：" + why, ui::Tone::Error);
    }

    void startNext(double v) {
        ScanSpec spec;
        spec.cond = Cond::Equal;
        spec.value = v;
        value_ = v;
        first_ = false;
        std::string why;
        if (searchTask().startScan(false, spec, scope_, &why)) st_ = St::Scanning;
        else set("無法開始：" + why, ui::Tone::Error);
    }

    void onScanDone() {
        const SearchResult r = searchTask().lastResult();
        if (r == SearchResult::Cancelled) {
            st_ = first_ ? St::AskFirst : St::AskNext;
            set("已取消，按 A 重新輸入", ui::Tone::Warn);
            return;
        }
        if (r != SearchResult::Ok) {
            st_ = St::AskFirst;
            set(r == SearchResult::TooMany ? "符合的位置太多（數字太常見），先讓「" + label_ + "」變成比較特別的數字再輸入"
                                           : std::string(searchResultText(r)) + "，請重新輸入", ui::Tone::Error);
            return;
        }
        const u64 n = searchTask().engine().count();
        if (n == 0) {
            if (first_ && scope_ == SearchScope::Data) {
                // 遊戲資料區找不到：問要不要搜全部記憶體（比較久）
                st_ = St::AskWide;
                set("遊戲資料區找不到這個數字。要搜全部記憶體嗎？（比較久，遊戲會暫停）按 A 搜，或「重新開始」換數字", ui::Tone::Warn);
                return;
            }
            st_ = St::AskFirst;
            set(first_ ? "找不到這個數字。可能不是直接存的，試試血條模式"
                       : "沒有符合的了（可能輸入錯，或遊戲把數值藏起來），請重新開始", ui::Tone::Error);
            return;
        }
        // 剩 1 筆；或剩幾筆、這次一筆都沒篩掉（同一個數值存了好幾份）→ 用第一筆
        if (n == 1 || (!first_ && n == prev_ && n <= 4)) {
            st_ = St::Found;
            set("找到了！輸入要鎖定的數值就會產生金手指", ui::Tone::Ok);
            searchTask().persist(g_ui);
            askOnFound_ = true;
            return;
        }
        prev_ = n;
        st_ = St::AskNext;
        set("還有 " + std::to_string(n) + " 筆。讓「" + label_ + "」變一下，再按 A 輸入新的數字", ui::Tone::Ok);
    }

    void onTrack() {
        if (searchTask().running() || maker_.busy()) return;
        auto &e = searchTask().engine();
        if (st_ == St::AskNext && e.started() && !e.inSnapshot() && e.count() <= SearchTask::kTrackMax) {
            // 有數字但一直變（或懶得一直輸入）：從目前結果開始自動追蹤
            std::string why;
            if (!searchTask().startTrack(&why)) { set("無法開始追蹤：" + why, ui::Tone::Error); return; }
            tsl::changeTo<GuiTrack>();
            return;
        }
        // 畫面上沒有數字（血條、氣條）：改成只回答「變少了／變多了／沒變」
        tsl::changeTo<GuiQuickBar>(label_);
    }

    void refresh() {
        const char *a = "";
        switch (st_) {
            case St::AskFirst:   a = "輸入畫面上的數字"; break;
            case St::Scanning:   a = "取消"; break;
            case St::AskNext:    a = "輸入新的數字"; break;
            case St::AskWide:    a = "搜全部記憶體"; break;
            case St::Found:      a = "產生金手指"; break;
            case St::Generating: a = "產生中…"; break;
            case St::Done:       a = "再找一次"; break;
        }
        action_->setText(a);
        const bool canTrack = st_ == St::AskNext && searchTask().engine().count() <= SearchTask::kTrackMax;
        track_->setValue(st_ == St::AskNext ? (canTrack ? "改用自動追蹤" : "—") : st_ == St::AskFirst ? "血條模式" : "—",
                         !(st_ == St::AskFirst || canTrack));
        restart_->setValue("", searchTask().running() || maker_.busy());
    }

    std::string help() {
        auto *f = getFocusedElement();
        if (f == track_)
            return st_ == St::AskNext ? "改用自動追蹤：從目前剩下的結果開始，你回遊戲讓數值一直變，程式自動縮小範圍，找到後在完整畫面按 Y 產生。"
                                      : "畫面上沒有數字（例如格鬥遊戲的血條、氣條）：改成血條模式，只要回答「變少了／變多了／沒變」。";
        if (f == restart_) return "重新開始：從輸入第一個數字重來。";
        return "步驟：\n1. 輸入畫面上的「" + label_ + "」數字\n2. 回遊戲讓它變一下（買賣、被打、撿東西）\n3. 輸入新的數字，通常 2～3 次就找到\n"
               "4. 輸入要鎖定的數值，自動產生大氣層金手指（加入後保持關閉，到首頁開啟）\n\n"
               "位址在主程式就產生固定位址碼；在遊戲資料區會自動找指標路徑，重開遊戲後再做一次會自動驗證。\n搜尋時遊戲會暫停一下。";
    }

    std::string label_, msg_;
    ui::Tone tone_ = ui::Tone::Ok;
    St st_ = St::AskFirst;
    double value_ = 0;
    SearchScope scope_ = SearchScope::Data;
    bool first_ = true, askOnFound_ = false;
    u64 prev_ = 0;
    u32 tick_ = 0;
    CheatMaker maker_{"[一鍵]"};
    tsl::elm::ListItem *action_ = nullptr, *track_ = nullptr, *restart_ = nullptr;
};

// 先查碼庫：已經有名稱相關的碼，就不用自己找
struct LibMatch {
    std::string name;
    bool loaded = false;
    u32 id = 0;
    int group = -1;   // 還沒載入的組合（dbGroups 的索引）
};

// 碼庫名稱索引：db/{TID}/{BID}.names.tsv
//   第一行「#1<TAB>簽名」，簽名＝每個組合的檔名和大小；碼庫更新過（簽名不同）就重建
//   之後每行「組合編號<TAB>中文名<TAB>原始名」
// 第一次查會讀所有組合建索引，之後只讀這個小檔。整個查詢在背景執行緒做，畫面不會停住。
static std::string cleanField(const std::string &s) {
    std::string r = s;
    for (char &c : r) if (c == '\t' || c == '\n' || c == '\r') c = ' ';
    return r;
}

static std::string groupSignature(const std::vector<DbGroup> &groups, const std::string &dir) {
    std::string sig;
    for (const auto &g : groups) {
        long size = -1;
        if (FILE *f = std::fopen((dir + g.file).c_str(), "rb")) { std::fseek(f, 0, SEEK_END); size = std::ftell(f); std::fclose(f); }
        sig += g.file + ":" + std::to_string(size) + ",";
    }
    return sig;
}

struct LibIndexLine { int group; std::string zh, raw; };

static std::vector<LibIndexLine> loadLibraryIndex(const std::vector<DbGroup> &groups, const std::string &dir,
                                                  const std::string &bid, Translator &tr) {
    std::vector<LibIndexLine> lines;
    const std::string path = dir + bid + ".names.tsv";
    const std::string sig = groupSignature(groups, dir);
    if (FILE *f = std::fopen(path.c_str(), "r")) {
        char buf[1024];
        bool ok = std::fgets(buf, sizeof(buf), f) && std::string(buf) == "#1\t" + sig + "\n";
        while (ok && std::fgets(buf, sizeof(buf), f)) {
            std::string l = buf;
            if (!l.empty() && l.back() == '\n') l.pop_back();
            const size_t t1 = l.find('\t'), t2 = t1 == std::string::npos ? t1 : l.find('\t', t1 + 1);
            if (t2 == std::string::npos) continue;
            lines.push_back({std::atoi(l.substr(0, t1).c_str()), l.substr(t1 + 1, t2 - t1 - 1), l.substr(t2 + 1)});
        }
        std::fclose(f);
        if (ok) return lines;
        lines.clear();
    }
    // 沒有索引或碼庫更新過：重建
    FILE *out = std::fopen(path.c_str(), "w");
    if (out) std::fprintf(out, "#1\t%s\n", sig.c_str());
    for (size_t g = 0; g < groups.size(); ++g) {
        CheatFile file = parseCheatFile(dir + groups[g].file);
        tr.apply(file);
        for (const auto &c : file.cheats) {
            if (c.isMaster) continue;
            LibIndexLine l{(int)g, cleanField(c.zhName), cleanField(c.name)};
            if (out) std::fprintf(out, "%d\t%s\t%s\n", l.group, l.zh.c_str(), l.raw.c_str());
            lines.push_back(std::move(l));
        }
    }
    if (out) std::fclose(out);
    return lines;
}

// 背景查詢的工作內容（畫面那邊先把目前載入的碼比對好，背景只處理碼庫檔案）
struct LibQuery {
    std::string label, tid, bid, loadedGroup;
    std::vector<DbGroup> groups;
    std::vector<LibMatch> out;
    std::atomic<bool> done{false};
};
static LibQuery g_libQuery;
static Thread g_libThread;
static bool g_libThreadValid = false;

static void libWorker(void *) {
    auto &q = g_libQuery;
    const auto &kw = keywordsFor(q.label);
    const std::string dir = std::string(kDbDir) + "/" + q.tid + "/";
    const auto lines = loadLibraryIndex(q.groups, dir, q.bid, session().translator());
    for (const auto &l : lines) {
        if (q.out.size() >= 30) break;
        if (l.group < 0 || (size_t)l.group >= q.groups.size() || q.groups[l.group].file == q.loadedGroup) continue;
        if (!(matchKeywords(l.zh, kw) || matchKeywords(l.raw, kw))) continue;
        const std::string n = l.zh.empty() ? l.raw : l.zh;
        bool seen = false;
        for (const auto &m : q.out) if (m.name == n) { seen = true; break; }
        if (!seen) q.out.push_back({n, false, 0, l.group});
    }
    q.done = true;
}

static void joinLibThread() {
    if (g_libThreadValid) { threadWaitForExit(&g_libThread); threadClose(&g_libThread); g_libThreadValid = false; }
}

class GuiQuickLib : public tsl::Gui {
public:
    GuiQuickLib(std::string label, std::vector<LibMatch> matches) : label_(std::move(label)), matches_(std::move(matches)) {}

    tsl::elm::Element *createUI() override {
        auto frame = new tsl::elm::OverlayFrame("碼庫已經有了", "跟「" + label_ + "」有關的碼");
        auto list = new tsl::elm::List();
        msg_ = "找到 " + std::to_string(matches_.size()) + " 條，按 A 開啟；都不是就選最下面「自己找」";
        list->addItem(new ui::StatusBar([this](std::string &t, ui::Tone &tone) { t = msg_; tone = tone_; }));
        for (size_t i = 0; i < matches_.size(); ++i) {
            auto *it = new tsl::elm::ListItem(matches_[i].name, valueOf(matches_[i]));
            onA(it, [this, i, it]() { onPick(i, it); });
            list->addItem(it);
            items_.push_back(it);
        }
        list->addItem(new tsl::elm::CategoryHeader("都不是"));
        auto *own = new tsl::elm::ListItem("自己找（引導搜尋）");
        const std::string label = label_;
        onA(own, [label]() { tsl::changeTo<GuiQuick>(label); });
        list->addItem(own);
        frame->setContent(list);
        return frame;
    }

    void update() override {
        if (gen_ == session().generation()) return;
        gen_ = session().generation();
        for (size_t i = 0; i < items_.size(); ++i) items_[i]->setValue(valueOf(matches_[i]));
    }

private:
    static std::string valueOf(const LibMatch &m) {
        if (!m.loaded) return "組合 " + std::to_string(m.group + 1) + "・按 A 載入";
        for (const auto &c : session().cheats())
            if (c.id == m.id) return c.enabled ? "開啟中" : "關閉";
        return "—";
    }

    void onPick(size_t i, tsl::elm::ListItem *it) {
        LibMatch &m = matches_[i];
        if (m.loaded) {
            for (const auto &c : session().cheats())
                if (c.id == m.id) { session().toggle(c.id, !c.enabled); break; }
            return;
        }
        // 換成另一個組合：整組碼會換掉，換完重新對應這些名稱
        const auto groups = session().dbGroups();
        if (m.group < 0 || (size_t)m.group >= groups.size()) return;
        std::string out;
        const Result rc = session().loadGroup(groups[m.group], out);
        msg_ = out;
        tone_ = R_SUCCEEDED(rc) ? ui::Tone::Ok : ui::Tone::Error;
        if (R_FAILED(rc)) return;
        for (auto &x : matches_) {
            x.loaded = false;
            for (const auto &c : session().cheats())
                if (!c.isMaster && (c.zhName == x.name || c.name == x.name)) { x.loaded = true; x.id = c.id; break; }
        }
        msg_ += "，按 A 開啟想要的碼";
        gen_ = 0;
        (void)it;
    }

    std::string label_, msg_;
    ui::Tone tone_ = ui::Tone::Ok;
    std::vector<LibMatch> matches_;
    std::vector<tsl::elm::ListItem *> items_;
    u32 gen_ = 0;
};

// 查碼庫中：背景查完就換成「碼庫已經有了」或直接進引導搜尋
class GuiQuickWait : public tsl::Gui {
public:
    explicit GuiQuickWait(std::string label) : label_(std::move(label)) {}

    tsl::elm::Element *createUI() override {
        auto frame = new tsl::elm::OverlayFrame("一鍵生成：" + label_, "查碼庫中");
        auto list = new tsl::elm::List();
        list->addItem(new ui::StatusBar([this](std::string &t, ui::Tone &tone) {
            t = "查碼庫裡有沒有跟「" + label_ + "」有關的碼…（第一次會建索引，比較久）";
            tone = ui::Tone::Warn;
        }));
        frame->setContent(list);

        joinLibThread();
        auto &q = g_libQuery;
        q.label = label_;
        q.tid = session().tid();
        q.bid = session().bid();
        q.loadedGroup = session().loadedGroup();
        q.groups = session().dbGroups();
        q.out.clear();
        q.done = false;
        // 目前載入的碼已經在記憶體裡，直接在這裡比對
        const auto &kw = keywordsFor(label_);
        if (!kw.empty()) {
            for (const auto &c : session().cheats()) {
                if (c.isMaster || !(matchKeywords(c.zhName, kw) || matchKeywords(c.name, kw))) continue;
                const std::string n = c.zhName.empty() ? c.name : c.zhName;
                bool seen = false;
                for (const auto &m : q.out) if (m.name == n) { seen = true; break; }
                if (!seen && q.out.size() < 30) q.out.push_back({n, true, c.id, -1});
            }
        }
        if (kw.empty() || q.groups.empty()) q.done = true;
        else if (R_SUCCEEDED(threadCreate(&g_libThread, libWorker, nullptr, nullptr, 0x20000, 0x2C, -2)) &&
                 R_SUCCEEDED(threadStart(&g_libThread)))
            g_libThreadValid = true;
        else
            q.done = true;   // 開不了背景執行緒：只用目前載入的碼
        return frame;
    }

    void update() override {
        if (!g_libQuery.done) return;
        joinLibThread();
        const std::string label = label_;
        std::vector<LibMatch> matches = std::move(g_libQuery.out);
        g_libQuery.out.clear();
        tsl::goBack();   // 在 update() 裡返回是安全的（下一步才畫畫面）
        if (matches.empty()) tsl::changeTo<GuiQuick>(label);
        else tsl::changeTo<GuiQuickLib>(label, std::move(matches));
    }

    bool handleInput(u64 down, u64, const HidTouchState &, HidAnalogStickState, HidAnalogStickState) override {
        return true;   // 查詢中不處理按鍵（很快就會結束）
    }

private:
    std::string label_;
};

static void openQuick() {
    tsl::changeTo<GuiLabelPick>([](const std::string &label) {
        if (keywordsFor(label).empty()) tsl::changeTo<GuiQuick>(label);   // 「其他」沒有關鍵字，直接自己找
        else tsl::changeTo<GuiQuickWait>(label);
    }, "要找什麼？", "一鍵生成金手指");
}

// ═══════════════ 跨版本移植 ═══════════════
// 流程：下載其他版本的碼 → 在你的版本找新起點（投票）→ 列出結果，選要加入的
class GuiPort : public tsl::Gui {
public:
    bool handleInput(u64 down, u64, const HidTouchState &, HidAnalogStickState, HidAnalogStickState) override {
        return cancelOnB(down);
    }
    tsl::elm::Element *createUI() override {
        auto frame = new tsl::elm::OverlayFrame("跨版本移植", "用其他版本的碼");
        list_ = new tsl::elm::List();
        list_->addItem(new ui::StatusBar([this](std::string &t, ui::Tone &tone) {
            if (downloader().running()) { t = downloader().message(); tone = ui::Tone::Warn; return; }
            if (searchTask().runningJob() == JobKind::Port) { t = jobProgress(); tone = ui::Tone::Warn; return; }
            t = msg_;
            tone = tone_;
        }));
        start_ = new tsl::elm::ListItem("開始移植", "下載＋分析");
        onA(start_, [this]() { begin(); });
        list_->addItem(start_);
        all_ = new tsl::elm::ListItem("加入全部信心高的碼");
        onA(all_, [this]() { addAll(); });
        list_->addItem(all_);
        list_->addItem(new tsl::elm::CategoryHeader("結果（按 A 加入；加入後預設關閉，到首頁開啟）", true));

        msg_ = "你的版本沒有碼時，可以把其他版本的「指標碼」移植過來";
        // 之前做過就直接顯示結果
        if (!searchTask().portResults().empty()) { showResults(); msg_ = searchTask().summary(); }

        frame->setContent(new ui::SplitView(list_, new ui::HelpBox([this]() { return help(); }), 210));
        return frame;
    }

    void update() override {
        if (downloader().takeFinished()) {
            if (downloader().state() == Downloader::State::Done) {
                std::string why;
                if (!searchTask().startPort(&why)) setMsg("無法開始：" + why, ui::Tone::Error);
            } else {
                setMsg(downloader().message(), downloader().state() == Downloader::State::NotFound ? ui::Tone::Warn : ui::Tone::Error);
            }
        }
        if (searchTask().lastJob() == JobKind::Port && searchTask().takeFinished()) {
            const SearchResult r = searchTask().lastResult();
            setMsg(r == SearchResult::Ok ? searchTask().summary() : std::string(searchResultText(r)) + "：" + searchTask().summary(),
                   r == SearchResult::Ok ? ui::Tone::Ok : ui::Tone::Error);
            showResults();
        }
    }

private:
    void setMsg(const std::string &m, ui::Tone t) { msg_ = m; tone_ = t; }

    void begin() {
        if (downloader().running() || searchTask().running()) return;
        if (!downloader().startOthers(session().tid(), session().bid())) setMsg("無法開始下載", ui::Tone::Error);
    }

    void showResults() {
        auto *focused = getFocusedElement();
        for (auto *e : items_) if (e == focused) { removeFocus(); break; }
        for (auto *e : items_) list_->removeItem(e);
        items_.clear();
        const auto &res = searchTask().portResults();
        for (size_t i = 0; i < res.size(); ++i) {
            const PortResult &r = res[i];
            if (!r.portable) continue;   // 不是指標碼的不列出來
            std::string cat;
            const std::string zh = session().translator().translate(r.name, &cat);
            const std::string conf = !r.ok ? "找不到" : r.votes >= 2 ? "信心高" : "信心低";
            auto *it = new tsl::elm::ListItem(zh, conf);
            if (r.ok) onA(it, [this, i, it]() { add(i, it); });
            list_->addItem(it);
            items_.push_back(it);
        }
        if (items_.empty() && !res.empty()) {
            auto *it = new tsl::elm::ListItem("其他版本沒有可以移植的指標碼");
            list_->addItem(it);
            items_.push_back(it);
        }
    }

    void add(size_t i, tsl::elm::ListItem *it) {
        const PortResult &r = searchTask().portResults()[i];
        Cheat c = r.cheat;
        c.name = "[移植] " + r.name;
        std::string m;
        const Result rc = session().addOwnCheat(c, false, m);
        setMsg(m, R_SUCCEEDED(rc) ? ui::Tone::Ok : ui::Tone::Error);
        if (R_SUCCEEDED(rc)) it->setValue("已加入", true);
    }

    void addAll() {
        int n = 0;
        const auto &res = searchTask().portResults();
        for (size_t i = 0; i < res.size(); ++i) {
            if (!res[i].ok || res[i].votes < 2) continue;
            Cheat c = res[i].cheat;
            c.name = "[移植] " + res[i].name;
            std::string m;
            if (R_SUCCEEDED(session().addOwnCheat(c, false, m))) ++n;
        }
        setMsg(n ? "已加入 " + std::to_string(n) + " 條（關閉中），請到首頁開啟測試" : "沒有信心高的結果，請先按「開始移植」",
               n ? ui::Tone::Ok : ui::Tone::Warn);
    }

    std::string help() {
        auto *f = getFocusedElement();
        if (f == start_) return "開始移植：下載同一款遊戲其他版本的碼，在你的版本裡找出每條碼的新起點。遊戲更新後通常只有起點換位置，後面的偏移不變。搜尋時遊戲會暫停。";
        if (f == all_) return "把信心高的碼一次加入（預設關閉）。信心高 = 有兩條以上的碼都指向同樣的位移，通常是對的。";
        for (auto *e : items_)
            if (f == e) return "信心高：多條碼互相印證，通常可以直接用。信心低：只有這條碼自己的推測，要開啟後在遊戲裡確認。按 A 加入（預設關閉），到首頁開啟測試；不對就關掉。";
        return "只能移植「指標碼」（以 580F 開頭的那種）；直接寫固定位址、或改程式碼（ASM）的碼沒辦法自動移植。";
    }

    tsl::elm::List *list_ = nullptr;
    tsl::elm::ListItem *start_ = nullptr, *all_ = nullptr;
    std::vector<tsl::elm::Element *> items_;
    std::string msg_;
    ui::Tone tone_ = ui::Tone::Ok;
};

// ═══════════════ 線上碼庫：下載、選組合 ═══════════════
class GuiOnline : public tsl::Gui {
public:
    tsl::elm::Element *createUI() override {
        auto &s = session();
        auto frame = new tsl::elm::OverlayFrame("線上碼庫", "BID " + s.bid());
        list_ = new tsl::elm::List();

        list_->addItem(new ui::StatusBar([this](std::string &t, ui::Tone &tone) {
            if (downloader().running()) { t = downloader().message(); tone = ui::Tone::Warn; }
            else { t = msg_; tone = tone_; }
        }));

        auto update = new tsl::elm::ListItem("從線上更新", "下載最新");
        onA(update, [this]() { startDownload(); });
        list_->addItem(update);

        auto port = new tsl::elm::ListItem("從其他版本移植", "沒碼時用");
        onA(port, []() { tsl::changeTo<GuiPort>(); });
        list_->addItem(port);

        buildGroups();
        // 本機還沒有這個版本的碼：一進來就自動下載
        if (groups_.empty()) startDownload();
        else setMsg("選一個組合載入；主碼不同的碼不能混用", ui::Tone::Ok);

        frame->setContent(list_);
        return frame;
    }

    void update() override {
        if (!downloader().takeFinished()) return;
        const auto st = downloader().state();
        setMsg(downloader().message(), st == Downloader::State::Done ? ui::Tone::Ok :
                                       st == Downloader::State::NotFound ? ui::Tone::Warn : ui::Tone::Error);
        buildGroups();
    }

private:
    void startDownload() {
        if (downloader().running()) return;
        downloader().start(session().tid(), session().bid());
    }

    void setMsg(const std::string &m, ui::Tone t) { msg_ = m; tone_ = t; }

    // 組合清單：下載完會重建一次
    void buildGroups() {
        auto *focused = getFocusedElement();
        for (auto *e : groupElems_) if (e == focused) { removeFocus(); break; }
        for (auto *e : groupElems_) list_->removeItem(e);
        groupElems_.clear();
        items_.clear();

        groups_ = session().dbGroups();
        for (size_t i = 0; i < groups_.size(); ++i) {
            const DbGroup g = groups_[i];
            std::string src = g.sources.size() > 30 ? g.sources.substr(0, 30) + "…" : g.sources;
            auto header = new tsl::elm::CategoryHeader("組合 " + std::to_string(i + 1) + "：" + src, true);
            auto item = new tsl::elm::ListItem(i == 0 ? "載入（推薦）" : "載入", label(g));
            onA(item, [this, g]() {
                std::string m;
                const Result rc = session().loadGroup(g, m);
                setMsg(m, R_SUCCEEDED(rc) ? ui::Tone::Ok : ui::Tone::Error);
                for (size_t k = 0; k < items_.size(); ++k) items_[k]->setValue(label(groups_[k]));
            });
            list_->addItem(header);
            list_->addItem(item);
            groupElems_.push_back(header);
            groupElems_.push_back(item);
            items_.push_back(item);
        }
    }

    static std::string label(const DbGroup &g) {
        if (session().loadedGroup() == g.file) return "使用中";
        std::string v = std::to_string(g.count) + " 條";
        if (g.needsPatch) v += "・修補";
        return v;
    }

    tsl::elm::List *list_ = nullptr;
    std::vector<DbGroup> groups_;
    std::vector<tsl::elm::Element *> groupElems_;
    std::vector<tsl::elm::ListItem *> items_;
    std::string msg_;
    ui::Tone tone_ = ui::Tone::Ok;
};

// ═══════════════ 首頁（照示意圖：狀態條 → 分類膠囊 → 金手指列 → 更多功能） ═══════════════
class GuiMain : public tsl::Gui {
public:
    tsl::elm::Element *createUI() override {
        auto &s = session();
        std::string sub = s.hasGame() ? ("TID " + s.tid() + " · BID " + s.bid()) : "繁中金手指";
        const std::string title = s.gameTitle().empty() ? "金手指" : s.gameTitle();
        auto frame = new tsl::elm::OverlayFrame(title, sub);
        list_ = new tsl::elm::List();

        list_->addItem(new ui::StatusBar(mainStatus));

        if (s.hasGame()) {
            buildGameSection();
        } else {
            // 連不上或沒遊戲：給一個重新連線，成功後畫面會自動補上分類和金手指
            retry_ = new tsl::elm::ListItem("重新連線");
            onA(retry_, []() { session().close(); session().open(); });
            list_->addItem(retry_);
        }

        structureGen_ = s.structureGeneration();
        frame->setContent(list_);
        return frame;
    }

    void update() override {
        auto &s = session();
        if (!chips_ && s.hasGame()) {          // 重新連線成功
            if (retry_) { removeFocus(); list_->removeItem(retry_); retry_ = nullptr; }
            buildGameSection();
            structureGen_ = s.structureGeneration();
            return;
        }
        // 碼的清單換了（載入新組合、搜尋產生新碼）才重建列；開關只是重畫，不用重建
        if (chips_ && s.structureGeneration() != structureGen_) {
            structureGen_ = s.structureGeneration();
            rebuildRows();
        }
    }

private:
    // 全部用附加的方式加入（List 是先插入再刪除，用附加才不會跟「重新連線」項目搶位置）
    void buildGameSection() {
        std::vector<std::string> cats(kCategories, kCategories + kCategoryCount);
        chips_ = new ui::CategoryChips(cats,
            [](const std::string &c) { return session().countInCategory(c); },
            [this](const std::string &c) { category_ = c; rebuildRows(); });
        list_->addItem(chips_);
        addRows(false);

        list_->addItem(new tsl::elm::CategoryHeader("更多"));
        auto off = new tsl::elm::ListItem("全部關閉");
        onA(off, []() { session().disableAll(); });
        list_->addItem(off);

        auto online = new tsl::elm::ListItem("線上碼庫", "切換組合");
        onA(online, []() { tsl::changeTo<GuiOnline>(); });
        list_->addItem(online);

        auto quick = new tsl::elm::ListItem("一鍵生成金手指", "血量、經驗值…");
        onA(quick, []() { if (session().hasGame()) openQuick(); });
        list_->addItem(quick);

        auto adv = new tsl::elm::ListItem("進階搜尋", "記憶體數值");
        onA(adv, []() { tsl::changeTo<GuiSearch>(); });
        list_->addItem(adv);
    }

    static ui::CheatRow::State query(u32 id) {
        for (const auto &c : session().cheats())
            if (c.id == id) return {true, c.enabled, c.isMaster, c.zhName, c.name};
        return {false, false, false, "", ""};
    }

    // 第一次建立用附加；之後重建要插在「狀態條、分類膠囊」後面（索引 2）
    void addRows(bool insert) {
        ssize_t index = insert ? kFirstRowIndex : -1;
        for (const auto &c : session().cheats()) {
            if (category_ != "全部" && c.category != category_) continue;
            auto row = new ui::CheatRow(c.id, query, [](u32 id, bool on) { session().toggle(id, on); });
            rows_.push_back(row);
            list_->addItem(row, 0, index);
            if (insert) ++index;
        }
    }

    void rebuildRows() {
        // 焦點在要刪掉的列上就先移開，避免指到已刪除的元件
        auto *focused = getFocusedElement();
        for (auto *r : rows_) if (r == focused) { removeFocus(); break; }
        for (auto *r : rows_) list_->removeItem(r);
        rows_.clear();
        addRows(true);
    }

    tsl::elm::List *list_ = nullptr;
    ui::CategoryChips *chips_ = nullptr;
    std::vector<ui::CheatRow *> rows_;
    tsl::elm::ListItem *retry_ = nullptr;
    std::string category_ = "全部";
    static constexpr ssize_t kFirstRowIndex = 2;
    u32 structureGen_ = 0;
};

class CheatOverlay : public tsl::Overlay {
public:
    // libtesla 平常不會掛載 SD 卡（只在它自己讀設定時短暫掛載），
    // 所以我們要自己在啟動時掛載、結束時卸載；沒掛載時呼叫 mkdir 會直接當機
    void initServices() override { fsdevMountSdmc(); }
    void exitServices() override {
        if (searchTask().running()) searchTask().cancel();
        searchTask().join();
        downloader().join();
        joinLibThread();
        session().setKeepAlive(false);
        session().close();
        fsdevUnmountDevice("sdmc");
    }

    // 顯示時才佔用 dmnt session，隱藏時馬上放掉，避免跟 Breeze／EdiZon-SE 搶
    // （背景搜尋中例外，搜完會自動放掉）
    void onShow() override { session().open(); }
    void onHide() override {
        if (g_miniActive) {
            restoreCombo();
            g_wantFull = true;
        }
        session().close();
    }

    std::unique_ptr<tsl::Gui> loadInitialGui() override {
        session().open();
        return initially<GuiMain>();
    }
};

int main(int argc, char **argv) {
    return tsl::loop<CheatOverlay>(argc, argv);
}
