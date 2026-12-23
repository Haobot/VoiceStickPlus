#include "feedback_wake.h"

#include "utf8_grapheme.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace voicestick {

namespace {

using utf8::CodePoint;
using utf8::DecodeUtf8;

bool IsAsciiAlnum(char32_t cp) {
    return (cp >= U'0' && cp <= U'9') || (cp >= U'A' && cp <= U'Z') ||
           (cp >= U'a' && cp <= U'z');
}

bool IsSpaceLike(char32_t cp) {
    return cp == U' ' || cp == U'\t' || cp == U'\r' || cp == U'\n' ||
           (cp >= 0x09 && cp <= 0x0D) || cp == 0x00A0 || cp == 0x1680 ||
           (cp >= 0x2000 && cp <= 0x200A) || cp == 0x2028 || cp == 0x2029 ||
           cp == 0x202F || cp == 0x205F || cp == 0x3000 || cp == 0xFEFF;
}

bool IsPunctuation(char32_t cp) {
    if (cp < 0x80) return !IsAsciiAlnum(cp) && !IsSpaceLike(cp);
    return (cp >= 0x2000 && cp <= 0x206F) || (cp >= 0x2E00 && cp <= 0x2E7F) ||
           (cp >= 0x3001 && cp <= 0x303F) || (cp >= 0xFE10 && cp <= 0xFE1F) ||
           (cp >= 0xFE30 && cp <= 0xFE6F) || (cp >= 0xFF01 && cp <= 0xFF0F) ||
           (cp >= 0xFF1A && cp <= 0xFF20) || (cp >= 0xFF3B && cp <= 0xFF40) ||
           (cp >= 0xFF5B && cp <= 0xFF65);
}

// 字间允许的少量语气词（只用于识别唤醒词时忽略，不用于裁剪正文）。
bool IsModalParticle(char32_t cp) {
    switch (cp) {
    case U'啊':
    case U'呀':
    case U'吧':
    case U'呢':
    case U'嘛':
    case U'哦':
    case U'喔':
    case U'噢':
    case U'嗯':
    case U'呃':
    case U'额':
    case U'诶':
    case U'欸':
    case U'唉':
    case U'哎':
    case U'哈':
    case U'啦':
    case U'咯':
    case U'哟':
    case U'呐':
        return true;
    default:
        return false;
    }
}

bool IsIgnorableBetweenWakeChars(char32_t cp) {
    return IsSpaceLike(cp) || IsPunctuation(cp) || IsModalParticle(cp);
}

bool IsBoundaryTrimmable(char32_t cp) {
    return IsSpaceLike(cp) || IsPunctuation(cp);
}

std::string TrimBy(std::string_view text, bool (*trimmable)(char32_t)) {
    std::size_t start = 0;
    while (start < text.size()) {
        const CodePoint cp = DecodeUtf8(text, start);
        if (!trimmable(cp.value)) break;
        start += cp.length;
    }
    std::size_t pos = start;
    std::size_t end = start;
    while (pos < text.size()) {
        const CodePoint cp = DecodeUtf8(text, pos);
        pos += cp.length;
        if (!trimmable(cp.value)) end = pos;
    }
    return std::string(text.substr(start, end - start));
}

std::string TrimWhitespace(std::string_view text) {
    return TrimBy(text, &IsSpaceLike);
}

std::string ClampUtf16Units(std::string_view text, std::size_t max_units) {
    if (max_units == 0) return {};
    std::size_t pos = 0;
    std::size_t units = 0;
    while (pos < text.size()) {
        const CodePoint cp = DecodeUtf8(text, pos);
        const std::size_t add = cp.value >= 0x10000 ? 2 : 1;
        if (units + add > max_units) break;
        units += add;
        pos += cp.length;
    }
    return std::string(text.substr(0, pos));
}

struct Token {
    char32_t value = 0;
    std::size_t offset = 0;
    std::size_t length = 0;
};

} // namespace

FeedbackWakeMatch MatchFeedbackWake(std::string_view transcript) {
    std::vector<Token> tokens;
    tokens.reserve(transcript.size() / 3 + 1);
    for (std::size_t pos = 0; pos < transcript.size();) {
        const CodePoint cp = DecodeUtf8(transcript, pos);
        tokens.push_back(Token{cp.value, pos, cp.length});
        pos += cp.length;
    }

    // 先丢掉字间的空白/标点/少量语气词，再在剩余字里找连续的「我要反馈」。
    std::vector<std::size_t> meaningful;
    meaningful.reserve(tokens.size());
    for (std::size_t i = 0; i < tokens.size(); ++i) {
        if (!IsIgnorableBetweenWakeChars(tokens[i].value)) meaningful.push_back(i);
    }

    constexpr char32_t kWake[] = {U'我', U'要', U'反', U'馈'};
    std::vector<std::pair<std::size_t, std::size_t>> spans;
    for (std::size_t i = 0; i + 3 < meaningful.size();) {
        bool hit = true;
        for (std::size_t k = 0; k < 4; ++k) {
            if (tokens[meaningful[i + k]].value != kWake[k]) {
                hit = false;
                break;
            }
        }
        if (!hit) {
            ++i;
            continue;
        }
        const std::size_t begin = tokens[meaningful[i]].offset;
        std::size_t end = tokens[meaningful[i + 3]].offset + tokens[meaningful[i + 3]].length;
        // 顺带吃掉唤醒词紧跟着的标点/空白，避免摘掉后留下「，：」等孤立分隔符。
        while (end < transcript.size()) {
            const CodePoint cp = DecodeUtf8(transcript, end);
            if (!IsBoundaryTrimmable(cp.value)) break;
            end += cp.length;
        }
        spans.emplace_back(begin, end);
        i += 4;
    }
    if (spans.empty()) return {};

    std::string content;
    content.reserve(transcript.size());
    std::size_t pos = 0;
    for (const auto& [begin, end] : spans) {
        if (begin > pos) content.append(transcript.substr(pos, begin - pos));
        pos = std::max(pos, end);
    }
    if (pos < transcript.size()) content.append(transcript.substr(pos));

    return FeedbackWakeMatch{true, TrimBy(content, &IsBoundaryTrimmable)};
}

std::string ChooseFeedbackDraft(bool summary_ok,
                                std::string_view summary,
                                std::string_view raw_content,
                                std::size_t max_utf16_units) {
    if (summary_ok) {
        const std::string trimmed = TrimWhitespace(summary);
        if (!trimmed.empty()) return ClampUtf16Units(trimmed, max_utf16_units);
    }
    const std::string raw = TrimWhitespace(raw_content);
    return ClampUtf16Units(raw, max_utf16_units);
}

} // namespace voicestick
