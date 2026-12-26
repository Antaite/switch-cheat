// 自動追蹤：玩家在遊戲裡讓金錢一直變動，背景每隔一段時間讀一次所有候選，
// 依「變化的規律」自動淘汰，直到剩下 1～3 筆。
//
// 金錢的特徵：只在買賣、撿錢時「偶爾跳一下」，時間間隔不規律。
// 淘汰規則：
//   1. 變太快   變了 5 次以上，平均每次間隔不到 1.5 秒（計時器、動畫計數器）
//   2. 規律變化 連續 4 次間隔幾乎一樣（每隔固定時間變一次的東西）
//   3. 完全沒變 已經有別的候選明顯變過（變 2 次以上），而且追蹤超過 15 秒，還停在原值的
//   4. 太久沒動 別的候選最近還在變，這個卻已經 30 秒以上沒變（例如只變過一次就不動的）
//   5. 讀不到   記憶體已經不在了
//
// 讀取：相近的候選合併成一次讀取（空隙 < 16KB、一次最多 64KB），跟系統要記憶體的次數少很多。
// 記憶體：候選 ≤ 16384 筆時全部放記憶體（每筆 24 bytes，最多 384KB，追蹤時才配置），
//         每 0.5 秒一輪；超過時每輪從 SD 卡串流讀寫，2.5 秒一輪，縮到 16384 筆以下自動切回記憶體。
// 不依賴 libnx，電腦上可以用假記憶體測試。
#pragma once
#include <cstdint>
#include <string>
#include <vector>
#include "search_engine.hpp"

namespace cheattw {

struct TrackRec {
    uint64_t addr;       // 跟候選檔一樣：最高 8 位元是存法編號
    uint64_t value;      // 上一輪讀到的值
    uint8_t changes;     // 變過幾次（最多 255）
    uint8_t regular;     // 連續幾次間隔幾乎一樣
    uint16_t first;      // 第一次變化在第幾輪
    uint16_t last;       // 最近一次變化在第幾輪
    uint16_t lastInt;    // 上一次的間隔（輪）
};
static_assert(sizeof(TrackRec) == 24, "TrackRec 要剛好 24 bytes");

enum class TrackState : uint8_t {
    WaitingChange,   // 還沒有候選明顯變過：請玩家去讓金錢變動
    Narrowing,       // 篩選中
    Near,            // 剩 3 筆以下
    Found,           // 剩 1 筆（或剩下的幾筆數值、變化完全一樣＝同一個值存了好幾份）
    Lost,            // 全部被淘汰了（可能變得太快或太規律）
};

struct TrackTop {
    uint64_t addr;   // 含存法編號
    uint64_t value;
    uint8_t changes;
};

struct TrackStats {
    TrackState state = TrackState::WaitingChange;
    uint64_t alive = 0;
    uint32_t round = 0;
    bool onSd = false;
    int topCount = 0;
    TrackTop top[3] = {};
};

struct TrackConfig {
    size_t ramCap = 16384;
    uint16_t roundsPerSecond = 2;     // 記憶體模式每秒幾輪（決定下面規則的時間換算）
    uint8_t fastMinChanges = 5;
    uint16_t fastAvgRounds = 3;       // 平均間隔小於 3 輪（1.5 秒）＝變太快
    uint8_t regularLimit = 3;         // 連續 3 次「跟上次間隔一樣」＝規律變化
    uint16_t graceRounds = 30;        // 15 秒後才開始淘汰完全沒變的
    uint16_t staleRounds = 60;        // 比最近的活動晚 30 秒以上沒變就淘汰
};

class AutoTracker {
public:
    // 從搜尋引擎的候選檔開始；enc：存法表（候選位址最高 8 位元是索引）
    bool begin(const std::string &candPath, uint64_t count, const Encoding *enc, uint8_t encCount,
               const std::string &workDir, const TrackConfig &cfg = TrackConfig{});
    // 跑一輪：讀所有候選、套淘汰規則
    TrackStats step(MemoryReader &mem);
    // 把剩下的寫成候選檔格式（給搜尋引擎接手）；回傳筆數
    uint64_t exportCandidates(const std::string &path) const;
    void end();
    ~AutoTracker() { end(); }

    bool onSd() const { return onSd_; }
    // 下一輪要隔多久（毫秒）
    uint32_t intervalMs() const { return onSd_ ? 2500 : 1000 / cfg_.roundsPerSecond; }

private:
    bool judge(TrackRec &r, uint64_t cur, bool readOk);
    // recs[i] 要讀的值；recs、n 用來往後看：相近的候選合併成一次讀取
    bool readValue(MemoryReader &mem, const TrackRec *recs, size_t i, size_t n, uint64_t &out);
    void considerTop(const TrackRec &r, TrackStats &st) const;
    void finishStats(TrackStats &st);
    std::string sdPath(int slot) const { return workDir_ + (slot ? "/track1.bin" : "/track0.bin"); }

    TrackConfig cfg_;
    std::string workDir_;
    Encoding enc_[SearchEngine::kMaxEnc] = {};
    uint8_t encCount_ = 1;

    bool onSd_ = false;
    int sdSlot_ = 0;
    uint64_t sdCount_ = 0;
    TrackRec *ram_ = nullptr;        // 記憶體模式的紀錄（malloc，追蹤結束就釋放）
    size_t ramN_ = 0;

    uint16_t round_ = 0;
    uint16_t roundsAtStart_ = 0;
    bool evidence_ = false;           // 上一輪是否已有候選「正常地」變過 2 次以上
    bool evidenceNext_ = false;
    uint16_t activity_ = 0;           // 上一輪為止，「正常變化」的候選最近一次變化在第幾輪
    uint16_t activityNext_ = 0;

    // 讀取視窗：候選依位址排序，空隙小於 16KB 的相鄰候選合併成一次讀取（最多 64KB）
    static constexpr size_t kWinMax = 64 * 1024, kWinSmall = 4096;
    uint64_t winBase_ = 0, winLen_ = 0;
    bool winOk_ = false;
    uint8_t *win_ = nullptr;          // 追蹤時才配置 64KB，配置不到就用下面的 4KB
    size_t winCap_ = kWinSmall;
    uint8_t winSmall_[kWinSmall];
};

} // namespace cheattw
