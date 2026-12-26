#include <cstdio>
#include "keyword_match.hpp"
using namespace cheattw;

static int fails = 0;
static void check(bool ok, const char *what) {
    std::printf("%s %s\n", ok ? "通過" : "失敗", what);
    if (!ok) ++fails;
}

int main() {
    const auto &hp = keywordsFor("血量");
    check(matchKeywords("無限血量", hp), "中文：無限血量");
    check(matchKeywords("Inf HP", hp), "英文：Inf HP");
    check(matchKeywords("[Max HP]", hp), "英文：[Max HP]");
    check(matchKeywords("HP999", hp), "英文後接數字");
    check(!matchKeywords("Shop Discount", hp), "shop 不算 hp");
    check(!matchKeywords("Unlock Chapter", hp), "chapter 不算 hp");
    check(matchKeywords("God Mode", hp), "God Mode");
    const auto &money = keywordsFor("金錢");
    check(matchKeywords("Max Gold", money), "Max Gold");
    check(matchKeywords("金币不减", money), "簡體：金币");
    check(!matchKeywords("Golden Sword", money), "Golden 不算 gold");
    const auto &exp = keywordsFor("經驗值");
    check(matchKeywords("EXP x10", exp), "EXP x10");
    check(matchKeywords("Max Level", exp), "Max Level");
    check(!matchKeywords("Expert Mode", exp), "Expert 不算 exp");
    check(keywordsFor("其他").empty(), "其他沒有關鍵字");
    std::printf(fails ? "有 %d 項失敗\n" : "全部通過\n", fails);
    return fails ? 1 : 0;
}
