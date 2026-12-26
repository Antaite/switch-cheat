#include "keyword_match.hpp"
#include <cctype>

namespace cheattw {

const std::vector<std::string> &keywordsFor(const std::string &label) {
    static const std::vector<std::string> money = {"金錢", "金钱", "金幣", "金币", "錢", "钱", "貨幣", "货币", "現金", "现金",
                                                   "money", "gold", "coin", "coins", "cash", "funds"};
    static const std::vector<std::string> hp = {"血", "生命", "體力", "体力", "無敵", "无敌", "不死", "不會死", "不会死",
                                                "hp", "health", "life", "invincible", "god mode", "godmode"};
    static const std::vector<std::string> item = {"道具", "物品", "素材", "材料", "數量", "数量", "持有", "彈藥", "弹药",
                                                  "item", "items", "material", "materials", "ammo"};
    static const std::vector<std::string> exp = {"經驗", "经验", "等級", "等级", "技能點", "技能点",
                                                 "exp", "xp", "experience", "level", "lv"};
    static const std::vector<std::string> none;
    if (label == "金錢") return money;
    if (label == "血量") return hp;
    if (label == "道具") return item;
    if (label == "經驗值") return exp;
    return none;
}

static bool isAsciiWord(const std::string &s) {
    for (unsigned char c : s) if (c >= 0x80) return false;
    return true;
}

static std::string lowerAscii(const std::string &s) {
    std::string r = s;
    for (char &c : r) if ((unsigned char)c < 0x80) c = (char)std::tolower((unsigned char)c);
    return r;
}

static bool isLetter(char c) { return (unsigned char)c < 0x80 && std::isalpha((unsigned char)c); }

bool matchKeywords(const std::string &name, const std::vector<std::string> &keywords) {
    const std::string n = lowerAscii(name);
    for (const auto &kw : keywords) {
        const bool ascii = isAsciiWord(kw);
        const std::string k = ascii ? lowerAscii(kw) : kw;
        size_t pos = 0;
        while ((pos = n.find(k, pos)) != std::string::npos) {
            if (!ascii) return true;
            const bool leftOk = pos == 0 || !isLetter(n[pos - 1]);
            const size_t end = pos + k.size();
            const bool rightOk = end >= n.size() || !isLetter(n[end]);
            if (leftOk && rightOk) return true;
            ++pos;
        }
    }
    return false;
}

} // namespace cheattw
