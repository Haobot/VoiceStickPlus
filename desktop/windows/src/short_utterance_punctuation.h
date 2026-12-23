#pragma once

#include <string>
#include <string_view>

namespace voicestick {

// 2026-12-23 用户：说短句/短语（如单独说「上海」）时，不要在末尾自己冒出标点。
// 阈值与 macOS ShortUtterancePunctuation 一致：≤12 grapheme 的整句去掉尾部连续
// 自动标点（。．.！!？?；;，,、：:…～~）；长句、纯标点/标点独词保留。
inline constexpr std::size_t kShortUtterancePunctuationMaxGraphemeCount = 12;
std::string StripTrailingPunctuationForShortUtterance(std::string_view text);

}  // namespace voicestick
