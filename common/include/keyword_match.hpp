// 一鍵生成：依「項目」（金錢、血量…）找碼庫裡名稱相關的碼
// 不依賴 libnx，可在電腦上測試
#pragma once
#include <string>
#include <vector>

namespace cheattw {

// 項目 → 關鍵字（繁、簡、英文）。「其他」沒有關鍵字
const std::vector<std::string> &keywordsFor(const std::string &label);

// 名稱裡有沒有任何一個關鍵字。英文關鍵字不分大小寫，
// 而且前後不能接英文字母（避免「hp」比對到「shop」）
bool matchKeywords(const std::string &name, const std::vector<std::string> &keywords);

} // namespace cheattw
