#include "pointer_search.hpp"
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

namespace cheattw {

namespace {

struct Node {
    uint64_t loc;       // 這個指標存在哪裡
    uint32_t off;       // 指標值 + off = 上一層的位置
    uint32_t parent;    // 上一層節點的索引（第 1 層的上一層是目標本身）
};

struct Target {
    uint64_t addr;
    uint32_t node;      // 對應到哪個節點（第 0 層 = 目標，固定 0）
    bool operator<(const Target &o) const { return addr < o.addr; }
};

bool read64(MemoryReader &mem, uint64_t addr, uint64_t &out) {
    return mem.read(addr, &out, 8);
}

} // namespace

CachedReader::CachedReader(MemoryReader &inner) : inner_(inner) {
    data_ = static_cast<uint8_t *>(std::malloc(kPages * kPage));
    std::memset(state_, 0, sizeof(state_));
}

CachedReader::~CachedReader() { std::free(data_); }

bool CachedReader::read(uint64_t addr, void *buf, size_t size) {
    const uint64_t page = addr / kPage;
    if (!data_ || size > kPage || (addr + size - 1) / kPage != page) return inner_.read(addr, buf, size);
    const size_t slot = (size_t)((page ^ (page >> 7)) % kPages);
    if (state_[slot] == 0 || tag_[slot] != page) {
        tag_[slot] = page;
        state_[slot] = inner_.read(page * kPage, data_ + slot * kPage, kPage) ? 1 : 2;
    }
    if (state_[slot] == 2) return inner_.read(addr, buf, size);   // 整頁讀不到（例如區段邊界）：直接讀這幾個 byte
    std::memcpy(buf, data_ + slot * kPage + (addr - page * kPage), size);
    return true;
}

namespace {
struct TabEntry {
    uint64_t loc;
    uint64_t val;
};
}

SearchResult PointerSearch::search(MemoryReader &mem, uint64_t target, const Region &main, const PtrConfig &cfg,
                                   SearchProgress &p, const std::string &outPath, size_t &outCount) {
    outCount = 0;
    std::vector<Region> regions(SearchEngine::kMaxRegions);
    const size_t nRegions = mem.regions(regions.data(), regions.size());
    if (nRegions == 0) return SearchResult::NoRegions;
    regions.resize(nRegions);

    // 讀取緩衝：大區塊優先，配置不到就退小
    size_t bufCap = 0;
    uint8_t *buf = nullptr;
    for (size_t c : {SearchEngine::kBigChunk, (size_t)256 * 1024, SearchEngine::kChunk})
        if ((buf = static_cast<uint8_t *>(std::malloc(c)))) { bufCap = c; break; }
    if (!buf) return SearchResult::NoMemory;

    FILE *out = std::fopen(outPath.c_str(), "wb");
    if (!out) { std::free(buf); return SearchResult::IoError; }

    // 「值看起來是指標」：落在任何一個區段裡（往前多留 maxOffset）
    std::vector<Region> iv;
    for (const Region &r : regions) {
        const uint64_t lo = r.base >= cfg.maxOffset ? r.base - cfg.maxOffset : 0, hi = r.base + r.size;
        if (!iv.empty() && lo <= iv.back().base + iv.back().size) iv.back().size = std::max(iv.back().base + iv.back().size, hi) - iv.back().base;
        else iv.push_back({lo, hi - lo});
    }
    std::sort(iv.begin(), iv.end(), [](const Region &a, const Region &b) { return a.base < b.base; });
    const uint64_t gLo = iv.front().base, gHi = iv.back().base + iv.back().size;
    auto looksLikePointer = [&](uint64_t v) {
        if (v < gLo || v >= gHi) return false;
        auto it = std::upper_bound(iv.begin(), iv.end(), v, [](uint64_t x, const Region &r) { return x < r.base; });
        if (it == iv.begin()) return false;
        --it;
        return v < it->base + it->size;
    };

    uint64_t perPass = 0;
    for (const Region &r : regions) perPass += r.size;
    p.total = perPass * cfg.maxDepth;
    p.done = 0;

    // levels[d] = 第 d+1 層的節點
    std::vector<std::vector<Node>> levels;
    std::vector<Target> targets = {{target, 0}};
    std::vector<Node> nodes;
    uint64_t lo = 0, hi = 0;
    int depth = 1;
    SearchResult res = SearchResult::Ok;

    auto beginLevel = [&]() {
        std::sort(targets.begin(), targets.end());
        lo = targets.front().addr >= cfg.maxOffset ? targets.front().addr - cfg.maxOffset : 0;
        hi = targets.back().addr;
        nodes.clear();
        nodes.reserve(std::min<size_t>(cfg.maxPerLevel, 1024));
    };
    // 位置 loc 存的值 v：看它指不指向這一層的目標
    auto check = [&](uint64_t loc, uint64_t v) {
        if (v < lo || v > hi) return;   // 大部分的值在這裡就被排除
        // 找所有 v <= t <= v + maxOffset 的目標
        auto it = std::lower_bound(targets.begin(), targets.end(), Target{v, 0});
        for (; it != targets.end() && it->addr - v <= cfg.maxOffset; ++it) {
            const Node node{loc, (uint32_t)(it->addr - v), it->node};
            if (loc >= main.base && loc < main.base + main.size) {
                // 起點在主程式：一條完整路徑。從這層往回串出每層的偏移
                PtrChain c{};
                c.depth = (uint8_t)depth;
                c.baseOff = loc - main.base;
                c.offs[0] = node.off;
                uint32_t parent = node.parent;
                for (int d = depth - 1, k = 1; d >= 1; --d, ++k) {
                    const Node &pn = levels[d - 1][parent];
                    c.offs[k] = pn.off;
                    parent = pn.parent;
                }
                if (outCount < cfg.maxChains && std::fwrite(&c, sizeof(c), 1, out) == 1) ++outCount;
            } else if (nodes.size() < cfg.maxPerLevel) {
                nodes.push_back(node);
            }
        }
    };
    auto endLevel = [&]() {
        // 下一層要找「指向這一層節點位置」的指標
        targets.clear();
        for (uint32_t i = 0; i < nodes.size(); ++i) targets.push_back({nodes[i].loc, i});
        levels.push_back(std::move(nodes));
        nodes = std::vector<Node>();
    };
    // 掃一遍記憶體；tab 不是空的就順便把像指標的值寫進表
    std::vector<TabEntry> tbuf;
    FILE *tab = nullptr;
    bool tabOk = false;
    uint64_t tabCount = 0;
    auto tabFlush = [&]() {
        if (tab && tabOk && !tbuf.empty() && std::fwrite(tbuf.data(), sizeof(TabEntry), tbuf.size(), tab) != tbuf.size()) tabOk = false;
        tbuf.clear();
    };
    auto memoryPass = [&](bool writeTable) {
        for (size_t r = 0; r < nRegions && res == SearchResult::Ok; ++r) {
            const Region &rg = regions[r];
            for (uint64_t off = 0; off < rg.size; off += bufCap) {
                if (p.cancel) { res = SearchResult::Cancelled; return; }
                const size_t n = (size_t)std::min<uint64_t>(bufCap, rg.size - off);
                p.done += n;
                // 大區塊讀不到就改成 64KB 一塊一塊讀
                const bool whole = mem.read(rg.base + off, buf, n);
                for (size_t s = 0; s < n; s += SearchEngine::kChunk) {
                    const size_t e = std::min(n, s + SearchEngine::kChunk);
                    if (!whole && (n <= SearchEngine::kChunk || !mem.read(rg.base + off + s, buf + s, e - s))) continue;
                    for (size_t i = s; i + 8 <= e; i += 8) {
                        uint64_t v;
                        std::memcpy(&v, buf + i, 8);
                        if (!looksLikePointer(v)) continue;
                        const uint64_t loc = rg.base + off + i;
                        if (writeTable && tabOk) {
                            tbuf.push_back({loc, v});
                            ++tabCount;
                            if (tbuf.size() == 8192) tabFlush();
                        }
                        check(loc, v);
                    }
                }
            }
        }
    };

    // 第 1 層：掃記憶體，同時建表
    const std::string tabPath = outPath + ".tab";
    tab = std::fopen(tabPath.c_str(), "wb");
    tabOk = tab != nullptr;
    if (tabOk) tbuf.reserve(8192);
    beginLevel();
    memoryPass(true);
    tabFlush();
    if (tab) { if (std::fclose(tab) != 0) tabOk = false; tab = nullptr; }
    tbuf = std::vector<TabEntry>();
    if (!tabOk) std::remove(tabPath.c_str());
    endLevel();

    // 之後每層：有表就讀表，沒有就再掃一次記憶體
    if (res == SearchResult::Ok && tabOk) p.total = p.done + tabCount * sizeof(TabEntry) * (cfg.maxDepth - 1);
    for (depth = 2; depth <= cfg.maxDepth && res == SearchResult::Ok && !targets.empty(); ++depth) {
        beginLevel();
        if (tabOk) {
            FILE *f = std::fopen(tabPath.c_str(), "rb");
            if (!f) { res = SearchResult::IoError; break; }
            TabEntry *te = reinterpret_cast<TabEntry *>(buf);
            const size_t cap = bufCap / sizeof(TabEntry);
            size_t got;
            while ((got = std::fread(te, sizeof(TabEntry), cap, f)) > 0) {
                if (p.cancel) { res = SearchResult::Cancelled; break; }
                p.done += got * sizeof(TabEntry);
                for (size_t i = 0; i < got; ++i) check(te[i].loc, te[i].val);
            }
            std::fclose(f);
        } else {
            memoryPass(false);
        }
        endLevel();
    }
    std::fclose(out);
    std::remove(tabPath.c_str());
    std::free(buf);
    if (res != SearchResult::Ok) { std::remove(outPath.c_str()); outCount = 0; }
    return res;
}

bool PointerSearch::resolve(MemoryReader &mem, uint64_t mainBase, const PtrChain &c, uint64_t &outAddr) {
    if (c.depth < 1 || c.depth > 4) return false;
    uint64_t ptr;
    if (!read64(mem, mainBase + c.baseOff, ptr)) return false;
    for (int k = 0; k + 1 < c.depth; ++k)
        if (!read64(mem, ptr + c.offs[k], ptr)) return false;
    outAddr = ptr + c.offs[c.depth - 1];
    return true;
}

SearchResult PointerSearch::filter(MemoryReader &mem, uint64_t mainBase, uint64_t newTarget,
                                   const std::string &inPath, const std::string &outPath, size_t &outCount,
                                   SearchProgress &p) {
    outCount = 0;
    FILE *in = std::fopen(inPath.c_str(), "rb");
    if (!in) return SearchResult::NotStarted;
    const std::string tmp = outPath + ".tmp";
    FILE *out = std::fopen(tmp.c_str(), "wb");
    if (!out) { std::fclose(in); return SearchResult::IoError; }
    std::fseek(in, 0, SEEK_END);
    p.total = (uint64_t)std::ftell(in) / sizeof(PtrChain);
    std::fseek(in, 0, SEEK_SET);
    p.done = 0;

    // 很多路徑共用同一段記憶體：用頁快取，同一頁只讀一次；路徑也一次讀一批
    CachedReader cache(mem);
    PtrChain batch[256];
    SearchResult res = SearchResult::Ok;
    size_t got;
    while (res == SearchResult::Ok && (got = std::fread(batch, sizeof(PtrChain), 256, in)) > 0) {
        for (size_t i = 0; i < got; ++i) {
            if (p.cancel) { res = SearchResult::Cancelled; break; }
            ++p.done;
            uint64_t a;
            if (resolve(cache, mainBase, batch[i], a) && a == newTarget && std::fwrite(&batch[i], sizeof(PtrChain), 1, out) == 1) ++outCount;
        }
    }
    std::fclose(in);
    std::fclose(out);
    if (res != SearchResult::Ok) { std::remove(tmp.c_str()); return res; }
    std::remove(outPath.c_str());
    std::rename(tmp.c_str(), outPath.c_str());
    return SearchResult::Ok;
}

size_t PointerSearch::read(const std::string &path, PtrChain *out, size_t max, size_t offset) {
    FILE *f = std::fopen(path.c_str(), "rb");
    if (!f) return 0;
    std::fseek(f, (long)(offset * sizeof(PtrChain)), SEEK_SET);
    const size_t n = std::fread(out, sizeof(PtrChain), max, f);
    std::fclose(f);
    return n;
}

std::string PointerSearch::describe(const PtrChain &c) {
    char buf[96];
    int len = std::snprintf(buf, sizeof(buf), "M+%llX", (unsigned long long)c.baseOff);
    for (int k = 0; k < c.depth && len < (int)sizeof(buf); ++k)
        len += std::snprintf(buf + len, sizeof(buf) - len, " → +%X", c.offs[k]);
    return buf;
}

Cheat PointerSearch::makeCheat(const std::string &name, const PtrChain &c, ValueType t, uint64_t valueBits) {
    Cheat ch;
    ch.name = name;
    // 580F0000 AAAAAAAA：F = [主程式 + A]
    ch.opcodes.push_back(0x580F0000u | (uint32_t)((c.baseOff >> 32) & 0xFF));
    ch.opcodes.push_back((uint32_t)c.baseOff);
    // 580F1000 AAAAAAAA：F = [F + A]
    for (int k = 0; k + 1 < c.depth; ++k) {
        ch.opcodes.push_back(0x580F1000u);
        ch.opcodes.push_back(c.offs[k]);
    }
    // 780F0000 VVVVVVVV：F += V
    ch.opcodes.push_back(0x780F0000u);
    ch.opcodes.push_back(c.offs[c.depth - 1]);
    // 6T0F0000 VVVVVVVV VVVVVVVV：[F] = V（T = 寬度）
    ch.opcodes.push_back(0x600F0000u | ((uint32_t)valueSize(t) << 24));
    ch.opcodes.push_back((uint32_t)(valueBits >> 32));
    ch.opcodes.push_back((uint32_t)valueBits);
    return ch;
}

} // namespace cheattw
