// CheatTW 相簿說明程式：只顯示說明，不碰金手指、不連 dmnt
// 畫面一次畫好存起來，之後每幀只複製到畫面上
#include <switch.h>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>
#define STB_TRUETYPE_IMPLEMENTATION
#include "stb_truetype.h"

namespace {

constexpr int kW = 1280, kH = 720;
constexpr u32 rgb(u8 r, u8 g, u8 b) { return 0xFF000000u | ((u32)b << 16) | ((u32)g << 8) | r; }   // RGBA8888（小端）
constexpr u32 kBg = rgb(18, 22, 26), kPanel = rgb(30, 36, 42), kTeal = rgb(61, 214, 196), kGold = rgb(255, 200, 60),
              kWhite = rgb(242, 244, 245), kGrey = rgb(150, 160, 168), kGreen = rgb(76, 211, 138), kRed = rgb(255, 110, 110);

std::vector<u32> g_canvas(kW * kH, kBg);
stbtt_fontinfo g_cjk, g_std, g_ext;
bool g_hasCjk = false, g_hasStd = false, g_hasExt = false;

bool loadFont(PlSharedFontType type, stbtt_fontinfo &out) {
    PlFontData f;
    if (R_FAILED(plGetSharedFontByType(&f, type))) return false;
    return stbtt_InitFont(&out, (const unsigned char *)f.address, stbtt_GetFontOffsetForIndex((const unsigned char *)f.address, 0));
}

// 找有這個字的字型：英數用標準字型，中文用繁中字型，再不行用擴充字型
const stbtt_fontinfo *pick(u32 cp) {
    if (cp < 0x80 && g_hasStd) return &g_std;
    if (g_hasCjk && stbtt_FindGlyphIndex(&g_cjk, cp)) return &g_cjk;
    if (g_hasStd && stbtt_FindGlyphIndex(&g_std, cp)) return &g_std;
    if (g_hasExt && stbtt_FindGlyphIndex(&g_ext, cp)) return &g_ext;
    return g_hasCjk ? &g_cjk : (g_hasStd ? &g_std : nullptr);
}

u32 nextCodepoint(const char *&s) {
    const unsigned char c = (unsigned char)*s++;
    if (c < 0x80) return c;
    int n = c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : 1;
    u32 cp = c & (0x3F >> n);
    while (n-- && (*s & 0xC0) == 0x80) cp = (cp << 6) | (*s++ & 0x3F);
    return cp;
}

void blend(int x, int y, u32 col, u8 a) {
    if (x < 0 || y < 0 || x >= kW || y >= kH || !a) return;
    u32 &d = g_canvas[y * kW + x];
    auto mix = [a](u32 s, u32 t, int sh) { return (((s >> sh) & 0xFF) * a + ((t >> sh) & 0xFF) * (255 - a)) / 255 << sh; };
    d = 0xFF000000u | mix(col, d, 0) | mix(col, d, 8) | mix(col, d, 16);
}

// 畫一行字，回傳寬度
int text(int x, int baseline, const char *s, float px, u32 col) {
    int pen = x;
    while (*s) {
        const u32 cp = nextCodepoint(s);
        const stbtt_fontinfo *f = pick(cp);
        if (!f) break;
        const float scale = stbtt_ScaleForPixelHeight(f, px);
        int adv, lsb, w, h, xo, yo;
        stbtt_GetCodepointHMetrics(f, cp, &adv, &lsb);
        unsigned char *bmp = stbtt_GetCodepointBitmap(f, scale, scale, cp, &w, &h, &xo, &yo);
        if (bmp) {
            for (int j = 0; j < h; ++j)
                for (int i = 0; i < w; ++i) blend(pen + xo + i, baseline + yo + j, col, bmp[j * w + i]);
            stbtt_FreeBitmap(bmp, nullptr);
        }
        pen += (int)(adv * scale);
    }
    return pen - x;
}

void rect(int x, int y, int w, int h, u32 col) {
    for (int j = y; j < y + h && j < kH; ++j)
        for (int i = x; i < x + w && i < kW; ++i) if (i >= 0 && j >= 0) g_canvas[j * kW + i] = col;
}

// 圖示 ⑩：記憶體晶片＋金字（用方塊畫的簡化版）
void chipIcon(int x, int y, int s) {
    const int pin = s / 12;
    for (int k = 0; k < 5; ++k) {
        const int t = s * (30 + k * 10) / 100;
        rect(x + t - pin / 2, y + s * 12 / 100, pin, s * 12 / 100, kTeal);
        rect(x + t - pin / 2, y + s * 76 / 100, pin, s * 12 / 100, kTeal);
        rect(x + s * 12 / 100, y + t - pin / 2, s * 12 / 100, pin, kTeal);
        rect(x + s * 76 / 100, y + t - pin / 2, s * 12 / 100, pin, kTeal);
    }
    rect(x + s * 24 / 100, y + s * 24 / 100, s * 52 / 100, s * 52 / 100, kTeal);
    rect(x + s * 27 / 100, y + s * 27 / 100, s * 46 / 100, s * 46 / 100, kPanel);
    text(x + s * 30 / 100, y + s * 66 / 100, "金", s * 0.42f, kGold);
}

bool exists(const char *p) {
    FILE *f = std::fopen(p, "rb");
    if (f) std::fclose(f);
    return f != nullptr;
}

// Tesla 組合鍵：讀 config/tesla/config.ini 的 key_combo，轉成中文
std::string teslaCombo() {
    std::string combo = "ZL+ZR+DDOWN";   // 沒設定檔時 Tesla 的預設值
    if (FILE *f = std::fopen("sdmc:/config/tesla/config.ini", "r")) {
        char line[256];
        while (std::fgets(line, sizeof(line), f)) {
            std::string l = line;
            const size_t eq = l.find('=');
            if (eq == std::string::npos) continue;
            std::string k = l.substr(0, eq);
            while (!k.empty() && (k.back() == ' ' || k.back() == '\t')) k.pop_back();
            if (k != "key_combo") continue;
            std::string v = l.substr(eq + 1);
            std::string clean;
            for (char c : v) if (c != ' ' && c != '\t' && c != '\r' && c != '\n') clean += c;
            if (!clean.empty()) combo = clean;
        }
        std::fclose(f);
    }
    static const struct { const char *k, *v; } names[] = {
        {"DDOWN", "十字鍵下"}, {"DUP", "十字鍵上"}, {"DLEFT", "十字鍵左"}, {"DRIGHT", "十字鍵右"},
        {"PLUS", "＋鍵"}, {"MINUS", "－鍵"}, {"LSTICK", "左類比按下"}, {"RSTICK", "右類比按下"},
    };
    std::string out, tok;
    auto flush = [&]() {
        if (tok.empty()) return;
        std::string t = tok;
        for (char &c : t) if (c >= 'a' && c <= 'z') c -= 32;
        for (const auto &n : names) if (t == n.k) { t = n.v; break; }
        if (!out.empty()) out += " ＋ ";
        out += t;
        tok.clear();
    };
    for (char c : combo) { if (c == '+') flush(); else tok += c; }
    flush();
    return out;
}

void drawScreen() {
    rect(0, 0, kW, 140, kPanel);
    chipIcon(40, 10, 120);
    text(180, 80, "CheatTW 繁中金手指", 48, kWhite);
    text(180, 120, "版本 " APP_VERSION, 24, kGrey);

    int y = 210;
    text(60, y, "這是 Tesla 插件，請在遊戲中開啟：", 34, kWhite);
    y += 60;
    const std::string combo = "按住 " + teslaCombo();
    text(100, y, combo.c_str(), 36, kGold);
    y += 50;
    text(100, y, "叫出 Tesla 選單後，選「CheatTW」", 30, kWhite);

    y += 80;
    text(60, y, "功能", 30, kTeal);
    y += 46;
    text(100, y, "金手指開關・線上碼庫・一鍵生成金手指・自動追蹤・進階搜尋", 28, kWhite);

    y += 80;
    text(60, y, "安裝狀態", 30, kTeal);
    struct Item { const char *name, *path; } items[] = {
        {"CheatTW 插件", "sdmc:/switch/.overlays/CheatTW.ovl"},
        {"Tesla 選單", "sdmc:/switch/.overlays/ovlmenu.ovl"},
        {"插件載入器 nx-ovlloader", "sdmc:/atmosphere/contents/420000000007E51A/exefs.nsp"},
    };
    for (const auto &it : items) {
        y += 44;
        const bool ok = exists(it.path);
        const int w = text(100, y, it.name, 28, kWhite);
        text(100 + w + 20, y, ok ? "已安裝" : "找不到", 28, ok ? kGreen : kRed);
    }

    text(60, 690, "按 ＋ 或 B 離開", 26, kGrey);
}

} // namespace

int main(int, char **) {
    plInitialize(PlServiceType_User);
    g_hasCjk = loadFont(PlSharedFontType_ChineseTraditional, g_cjk);
    g_hasStd = loadFont(PlSharedFontType_Standard, g_std);
    g_hasExt = loadFont(PlSharedFontType_ExtChineseTraditional, g_ext);
    drawScreen();

    Framebuffer fb;
    framebufferCreate(&fb, nwindowGetDefault(), kW, kH, PIXEL_FORMAT_RGBA_8888, 2);
    framebufferMakeLinear(&fb);
    padConfigureInput(1, HidNpadStyleSet_NpadStandard);
    PadState pad;
    padInitializeDefault(&pad);

    while (appletMainLoop()) {
        padUpdate(&pad);
        if (padGetButtonsDown(&pad) & (HidNpadButton_Plus | HidNpadButton_B)) break;
        u32 stride;
        u8 *px = (u8 *)framebufferBegin(&fb, &stride);
        for (int y = 0; y < kH; ++y) std::memcpy(px + y * stride, &g_canvas[y * kW], kW * 4);
        framebufferEnd(&fb);
    }
    framebufferClose(&fb);
    plExit();
    return 0;
}
