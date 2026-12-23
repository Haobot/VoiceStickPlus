#include "short_utterance_punctuation.h"

#include "spoken_punctuation.h"
#include "utf8_grapheme.h"

#include <cstdint>

namespace voicestick {

namespace {

bool IsWhitespace(char32_t cp) {
    return (cp >= 0x0009 && cp <= 0x000D) || cp == 0x0020 || cp == 0x0085 ||
           cp == 0x00A0 || cp == 0x1680 || (cp >= 0x2000 && cp <= 0x200A) ||
           cp == 0x2028 || cp == 0x2029 || cp == 0x202F || cp == 0x205F ||
           cp == 0x3000;
}

bool IsTrailingPunctuation(char32_t cp) {
    switch (cp) {
        case 0x3002:  // 。
        case 0xFF0E:  // ．
        case 0x002E:  // .
        case 0xFF01:  // ！
        case 0x0021:  // !
        case 0xFF1F:  // ？
        case 0x003F:  // ?
        case 0xFF1B:  // ；
        case 0x003B:  // ;
        case 0xFF0C:  // ，
        case 0x002C:  // ,
        case 0x3001:  // 、
        case 0xFF1A:  // ：
        case 0x003A:  // :
        case 0x2026:  // …
        case 0xFF5E:  // ～
        case 0x007E:  // ~
            return true;
        default:
            return false;
    }
}

// 按 grapheme 首码点判定空白是否仅包住整串（Swift trimmingCharacters 口径的
// 常用集合；覆盖中文输入里的全角空格与换行）。
bool IsWhitespaceGrapheme(std::string_view text, const utf8::GraphemeSpan& span) {
    return IsWhitespace(utf8::DecodeUtf8(text, span.offset).value);
}

std::string_view TrimWhitespace(std::string_view text) {
    if (text.empty()) return text;
    const auto spans = utf8::SplitGraphemes(text);
    std::size_t first = 0;
    while (first < spans.size() && IsWhitespaceGrapheme(text, spans[first])) ++first;
    std::size_t last = spans.size();
    while (last > first && IsWhitespaceGrapheme(text, spans[last - 1])) --last;
    if (first == last) return {};
    const std::size_t begin = spans[first].offset;
    const std::size_t end = spans[last - 1].offset + spans[last - 1].length;
    return text.substr(begin, end - begin);
}

}  // namespace

std::string StripTrailingPunctuationForShortUtterance(std::string_view text) {
    const std::string_view trimmed = TrimWhitespace(text);
    if (trimmed.empty()) return std::string(text);
    auto spans = utf8::SplitGraphemes(trimmed);
    if (spans.size() > kShortUtterancePunctuationMaxGraphemeCount) return std::string(text);
    // 标点独词（「句号」→「。」）交给既有的 SpokenPunctuation 语义，勿剥。
    if (SpokenPunctuationOnlySymbol(trimmed).has_value()) return std::string(text);

    while (!spans.empty()) {
        const auto& span = spans.back();
        if (!IsTrailingPunctuation(utf8::DecodeUtf8(trimmed, span.offset).value)) break;
        spans.pop_back();
    }
    if (spans.empty()) return std::string(text);  // 全串就是标点：原样保留。
    const std::string_view stripped = TrimWhitespace(
        trimmed.substr(0, spans.back().offset + spans.back().length));
    return stripped.empty() ? std::string(text) : std::string(stripped);
}

}  // namespace voicestick
