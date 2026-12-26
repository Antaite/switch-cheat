#include "auto_tracker.hpp"
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace cheattw {

namespace {
constexpr uint64_t kGap = 16 * 1024;
inline size_t recWidth(const TrackRec &r, const Encoding *enc, uint8_t encCount) {
    const uint8_t ei = (uint8_t)(r.addr >> 56) < encCount ? (uint8_t)(r.addr >> 56) : 0;
    return valueSize(enc[ei].type);
}
}

bool AutoTracker::begin(const std::string &candPath, uint64_t count, const Encoding *enc, uint8_t encCount,
                        const std::string &workDir, const TrackConfig &cfg) {
    end();
    cfg_ = cfg;
    workDir_ = workDir;
    encCount_ = std::min<uint8_t>(std::max<uint8_t>(encCount, 1), SearchEngine::kMaxEnc);
    for (uint8_t i = 0; i < encCount_; ++i) enc_[i] = enc[i];
    round_ = 0;
    if (!win_) win_ = static_cast<uint8_t *>(std::malloc(kWinMax));
    winCap_ = win_ ? kWinMax : kWinSmall;
    evidence_ = evidenceNext_ = false;
    activity_ = activityNext_ = 0;

    FILE *in = std::fopen(candPath.c_str(), "rb");
    if (!in) return false;
    Candidate c;

    if (count <= cfg_.ramCap) {
        // 記憶體模式：一次配置好，配置失敗就退回 SD 模式
        ram_ = static_cast<TrackRec *>(std::malloc(sizeof(TrackRec) * (size_t)std::max<uint64_t>(count, 1)));
        if (ram_) {
            ramN_ = 0;
            while (ramN_ < count && std::fread(&c, sizeof(c), 1, in) == 1)
                ram_[ramN_++] = {c.addr, c.value, 0, 0, 0, 0, 0};
            std::fclose(in);
            onSd_ = false;
            return true;
        }
    }

    // SD 模式：把候選檔轉成追蹤紀錄檔
    FILE *out = std::fopen(sdPath(0).c_str(), "wb");
    if (!out) { std::fclose(in); return false; }
    sdCount_ = 0;
    while (std::fread(&c, sizeof(c), 1, in) == 1) {
        const TrackRec r{c.addr, c.value, 0, 0, 0, 0, 0};
        if (std::fwrite(&r, sizeof(r), 1, out) != 1) break;
        ++sdCount_;
    }
    std::fclose(in);
    std::fclose(out);
    sdSlot_ = 0;
    onSd_ = true;
    return true;
}

void AutoTracker::end() {
    std::free(ram_);   // 真的把記憶體還回去
    ram_ = nullptr;
    std::free(win_);
    win_ = nullptr;
    winLen_ = 0;
    ramN_ = 0;
    if (!workDir_.empty()) {
        std::remove(sdPath(0).c_str());
        std::remove(sdPath(1).c_str());
    }
    onSd_ = false;
    sdCount_ = 0;
}

bool AutoTracker::readValue(MemoryReader &mem, const TrackRec *recs, size_t i, size_t n, uint64_t &out) {
    const TrackRec &r = recs[i];
    const uint64_t addr = r.addr & kAddrMask;
    const size_t w = recWidth(r, enc_, encCount_);
    uint8_t *buf = win_ ? win_ : winSmall_;
    if (!(winLen_ && addr >= winBase_ && addr + w <= winBase_ + winLen_)) {
        // 往後看：空隙小的候選併進同一次讀取，只讀需要的範圍
        uint64_t end = addr + w;
        for (size_t j = i + 1; j < n; ++j) {
            const uint64_t a = recs[j].addr & kAddrMask;
            const uint64_t e = a + recWidth(recs[j], enc_, encCount_);
            if (a > end + kGap || e - addr > winCap_) break;
            end = std::max(end, e);
        }
        winBase_ = addr;
        winLen_ = end - addr;
        winOk_ = mem.read(winBase_, buf, (size_t)winLen_);
        if (!winOk_) {
            // 合併的範圍讀不到（可能跨過區段邊界）：退回只讀這一個值
            winLen_ = 0;
            out = 0;
            return mem.read(addr, &out, w);
        }
    }
    if (!winOk_) return false;
    out = 0;
    std::memcpy(&out, buf + (addr - winBase_), w);
    return true;
}

// 回傳 true = 保留
bool AutoTracker::judge(TrackRec &r, uint64_t cur, bool readOk) {
    if (!readOk) return false;
    if (cur != r.value) {
        if (r.changes == 0) {
            r.first = round_;
        } else {
            const uint16_t interval = (uint16_t)(round_ - r.last);
            if (r.lastInt) {
                const uint16_t tol = r.lastInt / 10;   // 10% 誤差；間隔很短時要完全一樣
                const int diff = (int)interval - (int)r.lastInt;
                r.regular = (diff >= -(int)tol && diff <= (int)tol) ? (uint8_t)std::min(255, r.regular + 1) : 0;
            }
            r.lastInt = interval;
        }
        r.last = round_;
        if (r.changes < 255) ++r.changes;
        r.value = cur;
    }
    // 1. 變太快
    if (r.changes >= cfg_.fastMinChanges &&
        (uint32_t)(uint16_t)(r.last - r.first) < (uint32_t)cfg_.fastAvgRounds * (r.changes - 1))
        return false;
    // 2. 規律變化
    if (r.regular >= cfg_.regularLimit) return false;
    // 3. 完全沒變
    if (r.changes == 0 && evidence_ && (uint16_t)(round_ - roundsAtStart_) >= cfg_.graceRounds) return false;
    // 4. 太久沒動
    if (r.changes >= 1 && activity_ > r.last && (uint16_t)(activity_ - r.last) > cfg_.staleRounds) return false;
    if (r.changes >= 2) {
        evidenceNext_ = true;
        if (r.last > activityNext_) activityNext_ = r.last;
    }
    return true;
}

void AutoTracker::considerTop(const TrackRec &r, TrackStats &st) const {
    // 前 3 名：變化次數多的排前面（完全沒變的不列）
    if (r.changes == 0) return;
    const TrackTop t{r.addr, r.value, r.changes};
    int pos = st.topCount;
    while (pos > 0 && st.top[pos - 1].changes < t.changes) --pos;
    if (pos >= 3) return;
    for (int i = std::min(st.topCount, 2); i > pos; --i) st.top[i] = st.top[i - 1];
    st.top[pos] = t;
    if (st.topCount < 3) ++st.topCount;
}

void AutoTracker::finishStats(TrackStats &st) {
    st.round = round_;
    st.onSd = onSd_;
    evidence_ = evidence_ || evidenceNext_;
    if (activityNext_ > activity_) activity_ = activityNext_;

    if (st.alive == 0) { st.state = TrackState::Lost; return; }
    if (!evidence_) { st.state = TrackState::WaitingChange; return; }
    if (st.alive == 1) { st.state = TrackState::Found; return; }

    // 剩下的幾筆數值、變化次數都一樣：遊戲把同一個值存了好幾份，也算找到
    if (st.alive <= 3 && !onSd_) {
        bool same = ramN_ >= 2;
        for (size_t i = 1; i < ramN_ && same; ++i) {
            const uint8_t e0 = (uint8_t)(ram_[0].addr >> 56), ei = (uint8_t)(ram_[i].addr >> 56);
            same = ram_[i].changes == ram_[0].changes && ram_[i].changes >= 2 &&
                   formatEncoded(enc_[ei < encCount_ ? ei : 0], ram_[i].value) ==
                   formatEncoded(enc_[e0 < encCount_ ? e0 : 0], ram_[0].value);
        }
        st.state = same ? TrackState::Found : TrackState::Near;
        return;
    }
    st.state = st.alive <= 3 ? TrackState::Near : TrackState::Narrowing;
}

TrackStats AutoTracker::step(MemoryReader &mem) {
    TrackStats st;
    ++round_;
    if (round_ == 1) roundsAtStart_ = 1;
    evidenceNext_ = false;
    activityNext_ = 0;
    winLen_ = 0;

    if (!onSd_) {
        size_t keep = 0;
        for (size_t i = 0; i < ramN_; ++i) {
            TrackRec r = ram_[i];
            uint64_t cur = 0;
            const bool ok = readValue(mem, ram_, i, ramN_, cur);
            if (!judge(r, cur, ok)) continue;
            ram_[keep++] = r;
            considerTop(r, st);
        }
        ramN_ = keep;
        st.alive = keep;
        finishStats(st);
        return st;
    }

    // SD 模式：讀一個檔、寫另一個檔，記憶體只用固定的緩衝
    FILE *in = std::fopen(sdPath(sdSlot_).c_str(), "rb");
    FILE *out = std::fopen(sdPath(1 - sdSlot_).c_str(), "wb");
    if (!in || !out) {
        if (in) std::fclose(in);
        if (out) std::fclose(out);
        st.alive = sdCount_;
        finishStats(st);
        return st;
    }
    static TrackRec bufIn[512], bufOut[512];   // 各 12KB
    size_t nOut = 0;
    uint64_t keep = 0;
    size_t n;
    while ((n = std::fread(bufIn, sizeof(TrackRec), 512, in)) > 0) {
        for (size_t i = 0; i < n; ++i) {
            TrackRec r = bufIn[i];
            uint64_t cur = 0;
            const bool ok = readValue(mem, bufIn, i, n, cur);
            if (!judge(r, cur, ok)) continue;
            bufOut[nOut++] = r;
            ++keep;
            considerTop(r, st);
            if (nOut == 512) { std::fwrite(bufOut, sizeof(TrackRec), nOut, out); nOut = 0; }
        }
    }
    if (nOut) std::fwrite(bufOut, sizeof(TrackRec), nOut, out);
    std::fclose(in);
    std::fclose(out);
    std::remove(sdPath(sdSlot_).c_str());
    sdSlot_ = 1 - sdSlot_;
    sdCount_ = keep;

    // 縮到放得進記憶體了：切回記憶體模式（比較快，也不用一直寫 SD 卡）
    if (keep <= cfg_.ramCap) {
        TrackRec *v = static_cast<TrackRec *>(std::malloc(sizeof(TrackRec) * (size_t)std::max<uint64_t>(keep, 1)));
        FILE *f = v ? std::fopen(sdPath(sdSlot_).c_str(), "rb") : nullptr;
        if (f) {
            size_t n2 = 0;
            while (n2 < keep && std::fread(&v[n2], sizeof(TrackRec), 1, f) == 1) ++n2;
            std::fclose(f);
            std::free(ram_);
            ram_ = v;
            ramN_ = n2;
            std::remove(sdPath(sdSlot_).c_str());
            onSd_ = false;
        } else {
            std::free(v);
        }
    }
    st.alive = keep;
    finishStats(st);
    return st;
}

uint64_t AutoTracker::exportCandidates(const std::string &path) const {
    FILE *out = std::fopen(path.c_str(), "wb");
    if (!out) return 0;
    uint64_t n = 0;
    auto put = [&](const TrackRec &r) {
        const Candidate c{r.addr, r.value};
        if (std::fwrite(&c, sizeof(c), 1, out) == 1) ++n;
    };
    if (!onSd_) {
        for (size_t i = 0; i < ramN_; ++i) put(ram_[i]);
    } else if (FILE *in = std::fopen(sdPath(sdSlot_).c_str(), "rb")) {
        TrackRec r;
        while (std::fread(&r, sizeof(r), 1, in) == 1) put(r);
        std::fclose(in);
    }
    std::fclose(out);
    return n;
}

} // namespace cheattw
