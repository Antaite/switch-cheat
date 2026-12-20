// 自動追蹤測試：g++ -std=c++17 -I../include test_tracker.cpp ../source/auto_tracker.cpp ../source/search_engine.cpp ../source/cheat_core.cpp
#include "auto_tracker.hpp"
#include <cassert>
#include <cstring>
#include <map>
#include <vector>

using namespace cheattw;

struct FakeMemory : MemoryReader {
    std::map<uint64_t, std::vector<uint8_t>> segs;
    size_t regions(Region *out, size_t max) override {
        size_t n = 0;
        for (auto &s : segs) if (n < max) out[n++] = {s.first, s.second.size()};
        return n;
    }
    bool read(uint64_t addr, void *buf, size_t size) override {
        for (auto &s : segs)
            if (addr >= s.first && addr + size <= s.first + s.second.size()) {
                std::memcpy(buf, s.second.data() + (addr - s.first), size);
                return true;
            }
        return false;
    }
    template <typename T> void put(uint64_t addr, T v) {
        for (auto &s : segs)
            if (addr >= s.first && addr + sizeof(T) <= s.first + s.second.size()) { std::memcpy(&s.second[addr - s.first], &v, sizeof(T)); return; }
        assert(!"bad addr");
    }
};

static SearchEngine g_engine;
static const char *stateName(TrackState s) {
    switch (s) {
        case TrackState::WaitingChange: return "等待變化";
        case TrackState::Narrowing: return "篩選中";
        case TrackState::Near: return "快找到了";
        case TrackState::Found: return "找到了";
        case TrackState::Lost: return "全部淘汰";
    }
    return "?";
}

// 模擬一場遊戲：回傳找到時是第幾輪（0 = 沒找到），found 填找到的位址
static int simulate(size_t ramCap, int statics, uint64_t &foundAddr, bool copies) {
    FakeMemory mem;
    mem.segs[0x80000000] = std::vector<uint8_t>(0x80000, 0);
    const uint64_t money = 0x80012340, money2 = 0x80056780;
    const uint64_t frame = 0x80001000, timer = 0x80002000, slow = 0x80003000, oneShot = 0x80004000;
    const uint32_t V = 460;
    // 一堆剛好等於 460、而且永遠不會變的值
    for (int i = 0; i < statics; ++i) mem.put<uint32_t>(0x80020000 + i * 8, V);
    mem.put<uint32_t>(money, V);
    if (copies) mem.put<uint32_t>(money2, V);   // 遊戲把金錢存了兩份
    mem.put<uint32_t>(frame, V);     // 每輪都變（動畫計數器）
    mem.put<uint32_t>(timer, V);     // 每 4 輪（2 秒）變一次
    mem.put<uint32_t>(slow, V);      // 每 12 輪（6 秒）變一次
    mem.put<uint32_t>(oneShot, V);   // 只在第 5 輪變一次

    g_engine.setWorkDir("/tmp");
    g_engine.reset();
    ScanSpec spec;
    spec.mode = SearchMode::Track;
    spec.value = V;
    SearchProgress p;
    assert(g_engine.firstScan(mem, spec, p) == SearchResult::Ok);
    const uint64_t start = g_engine.count();

    Encoding enc[SearchEngine::kMaxEnc];
    for (uint8_t i = 0; i < SearchEngine::kMaxEnc; ++i) enc[i] = g_engine.encoding(i);
    TrackConfig cfg;
    cfg.ramCap = ramCap;
    AutoTracker t;
    assert(t.begin(g_engine.candidatePath(), start, enc, SearchEngine::kMaxEnc, "/tmp", cfg));
    const bool startedOnSd = t.onSd();

    // 玩家不規則地花錢、賺錢（間隔 3～18 秒不等）
    const int spend[] = {7, 15, 22, 40, 47, 61, 80, 87, 101, 118, 131, 150, 163, 181, 197};
    uint32_t m = V, f = V, tm = V, sl = V;
    bool sawSd = false;
    for (int round = 1; round <= 200; ++round) {
        mem.put<uint32_t>(frame, ++f);
        if (round % 4 == 0) mem.put<uint32_t>(timer, ++tm);
        if (round % 12 == 0) mem.put<uint32_t>(slow, ++sl);
        if (round == 5) mem.put<uint32_t>(oneShot, 999);
        for (int s : spend)
            if (round == s) { m += (round % 2) ? 120 : -35; mem.put<uint32_t>(money, m); if (copies) mem.put<uint32_t>(money2, m); }

        const TrackStats st = t.step(mem);
        sawSd = sawSd || st.onSd;
        if (round % 20 == 0 || st.state == TrackState::Found)
            std::printf("    第 %3d 輪：%s，剩 %llu 筆%s\n", round, stateName(st.state), (unsigned long long)st.alive, st.onSd ? "（SD 模式）" : "");
        if (st.state == TrackState::Lost) return 0;
        if (st.state == TrackState::Found) {
            assert(st.topCount >= 1);
            foundAddr = st.top[0].addr & kAddrMask;
            // 交還給搜尋引擎，一般的結果畫面就能接手
            const uint64_t n = t.exportCandidates("/tmp/track_out.bin");
            assert(n == st.alive);
            assert(g_engine.adoptCandidates("/tmp/track_out.bin", n) && g_engine.count() == n);
            Candidate c;
            assert(g_engine.peek(&c, 1, 0) == 1 && (candAddr(c) == money || candAddr(c) == money2));
            if (ramCap < start) assert(startedOnSd && sawSd);
            t.end();
            return round;
        }
    }
    t.end();
    return 0;
}

int main() {
    setvbuf(stdout, nullptr, _IONBF, 0);   // 斷言失敗時也看得到前面的輸出
    uint64_t addr = 0;

    std::printf("  一般情況（記憶體模式）：\n");
    int r = simulate(16384, 500, addr, false);
    assert(r > 0 && addr == 0x80012340);

    std::printf("  候選很多（先 SD 模式，縮小後切回記憶體）：\n");
    r = simulate(100, 3000, addr, false);
    assert(r > 0 && addr == 0x80012340);

    std::printf("  遊戲把金錢存了兩份：\n");
    r = simulate(16384, 500, addr, true);
    assert(r > 0 && (addr == 0x80012340 || addr == 0x80056780));

    std::printf("自動追蹤測試全部通過\n");
    return 0;
}
