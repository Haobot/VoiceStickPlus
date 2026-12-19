// 标点名热词注入（分层）实现；语义与动机见 punctuation_hotwords.h。
#include "punctuation_hotwords.h"

#include <algorithm>
#include <set>

#include "spoken_punctuation.h"

namespace voicestick {

const std::vector<std::string>& PunctuationHotwordNames() {
    // 惰性单例：从 SpokenPunctuation 映射表导出（单一事实源，表增删名字
    // 这里自动跟上），按字典序排序——与 macOS
    // PunctuationHotwords.names（SpokenPunctuation.allNames.sorted()）
    // 同集合同序（纯 CJK 名的 UTF-8 字节序 = 码点序）。
    static const std::vector<std::string> names = [] {
        std::vector<std::string> out(SpokenPunctuationAllNames().begin(),
                                     SpokenPunctuationAllNames().end());
        std::sort(out.begin(), out.end());
        return out;
    }();
    return names;
}

std::vector<std::string> LayeredPunctuationHotwords(
    const std::vector<std::string>& user_hotwords, bool enabled) {
    if (!enabled) return user_hotwords;
    std::vector<std::string> out = user_hotwords;
    std::set<std::string> seen(user_hotwords.begin(), user_hotwords.end());
    for (const auto& name : PunctuationHotwordNames()) {
        if (seen.insert(name).second) out.push_back(name);
    }
    return out;
}

} // namespace voicestick
