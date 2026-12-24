#include "voice_edit_command.h"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <span>

#include "utf8_grapheme.h"
#include "voice_edit_anchor.h"

namespace voicestick {

using utf8::CodePoint;
using utf8::DecodeUtf8;
using utf8::GraphemeSpan;
using utf8::IsCombiningMark;
using utf8::IsRegionalIndicator;
using utf8::SplitGraphemes;
using utf8::Utf16Length;

// ============================ UTF-8 / grapheme ============================

namespace {

bool IsSentenceDelimiter(std::string_view token) {
    // 与 macOS sentenceTerminators 一致：。！？；+ ASCII !?; + 换行（\r 已被
    // NormalizeVoiceEditLineBreaks 归一为 \n）。
    return token == "\n" || token == "。" || token == "！" || token == "？" ||
           token == "；" || token == "!" || token == "?" || token == ";";
}

// ============================ 解析器白名单 ============================
// 与 macOS desktop/macos/Sources/VoiceStickCore/VoiceEditCommand.swift 逐字一致
//（双端同向量：任一侧增删词条必须同步另一侧与两端的测试表）。

// 动词白名单（方案 §5.1）；多字动词在前，“删”最后（单独“删”只在带数量时接受）。
constexpr std::string_view kVerbs[] = {
    "删除", "删掉", "删去", "删了", "去掉", "移除", "清除", "取消", "删",
};
constexpr std::string_view kPositionWords[] = {"最后", "末尾", "结尾", "后面"};
constexpr std::string_view kLeadingPositionWords[] = {"最前面", "最开始", "开头", "前面", "前边", "前"};
constexpr std::string_view kDemonstratives[] = {"这", "那"};
constexpr std::string_view kClassifiers[] = {"个"};
constexpr std::string_view kCharUnits[] = {"字符", "汉字", "文字", "字"};
constexpr std::string_view kSentenceUnits[] = {"句话", "句子", "句"};
constexpr std::string_view kPolitePrefixes[] = {
    "请帮我", "麻烦帮我", "帮我", "麻烦", "请",
};
constexpr std::string_view kTrailingParticles[] = {"吧", "啊", "呀", "哦", "嘛"};
constexpr std::string_view kTrailingPunctuation[] = {
    "。", "．", ".", "！", "!", "？", "?", "，", ",", "；", ";", "、",
};

// 单独动词 → 默认删除字数（决策点 D1：default_chars 默认 1）。
constexpr std::string_view kBareDeleteForms[] = {
    "删除", "删掉", "去掉", "删除一下", "删掉一下", "去掉一下",
};

// 整段删除白名单（“撤销/撤回”= 撤销本次输入；方案 §5.1 表格 + D1）。
// 全部为整句精确匹配，不参与其它语法组合（与 macOS deleteAllForms 39 条逐字一致）。
constexpr std::string_view kDeleteAllForms[] = {
    "删除刚才的", "删除刚才", "删掉刚才的", "删掉刚才",
    "删除刚才的内容", "删掉刚才的内容", "删除刚才说的", "删掉刚才说的",
    "删除刚才输入", "删除刚才输入的", "删掉刚才输入的",
    "删除刚输入的", "删掉刚输入的", "删除上次输入", "删掉上次输入",
    "删除本次输入", "删掉本次输入", "删除这次输入", "删掉这次输入",
    "删除全部", "删掉全部", "全部删除", "全部删掉", "都删掉", "都删除",
    "删除所有", "删掉所有", "清空", "清空刚才的", "撤销", "撤回",
    "撤销刚才的", "撤回刚才的",
    "把刚才的删掉", "把刚才删掉", "把刚才的删除",
    "把刚才输入的删掉", "把本次输入删掉", "把这次输入删掉",
};

// 指令文本长度上限（grapheme）：避免长句里偶然出现白名单词形（Doc §5.3 #2）。
constexpr std::size_t kMaxCommandGraphemes = 24;

// 选区删除短语白名单（2026-12-23，与 macOS selectionDeleteForms 逐字一致）：
// 与裸「删除」同一 action——有选区时由 VoiceEditSelectionDeleteEligible 先走
// 「删选区」分支；无选区回落 defaultChars 尾删。
constexpr std::string_view kSelectionDeleteForms[] = {
    "删除选中", "删除选中内容", "删除选中的", "删除选中的内容", "删除选中的文字",
    "删除选中文字", "删掉选中", "删掉选中内容", "删掉选中的", "删掉选中的内容",
    "删掉选中的文字", "选中删除", "选中删除内容", "选中删掉", "选中删除掉",
    "删除所选", "删除所选内容", "删掉所选", "删掉所选内容", "删除选区",
    "把选中的删掉", "把选中的删除", "把选中的内容删掉", "把选中的内容删除",
    "把选中内容删掉", "把选中内容删除", "把选中内容删除掉",
};

struct DigitToken {
    std::string_view token;
    int value = 0;
};

constexpr DigitToken kDigitTokens[] = {
    {"零", 0}, {"〇", 0}, {"一", 1}, {"二", 2}, {"两", 2}, {"俩", 2},
    {"三", 3}, {"四", 4}, {"五", 5}, {"六", 6}, {"七", 7}, {"八", 8}, {"九", 9},
};

// ============================ 词法工具 ============================

bool StartsWith(std::string_view text, std::string_view prefix) {
    return text.size() >= prefix.size() && text.substr(0, prefix.size()) == prefix;
}

bool MatchToken(std::string_view text, std::size_t* index, std::string_view token) {
    if (*index > text.size() || text.size() - *index < token.size()) return false;
    if (text.compare(*index, token.size(), token) != 0) return false;
    *index += token.size();
    return true;
}

// 依次尝试一组 token，命中即消费并返回（最长匹配由列表顺序保证，与 macOS 一致）。
std::optional<std::string_view> MatchFirstToken(std::string_view text, std::size_t* index,
                                                std::span<const std::string_view> tokens) {
    for (const auto token : tokens) {
        std::size_t probe = *index;
        if (MatchToken(text, &probe, token)) {
            *index = probe;
            return token;
        }
    }
    return std::nullopt;
}

bool StripSuffix(std::string* text, std::string_view suffix) {
    if (text->size() < suffix.size()) return false;
    const std::size_t offset = text->size() - suffix.size();
    if (text->compare(offset, suffix.size(), suffix) != 0) return false;
    text->erase(offset);
    return true;
}

// 去全部空白（含全角空格 U+3000 / NBSP）：语音指令匹配忽略内部空白
//（“最后 2 个字”）；真正的正文不会被本解析器改写。
std::string StripWhitespace(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    std::size_t pos = 0;
    while (pos < text.size()) {
        const CodePoint cp = DecodeUtf8(text, pos);
        const bool is_space = cp.value == U' ' || cp.value == U'\t' || cp.value == U'\r' ||
                              cp.value == U'\n' || cp.value == 0x3000 || cp.value == 0x00A0;
        if (!is_space) out.append(text.substr(pos, cp.length));
        pos += cp.length;
    }
    return out;
}

std::string FullWidthDigitsToAscii(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    std::size_t pos = 0;
    while (pos < text.size()) {
        const CodePoint cp = DecodeUtf8(text, pos);
        if (cp.value >= 0xFF10 && cp.value <= 0xFF19) {
            out.push_back(static_cast<char>('0' + (cp.value - 0xFF10)));
        } else {
            out.append(text.substr(pos, cp.length));
        }
        pos += cp.length;
    }
    return out;
}

// macOS normalize：trim → 循环去尾部标点（每次 trim）→ 全角数字转半角 → 去空白。
// 本实现先去掉全部空白再循环去尾部标点，结果等价。
std::string NormalizeCommandText(std::string_view text) {
    std::string out = StripWhitespace(text);
    bool changed = true;
    while (changed) {
        changed = false;
        for (const auto token : kTrailingPunctuation) {
            if (StripSuffix(&out, token)) {
                changed = true;
                break;
            }
        }
    }
    return FullWidthDigitsToAscii(out);
}

// 数量解析（阿拉伯数字连续 / 中文数字 十/十X/X十/X十Y）：与 macOS parseNumber 一致。
std::optional<int> ParseNumberAt(std::string_view text, std::size_t* index) {
    const std::size_t start = *index;
    if (start >= text.size()) return std::nullopt;
    // 阿拉伯数字（全角已在归一化中转半角）。
    if (text[start] >= '0' && text[start] <= '9') {
        int value = 0;
        std::size_t pos = start;
        while (pos < text.size() && text[pos] >= '0' && text[pos] <= '9') {
            value = value * 10 + (text[pos] - '0');
            ++pos;
            if (value > 999) return std::nullopt;  // 长数字串不识别，防误判
        }
        *index = pos;
        return value;
    }
    // 中文数字：十 / 十X。
    if (text.compare(start, 3, "十") == 0) {
        std::size_t pos = start + 3;
        int value = 10;
        for (const auto& digit : kDigitTokens) {
            if (digit.value < 1 || digit.value > 9) continue;
            if (MatchToken(text, &pos, digit.token)) {
                value += digit.value;
                break;
            }
        }
        *index = pos;
        return value;
    }
    // 中文数字：X / X十 / X十Y。
    for (const auto& digit : kDigitTokens) {
        if (digit.value < 1 || digit.value > 9) continue;
        std::size_t pos = start;
        if (!MatchToken(text, &pos, digit.token)) continue;
        if (text.compare(pos, 3, "十") == 0) {
            pos += 3;
            int value = digit.value * 10;
            for (const auto& unit : kDigitTokens) {
                if (unit.value < 1 || unit.value > 9) continue;
                if (MatchToken(text, &pos, unit.token)) {
                    value += unit.value;
                    break;
                }
            }
            *index = pos;
            return value;
        }
        *index = pos;
        return digit.value;
    }
    return std::nullopt;
}

struct ObjectMatch {
    VoiceEditAction action = VoiceEditAction::kDeleteLastChars;
    int count = 0;
    VoiceEditCommandSource source = VoiceEditCommandSource::kExplicitCount;
    bool had_quantity = false;
};

// 解析 [POS] [DEMON] [QTY] [个] UNIT；数量对“字”类单位必填、对“句”类可缺省 1。
std::optional<ObjectMatch> ParseObject(std::string_view text, std::size_t* index, int limit) {
    std::size_t pos = *index;
    const bool leading = MatchFirstToken(text, &pos, kLeadingPositionWords).has_value();
    if (!leading) MatchFirstToken(text, &pos, kPositionWords);
    MatchFirstToken(text, &pos, kDemonstratives);
    const std::optional<int> quantity = ParseNumberAt(text, &pos);
    MatchFirstToken(text, &pos, kClassifiers);
    const bool had_quantity = quantity.has_value();

    std::size_t probe = pos;
    if (MatchFirstToken(text, &probe, kCharUnits)) {
        if (leading) return std::nullopt;
        if (!quantity.has_value()) return std::nullopt;
        if (*quantity < 1 || *quantity > limit) return std::nullopt;
        *index = probe;
        return ObjectMatch{VoiceEditAction::kDeleteLastChars, *quantity,
                           VoiceEditCommandSource::kExplicitCount, true};
    }
    probe = pos;
    if (MatchFirstToken(text, &probe, kSentenceUnits)) {
        const int count = quantity.value_or(1);
        if (count < 1 || count > limit) return std::nullopt;
        *index = probe;
        return ObjectMatch{leading ? VoiceEditAction::kDeleteFirstSentences
                                  : VoiceEditAction::kDeleteLastSentences,
                           count,
                           had_quantity ? VoiceEditCommandSource::kExplicitCount
                                        : VoiceEditCommandSource::kDefaultCount,
                           had_quantity};
    }
    return std::nullopt;
}

// 动宾式：VERB [POS] [DEMON] [QTY] [个] UNIT（整句消费完）。
std::optional<VoiceEditCommand> MatchLeadingVerb(std::string_view text, int limit) {
    for (const auto verb : kVerbs) {
        std::size_t index = 0;
        if (!MatchToken(text, &index, verb)) continue;
        const auto object = ParseObject(text, &index, limit);
        if (!object) continue;
        if (index != text.size()) continue;
        // 单独“删”只在带数量时接受（方案 §5.1）。
        if (verb == "删" && !object->had_quantity) continue;
        return VoiceEditCommand{object->action, object->count, object->source};
    }
    return std::nullopt;
}

// 后置动词式：[把] [POS] [DEMON] [QTY] [个] UNIT VERB（整句消费完）。
std::optional<VoiceEditCommand> MatchTrailingVerb(std::string_view text, int limit) {
    std::size_t index = 0;
    MatchToken(text, &index, "把");
    const auto object = ParseObject(text, &index, limit);
    if (!object) return std::nullopt;
    std::optional<std::string_view> matched_verb;
    for (const auto verb : kVerbs) {
        std::size_t probe = index;
        if (MatchToken(text, &probe, verb)) {
            matched_verb = verb;
            index = probe;
            break;
        }
    }
    if (!matched_verb.has_value()) return std::nullopt;
    if (index != text.size()) return std::nullopt;
    if (*matched_verb == "删" && !object->had_quantity) return std::nullopt;
    return VoiceEditCommand{object->action, object->count, object->source};
}

}  // namespace

// ============================ 公开 API：UTF-8 ============================

bool IsValidUtf8(std::string_view text) {
    std::size_t pos = 0;
    while (pos < text.size()) {
        const unsigned char first = static_cast<unsigned char>(text[pos]);
        if (first < 0x80) {
            ++pos;
            continue;
        }
        std::size_t length = 0;
        char32_t value = 0;
        char32_t minimum = 0;
        if ((first & 0xE0) == 0xC0) {
            length = 2;
            value = first & 0x1F;
            minimum = 0x80;
        } else if ((first & 0xF0) == 0xE0) {
            length = 3;
            value = first & 0x0F;
            minimum = 0x800;
        } else if ((first & 0xF8) == 0xF0) {
            length = 4;
            value = first & 0x07;
            minimum = 0x10000;
        } else {
            return false;
        }
        if (pos + length > text.size()) return false;
        for (std::size_t i = 1; i < length; ++i) {
            const unsigned char cont = static_cast<unsigned char>(text[pos + i]);
            if ((cont & 0xC0) != 0x80) return false;
            value = (value << 6) | (cont & 0x3F);
        }
        if (value < minimum || value > 0x10FFFF ||
            (value >= 0xD800 && value <= 0xDFFF)) {
            return false;
        }
        pos += length;
    }
    return true;
}

std::size_t GraphemeCount(std::string_view text) {
    return SplitGraphemes(text).size();
}

std::string DropLastGraphemes(std::string_view text, std::size_t count) {
    if (count == 0) return std::string(text);
    const auto spans = SplitGraphemes(text);
    if (count >= spans.size()) return {};
    return std::string(text.substr(0, spans[spans.size() - count].offset));
}

std::string NormalizeVoiceEditLineBreaks(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    for (std::size_t i = 0; i < text.size(); ++i) {
        if (text[i] == '\r') {
            out.push_back('\n');
            if (i + 1 < text.size() && text[i + 1] == '\n') ++i;
        } else {
            out.push_back(text[i]);
        }
    }
    return out;
}

std::vector<std::size_t> VoiceEditSentenceGraphemes(std::string_view text) {
    const std::string normalized = NormalizeVoiceEditLineBreaks(text);
    const auto spans = SplitGraphemes(normalized);
    std::vector<std::size_t> sentences;
    std::size_t sentence_start = 0;
    std::size_t index = 0;
    while (index < spans.size()) {
        const std::string_view token =
            std::string_view(normalized).substr(spans[index].offset, spans[index].length);
        if (!IsSentenceDelimiter(token)) {
            ++index;
            continue;
        }
        ++index;
        // 连续句末标点（“！？”）归同一句。
        while (index < spans.size()) {
            const std::string_view next =
                std::string_view(normalized).substr(spans[index].offset, spans[index].length);
            if (!IsSentenceDelimiter(next)) break;
            ++index;
        }
        sentences.push_back(index - sentence_start);
        sentence_start = index;
    }
    if (sentence_start < spans.size()) {
        sentences.push_back(spans.size() - sentence_start);
    }
    return sentences;
}

std::size_t LeadingSentenceGraphemeCount(std::string_view text, int sentences) {
    if (sentences <= 0) return 0;
    const auto counts = VoiceEditSentenceGraphemes(text);
    std::size_t total = 0;
    const std::size_t take = std::min(counts.size(), static_cast<std::size_t>(sentences));
    for (std::size_t i = 0; i < take; ++i) total += counts[i];
    return total;
}

// ============================ 公开 API：解析器 ============================

std::optional<VoiceEditCommand> ParseVoiceEditCommand(std::string_view text,
                                                     int default_chars,
                                                     int max_chars) {
    const int limit = std::max(1, max_chars);
    const int default_count = std::min(std::max(1, default_chars), limit);

    std::string command = NormalizeCommandText(text);
    if (command.empty()) return std::nullopt;
    // 长度上限：白名单词形都很短，超长文本不可能是整句指令（防长句偶然命中）。
    // 与 macOS 一致：在剥礼貌前缀/语气尾之前判定。
    if (GraphemeCount(command) > kMaxCommandGraphemes) return std::nullopt;

    // 礼貌前缀（“请/帮我/麻烦”，只剥一层，最长匹配优先 = 列表顺序）。
    for (const auto prefix : kPolitePrefixes) {
        if (StartsWith(command, prefix)) {
            command.erase(0, prefix.size());
            break;
        }
    }
    // 语气尾（“吧/啊/呀/哦/嘛”，可叠加，循环剥离）。
    bool changed = true;
    while (changed) {
        changed = false;
        for (const auto particle : kTrailingParticles) {
            if (StripSuffix(&command, particle)) {
                changed = true;
                break;
            }
        }
    }
    if (command.empty()) return std::nullopt;

    // 1) 单独“删除/删掉/去掉”（含“一下”变体）→ default_chars（D1：默认 1）。
    for (const auto form : kBareDeleteForms) {
        if (command == form) {
            return VoiceEditCommand{VoiceEditAction::kDeleteLastChars, default_count,
                                    VoiceEditCommandSource::kDefaultCount};
        }
    }
    // 1b) 选区删除短语：同裸删除 action；有选区时上游先命中删选区分支。
    for (const auto form : kSelectionDeleteForms) {
        if (command == form) {
            return VoiceEditCommand{VoiceEditAction::kDeleteLastChars, default_count,
                                    VoiceEditCommandSource::kDefaultCount};
        }
    }
    // 2) 整段删除白名单（撤销/撤回/清空/删除本次输入…）。
    for (const auto form : kDeleteAllForms) {
        if (command == form) {
            return VoiceEditCommand{VoiceEditAction::kDeleteAll, 0,
                                    VoiceEditCommandSource::kAll};
        }
    }
    // 3) 动宾式：删除最后两个字 / 删除两个字 / 删掉最后一句 / 删除最后这句话。
    if (const auto parsed = MatchLeadingVerb(command, limit)) return parsed;
    // 4) 把字句/后置动词式：把最后两个字删掉 / 最后两个字删掉 / 把最后一句删掉。
    if (const auto parsed = MatchTrailingVerb(command, limit)) return parsed;
    return std::nullopt;
}

// ============================ 公开 API：WIN命令 ============================
// （2026-12-10 需求 F13：语音「复制/粘贴/剪切」→ 前台应用系统快捷键；
//   「删除」沿用语音编辑删除指令。双端同白名单，macOS
//   VoiceEditCommand.swift parseWinCommand 逐字对齐。）

std::optional<VoiceWinCommand> ParseWinCommand(std::string_view text) {
    std::string command = NormalizeCommandText(text);
    if (command.empty() || GraphemeCount(command) > kMaxCommandGraphemes) {
        return std::nullopt;
    }
    // 礼貌前缀（与 ParseVoiceEditCommand 同表同规则，只剥一层，最长匹配优先）。
    for (const auto prefix : kPolitePrefixes) {
        if (StartsWith(command, prefix)) {
            command.erase(0, prefix.size());
            break;
        }
    }
    // 语气尾（吧/啊/呀/哦/嘛，可叠加，循环剥离）。
    bool changed = true;
    while (changed) {
        changed = false;
        for (const auto particle : kTrailingParticles) {
            if (StripSuffix(&command, particle)) {
                changed = true;
                break;
            }
        }
    }
    struct Entry {
        std::string_view phrase;
        VoiceWinCommand command;
    };
    // 白名单刻意收窄且必须整句命中：正常口述里带「复制/粘贴」的句子一律放行，
    // 只有恰好说完这个词才吞轮（与「删除」同取舍）。
    constexpr Entry kTable[] = {
        {"复制", VoiceWinCommand::kCopy},      {"拷贝", VoiceWinCommand::kCopy},
        {"复制一下", VoiceWinCommand::kCopy},  {"粘贴", VoiceWinCommand::kPaste},
        {"粘贴一下", VoiceWinCommand::kPaste}, {"剪切", VoiceWinCommand::kCut},
        {"剪切一下", VoiceWinCommand::kCut},
    };
    for (const auto& entry : kTable) {
        if (command == entry.phrase) return entry.command;
    }
    return std::nullopt;
}

// ============================ 公开 API：回车命令 ============================
// （2026-12-22：语音「回车 / 换行」→ 前台应用一次 Return；归一化与礼貌前缀/
//   语气尾剥离口径同 ParseWinCommand，白名单与 macOS isEnterCommand 逐字对齐。）

bool IsEnterCommand(std::string_view text) {
    std::string command = NormalizeCommandText(text);
    if (command.empty() || GraphemeCount(command) > kMaxCommandGraphemes) {
        return false;
    }
    for (const auto prefix : kPolitePrefixes) {
        if (StartsWith(command, prefix)) {
            command.erase(0, prefix.size());
            break;
        }
    }
    bool changed = true;
    while (changed) {
        changed = false;
        for (const auto particle : kTrailingParticles) {
            if (StripSuffix(&command, particle)) {
                changed = true;
                break;
            }
        }
    }
    // 白名单刻意收窄且必须整句命中：正常口述里带「回车/换行/发送」的句子照常上屏。
    // 「发送」是用户 2026-12-22 追加的别名：单独说「发送」也输出一次 Enter。
    constexpr std::string_view kEnterForms[] = {
        "回车", "回车键", "回车一下", "按回车", "按一下回车", "敲回车",
        "换行", "换行键", "换行一下", "按换行", "换一行", "换个行",
        "发送", "发送一下", "回车换行",
    };
    for (const auto form : kEnterForms) {
        if (command == form) return true;
    }
    return false;
}

// ============================ 公开 API：校验模式 ============================

VoiceEditVerifyMode VoiceEditVerifyModeFromName(std::string_view name,
                                                VoiceEditVerifyMode fallback) {
    if (name == "strict") return VoiceEditVerifyMode::kStrict;
    if (name == "auto") return VoiceEditVerifyMode::kAuto;
    if (name == "off") return VoiceEditVerifyMode::kOff;
    return fallback;
}

std::string_view VoiceEditVerifyModeName(VoiceEditVerifyMode mode) {
    switch (mode) {
        case VoiceEditVerifyMode::kStrict: return "strict";
        case VoiceEditVerifyMode::kAuto: return "auto";
        case VoiceEditVerifyMode::kOff: return "off";
    }
    return "auto";
}

VoiceEditDomainMode VoiceEditDomainModeFromName(std::string_view name,
                                                VoiceEditDomainMode fallback) {
    if (name == "whole_field") return VoiceEditDomainMode::kWholeField;
    if (name == "recent_first") return VoiceEditDomainMode::kRecentFirst;
    return fallback;
}

std::string_view VoiceEditDomainModeName(VoiceEditDomainMode mode) {
    switch (mode) {
        case VoiceEditDomainMode::kWholeField: return "whole_field";
        case VoiceEditDomainMode::kRecentFirst: return "recent_first";
    }
    return "whole_field";
}

std::string_view VoiceEditRejectReasonName(VoiceEditRejectReason reason) {
    switch (reason) {
        case VoiceEditRejectReason::kNone: return "none";
        case VoiceEditRejectReason::kEmptyTarget: return "empty_target";
        case VoiceEditRejectReason::kFieldUnreadable: return "field_unreadable";
        case VoiceEditRejectReason::kPasswordField: return "password_field";
        case VoiceEditRejectReason::kSelectionActive: return "selection_active";
        case VoiceEditRejectReason::kCaretNotAtEnd: return "caret_not_at_end";
        case VoiceEditRejectReason::kTextMismatch: return "text_mismatch";
        case VoiceEditRejectReason::kUnverifiedNotAllowed: return "unverified_not_allowed";
        case VoiceEditRejectReason::kNothingToDelete: return "nothing_to_delete";
        case VoiceEditRejectReason::kAnchorAmbiguous: return "anchor_ambiguous";
        case VoiceEditRejectReason::kCaretMoveFailed: return "caret_move_failed";
    }
    return "unknown";
}

// ============================ 公开 API：删除计划 ============================

namespace {

void RejectPlan(VoiceEditPlan* plan, VoiceEditRejectReason reason) {
    plan->ok = false;
    plan->reject_reason = reason;
}

struct DeleteAmount {
    int graphemes = 0;
    int sentences = 0;
};

// 删除量：chars = min(N, 可用 grapheme)；sentences = 最后 N 句的 grapheme 和；
// all = 全部（与 macOS VoiceEditPlanner.plan 的 targetChars 口径一致）。
DeleteAmount ComputeDeleteAmount(const VoiceEditCommand& command, std::string_view text) {
    const std::size_t total = GraphemeCount(text);
    if (command.action == VoiceEditAction::kDeleteAll) {
        return {static_cast<int>(total), 0};
    }
    if (command.action == VoiceEditAction::kDeleteLastChars) {
        const std::size_t want = command.count > 0 ? static_cast<std::size_t>(command.count) : 0;
        return {static_cast<int>(std::min(want, total)), 0};
    }
    const auto sentences = VoiceEditSentenceGraphemes(text);
    if (sentences.empty() || command.count <= 0) return {0, 0};
    const std::size_t take =
        std::min(static_cast<std::size_t>(command.count), sentences.size());
    std::size_t chars = 0;
    for (std::size_t i = sentences.size() - take; i < sentences.size(); ++i) {
        chars += sentences[i];
    }
    return {static_cast<int>(chars), static_cast<int>(take)};
}

}  // namespace

// 批次 2（交付 E）：上下文撤销短语白名单（现属 deleteAllForms 子集）——协调器
// 据此在原「删掉刚才整句」语义之前优先尝试还原上一次语音修改。归一化与解析同口径。
bool IsVoiceEditUndoPhrase(std::string_view text) {
    const std::string normalized = NormalizeCommandText(text);
    return normalized == "撤销" || normalized == "撤回" || normalized == "撤销刚才的" ||
           normalized == "撤回刚才的";
}

namespace {

std::string StripApprovalPoliteness(std::string_view text) {
    std::string command = NormalizeCommandText(text);
    if (command.empty()) return command;
    for (const auto prefix : kPolitePrefixes) {
        if (StartsWith(command, prefix)) {
            command.erase(0, prefix.size());
            break;
        }
    }
    bool changed = true;
    while (changed) {
        changed = false;
        for (const auto particle : kTrailingParticles) {
            if (StripSuffix(&command, particle)) {
                changed = true;
                break;
            }
        }
    }
    return command;
}

constexpr std::string_view kWholeFieldClearForms[] = {
    "删除全部", "删除全部内容", "全部删除", "全部删掉", "删除所有", "删除所有内容",
    "全部清空", "清空全部", "清空所有", "清空所有内容", "清空内容", "清空",
    "清除全部", "全部清除", "全部清掉", "清除所有内容", "删除全部文字",
};

bool AnyExactForm(std::string_view text, std::span<const std::string_view> forms) {
    for (const auto form : forms) {
        if (text == form) return true;
    }
    return false;
}

}  // namespace

bool IsWholeFieldClearPhrase(std::string_view text) {
    return AnyExactForm(StripApprovalPoliteness(text), kWholeFieldClearForms);
}

bool IsFieldClearConfirmPhrase(std::string_view text) {
    constexpr std::string_view kForms[] = {
        "确认", "确定", "确认删除", "确认删除全部", "确认清空", "确认清除",
        "是的", "是", "对",
    };
    return AnyExactForm(StripApprovalPoliteness(text), kForms);
}

bool IsFieldClearCancelPhrase(std::string_view text) {
    constexpr std::string_view kForms[] = {
        "取消", "取消删除", "算了", "不删了", "不要", "不用了",
    };
    return AnyExactForm(StripApprovalPoliteness(text), kForms);
}

// 选区删除资格（2026-12-10「鼠标选中的内容可以删除」）：字段可读 + 选区非空 +
// 非密码框 + 非只读控件。密码框由读取层直接短路（readable=false），此处再判一次
// 作纵深防御；只读控件上的退格可能触发导航等意外行为，一律不删。
bool VoiceEditSelectionDeleteEligible(const VoiceEditFieldState& field) {
    return field.readable && !field.selection_collapsed && !field.is_password &&
           !field.read_only;
}

// auto 盲删窗（2026-12-10 起默认关闭 = 不可验证一律拒绝）。>0 才开窗，
// 且注入后 elapsed_seconds（向下取整的秒）须落在窗内；<=0 恒关（含 elapsed=0）。
bool VoiceEditUnverifiedWindowOpen(int unverified_seconds, long long elapsed_seconds) {
    return unverified_seconds > 0 && elapsed_seconds <= unverified_seconds;
}

// 批次 2（交付 D）光标前降级计划：字段前缀 [0, caret) 上计算删除量——
//「删掉最后N个字」= 删光标前 N 个字（grapheme，clamp 到光标前可用字数，max_chars
// 纵深防御不变）；「删掉最后N句」= 尾句 grapheme 数对 field[0..<caret] 计算。
// 光标前无可删 → 按原定位失败码拒绝。返回计划的 new_remaining/new_pressed_enter
// 保持原值（注入记录不变）、caret_fallback=true。
VoiceEditPlan CaretFallbackPlan(std::string_view remaining_text, bool pressed_enter,
                                const VoiceEditCommand& command,
                                std::string_view field_text, std::size_t caret_utf16,
                                VoiceEditRejectReason fallback_failure) {
    VoiceEditPlan plan;
    plan.action = command.action;
    // 光标前前缀（UTF-16 偏移 → 字节偏移后切 UTF-8）。
    const auto byte_offset_at = [](std::string_view text,
                                   std::size_t target_utf16) -> std::size_t {
        std::size_t utf16_offset = 0;
        std::size_t pos = 0;
        while (pos < text.size()) {
            if (utf16_offset >= target_utf16) return pos;
            const auto decoded = utf8::DecodeUtf8(text, pos);
            utf16_offset += decoded.value <= 0xFFFF ? 1 : 2;
            pos += decoded.length;
        }
        return text.size();
    };
    const std::size_t clamped_caret = std::min(caret_utf16, Utf16Length(field_text));
    const std::string prefix(field_text.substr(
        0, byte_offset_at(field_text, clamped_caret)));
    int graphemes = 0;
    int sentences = 0;
    if (command.action == VoiceEditAction::kDeleteLastChars) {
        const auto spans = SplitGraphemes(prefix);
        graphemes = static_cast<int>(
            std::min<std::size_t>(spans.size(), static_cast<std::size_t>(command.count)));
    } else {
        // 句：对前缀算尾句 grapheme 数。
        const auto sentence_counts = VoiceEditSentenceGraphemes(prefix);
        int take = std::min<std::size_t>(sentence_counts.size(),
                                         static_cast<std::size_t>(command.count));
        for (int i = static_cast<int>(sentence_counts.size()) - take;
             i < static_cast<int>(sentence_counts.size()); ++i) {
            graphemes += static_cast<int>(sentence_counts[static_cast<std::size_t>(i)]);
        }
        sentences = take;
    }
    if (graphemes <= 0) {
        RejectPlan(&plan, fallback_failure);
        return plan;
    }
    plan.ok = true;
    plan.delete_graphemes = graphemes;
    plan.deleted_sentences = sentences;
    plan.delete_newline = false;
    plan.backspace_count = graphemes;
    plan.new_remaining_text = std::string(remaining_text);  // 注入记录不变
    plan.new_pressed_enter = pressed_enter;
    plan.verified = true;
    plan.anchor_end_utf16 = clamped_caret;
    plan.needs_caret_move = false;
    plan.caret_fallback = true;
    return plan;
}

VoiceEditPlan PlanVoiceEdit(std::string_view remaining_text, bool pressed_enter,
                            const VoiceEditCommand& command,
                            const VoiceEditFieldState& field,
                            VoiceEditVerifyMode verify_mode,
                            bool unverified_allowed,
                            bool field_scope_enabled) {
    VoiceEditPlan plan;
    plan.action = command.action;
    // 行尾归一化：UIA TextPattern 用 \r 作段分隔，记录里的 auto_enter 换行是 \n。
    const std::string remaining = NormalizeVoiceEditLineBreaks(remaining_text);
    if (remaining.empty()) {
        RejectPlan(&plan, VoiceEditRejectReason::kEmptyTarget);
        return plan;
    }
    // 密码框：任何 verify_mode 都不执行（Doc §6.4 / §1.5；Windows UIA IsPassword 能力）。
    if (field.is_password) {
        RejectPlan(&plan, VoiceEditRejectReason::kPasswordField);
        return plan;
    }
    // off：不校验 L1，直接按 remainingText 估算（Doc §6.5）。
    if (verify_mode == VoiceEditVerifyMode::kOff) {
        const DeleteAmount amount = ComputeDeleteAmount(command, remaining);
        if (amount.graphemes <= 0) {
            RejectPlan(&plan, VoiceEditRejectReason::kEmptyTarget);
            return plan;
        }
        const int newline_count = pressed_enter ? 1 : 0;
        plan.ok = true;
        plan.delete_graphemes = amount.graphemes;
        plan.deleted_sentences = amount.sentences;
        plan.delete_newline = newline_count > 0;
        plan.backspace_count = amount.graphemes + newline_count;
        plan.new_remaining_text =
            DropLastGraphemes(remaining, static_cast<std::size_t>(amount.graphemes));
        plan.new_pressed_enter = false;
        plan.verified = false;
        return plan;
    }
    const bool verified_capable = field.readable;
    if (!verified_capable) {
        if (verify_mode == VoiceEditVerifyMode::kStrict) {
            RejectPlan(&plan, VoiceEditRejectReason::kFieldUnreadable);
            return plan;
        }
        // auto 不可验证：只在 unverified 时间窗内盲删（Doc §6.5）。
        if (!unverified_allowed) {
            RejectPlan(&plan, VoiceEditRejectReason::kUnverifiedNotAllowed);
            return plan;
        }
        const DeleteAmount amount = ComputeDeleteAmount(command, remaining);
        if (amount.graphemes <= 0) {
            RejectPlan(&plan, VoiceEditRejectReason::kEmptyTarget);
            return plan;
        }
        const int newline_count = pressed_enter ? 1 : 0;
        plan.ok = true;
        plan.delete_graphemes = amount.graphemes;
        plan.deleted_sentences = amount.sentences;
        plan.delete_newline = newline_count > 0;
        plan.backspace_count = amount.graphemes + newline_count;
        plan.new_remaining_text =
            DropLastGraphemes(remaining, static_cast<std::size_t>(amount.graphemes));
        plan.new_pressed_enter = false;
        plan.verified = false;
        return plan;
    }
    // ---- 可验证分支：字段内多级锚定（批次 1；旧 caret_at_end 门槛与最长前缀
    // 容错已移除——零容错，宁拒勿错）----
    if (!field.selection_collapsed) {
        RejectPlan(&plan, VoiceEditRejectReason::kSelectionActive);
        return plan;
    }
    const std::string field_body = NormalizeVoiceEditLineBreaks(field.tail_text);
    // anchored = remaining（+ 已记录换行）；P1a/P1b/P1c/P2 判定顺序固定。
    const std::string anchored = pressed_enter ? remaining + "\n" : remaining;
    const auto anchor_result =
        LocateVoiceEditAnchor(field_body, field.caret_tail_utf16,
                              field.selection_collapsed ? 0 : 1, anchored,
                              /*anchored_has_recorded_newline=*/pressed_enter);
    if (!anchor_result.ok) {
        const VoiceEditRejectReason anchor_code =
            anchor_result.failure == VoiceEditAnchorFailure::kAnchorAmbiguous
                ? VoiceEditRejectReason::kAnchorAmbiguous
                : VoiceEditRejectReason::kTextMismatch;
        // 批次 2（交付 D）：定位失败且选区折叠且 field_scope 开 → 降级为删光标前
        // N 字/句（deleteAll 不降级——不知道该删什么）。降级计划 anchor_end =
        // 光标、needs_caret_move=false、注入记录不变（new_remaining/enter 保持原值）。
        if (field_scope_enabled && field.selection_collapsed &&
            field.caret_tail_utf16 != kCaretOutsideTail &&
            (command.action == VoiceEditAction::kDeleteLastChars ||
             command.action == VoiceEditAction::kDeleteLastSentences)) {
            const auto fallback =
                CaretFallbackPlan(remaining, pressed_enter, command, field_body,
                                  field.caret_tail_utf16, anchor_code);
            if (fallback.ok) return fallback;
        }
        RejectPlan(&plan, anchor_code);
        return plan;
    }
    // 已记录换行以「锚段实际覆盖 remaining+1」判定（P1c 裸回落 = 用户已手删换行）。
    const std::size_t remaining_utf16 = Utf16Length(remaining);
    const bool newline_present =
        pressed_enter && anchor_result.anchor.anchor_end - anchor_result.anchor.anchor_start ==
                             remaining_utf16 + 1;
    // 零容错：effective 恒为完整 remaining。
    const std::string_view effective(remaining);
    const DeleteAmount amount = ComputeDeleteAmount(command, effective);
    // 不越过注入边界：N 永远 clamp 到 effective 的 grapheme 数；无可删内容 → 拒绝
    //（与 macOS plan 的 deleteChars > 0 守卫一致，不单独为换行发退格）。
    if (amount.graphemes <= 0) {
        RejectPlan(&plan, VoiceEditRejectReason::kTextMismatch);
        return plan;
    }
    const int newline_count = newline_present ? 1 : 0;
    plan.ok = true;
    plan.delete_graphemes = amount.graphemes;
    plan.deleted_sentences = amount.sentences;
    plan.delete_newline = newline_count > 0;
    plan.backspace_count = amount.graphemes + newline_count;
    plan.new_remaining_text =
        DropLastGraphemes(effective, static_cast<std::size_t>(amount.graphemes));
    // 可验证分支：字段里没有尾随换行（或本次已删），记录一律置 false，防止之后降级
    // 到 unverified 时重复多发退格（比方案伪码更保守，与 macOS 一致）。
    plan.new_pressed_enter = false;
    plan.verified = true;
    plan.anchor_end_utf16 = anchor_result.anchor.anchor_end;
    // 光标是否已在锚点：读得到偏移直接比；读不到（旧 UIA 无偏移）用 caret_at_end
    // 兜底（caret 在文档末尾 且 锚点也在尾部窗口末尾 ⇒ 二者重合，无需移动——与
    // 批次 1 之前的「caret==末尾 即放行」语义一致，回归底线）。
    const bool caret_at_anchor =
        field.caret_tail_utf16 != kCaretOutsideTail
            ? field.caret_tail_utf16 == anchor_result.anchor.anchor_end
            : (field.caret_at_end && anchor_result.anchor.anchor_end == field.tail_utf16_length);
    plan.needs_caret_move = !caret_at_anchor;
    return plan;
}

namespace {

std::size_t ByteOffsetAtUtf16(std::string_view text, std::size_t target_utf16) {
    std::size_t utf16_offset = 0;
    std::size_t pos = 0;
    while (pos < text.size()) {
        if (utf16_offset >= target_utf16) return pos;
        const auto decoded = DecodeUtf8(text, pos);
        utf16_offset += decoded.value <= 0xFFFF ? 1 : 2;
        pos += decoded.length;
    }
    return text.size();
}

std::string RemoveFirstGraphemes(std::string_view text, std::size_t count) {
    const auto spans = SplitGraphemes(text);
    if (count >= spans.size()) return {};
    return std::string(text.substr(spans[count].offset));
}

int TrailingSentenceGraphemeCount(std::string_view text, int sentences) {
    const auto counts = VoiceEditSentenceGraphemes(text);
    const std::size_t take = std::min(counts.size(), static_cast<std::size_t>(std::max(0, sentences)));
    int total = 0;
    for (std::size_t i = counts.size() - take; i < counts.size(); ++i) {
        total += static_cast<int>(counts[i]);
    }
    return total;
}

}  // namespace

std::optional<VoiceEditFieldScopePlan> PlanVoiceEditFieldScope(
    const VoiceEditCommand& command, std::string_view field_text,
    std::size_t caret_utf16, int max_chars) {
    const std::size_t clamped = std::min(caret_utf16, Utf16Length(field_text));
    const std::size_t boundary = ByteOffsetAtUtf16(field_text, clamped);
    const std::string prefix(field_text.substr(0, boundary));
    const std::string suffix(field_text.substr(boundary));
    const int cap = std::max(1, max_chars);
    VoiceEditFieldScopePlan plan;
    plan.action = command.action;
    switch (command.action) {
        case VoiceEditAction::kDeleteLastChars: {
            const int take = std::min(std::min(std::max(0, command.count), cap),
                                      static_cast<int>(GraphemeCount(prefix)));
            if (take <= 0) return std::nullopt;
            plan.char_count = take;
            plan.backspace_count = take;
            plan.new_field_text = DropLastGraphemes(prefix, take) + suffix;
            return plan;
        }
        case VoiceEditAction::kDeleteLastSentences: {
            const int take = TrailingSentenceGraphemeCount(prefix, command.count);
            if (take <= 0) return std::nullopt;
            plan.char_count = take;
            plan.backspace_count = take;
            plan.new_field_text = DropLastGraphemes(prefix, take) + suffix;
            return plan;
        }
        case VoiceEditAction::kDeleteFirstSentences: {
            const int take = static_cast<int>(
                LeadingSentenceGraphemeCount(field_text, command.count));
            if (take <= 0) return std::nullopt;
            plan.char_count = take;
            plan.backspace_count = 0;
            plan.new_field_text = RemoveFirstGraphemes(field_text, take);
            return plan;
        }
        case VoiceEditAction::kDeleteAll:
            return std::nullopt;
    }
    return std::nullopt;
}

// ======================== 光标结构化删除 ========================

namespace {

struct CaretIndexEntry {
    std::size_t utf16_offset = 0;
    std::size_t utf16_length = 1;
    char32_t value = 0;
    bool sentence_end = false;
};

bool IsSentenceEndPunctuation(char32_t cp) {
    return cp == U'。' || cp == U'！' || cp == U'？' || cp == U'；' || cp == U'.' ||
           cp == U'!' || cp == U'?' || cp == U';' || cp == U'…';
}

bool IsAsciiDigit(char32_t cp) { return cp >= U'0' && cp <= U'9'; }

bool IsAsciiLetter(char32_t cp) {
    return (cp >= U'a' && cp <= U'z') || (cp >= U'A' && cp <= U'Z');
}

// 常见英文缩写（'.' 前最后一个词）：Mr./Mrs./Ms./Dr./Prof./Sr./Jr./St./vs./etc.
bool IsCommonAbbreviation(const std::vector<CaretIndexEntry>& index,
                          std::size_t dot_index) {
    if (dot_index == 0) return false;
    std::size_t begin = dot_index;
    while (begin > 0 && IsAsciiLetter(index[begin - 1].value)) --begin;
    if (begin == dot_index) return false;  // '.' 前不是字母
    std::string word;
    for (std::size_t i = begin; i < dot_index; ++i) {
        word.push_back(static_cast<char>(index[i].value));
    }
    std::string lower;
    lower.reserve(word.size());
    for (const char c : word) {
        lower.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
    }
    static constexpr std::string_view kAbbreviations[] = {
        "mr", "mrs", "ms", "dr", "prof", "sr", "jr", "st", "vs", "etc",
    };
    for (const auto abbreviation : kAbbreviations) {
        if (lower == abbreviation) return true;
    }
    return false;
}

// 句末标点是否真正的句子边界（规则增强）：
//   '.'：前后都是数字（小数点）→ 否；前是常见缩写 → 否；否则是；
//   '…'：连续 ≥2 个时只有最后一个算边界；单个不算；
//   其余（。！？；!?;）→ 是。
bool IsSentenceBoundary(const std::vector<CaretIndexEntry>& index, std::size_t i) {
    if (!index[i].sentence_end) return false;
    const char32_t cp = index[i].value;
    if (cp == U'.') {
        const bool prev_digit = i > 0 && IsAsciiDigit(index[i - 1].value);
        const bool next_digit = i + 1 < index.size() && IsAsciiDigit(index[i + 1].value);
        if (prev_digit && next_digit) return false;  // 3.14
        if (IsCommonAbbreviation(index, i)) return false;  // Mr.
        return true;
    }
    if (cp == U'…') {
        if (i + 1 < index.size() && index[i + 1].value == U'…') return false;  // 中间
        return i > 0 && index[i - 1].value == U'…';  // 最后一个 '…' 才是边界
    }
    return true;
}

// 码点索引（UTF-16 偏移 + 长度 + 值 + 是否句末标点）。
std::vector<CaretIndexEntry> BuildCaretIndex(std::string_view text) {
    std::vector<CaretIndexEntry> index;
    std::size_t utf16 = 0;
    std::size_t pos = 0;
    while (pos < text.size()) {
        const auto cp = DecodeUtf8(text, pos);
        CaretIndexEntry entry;
        entry.utf16_offset = utf16;
        entry.utf16_length = cp.value > 0xFFFF ? 2 : 1;
        entry.value = cp.value;
        entry.sentence_end = IsSentenceEndPunctuation(cp.value);
        index.push_back(entry);
        utf16 += entry.utf16_length;
        pos += cp.length;
    }
    return index;
}

std::size_t TotalUtf16(const std::vector<CaretIndexEntry>& index) {
    return index.empty() ? 0 : index.back().utf16_offset + index.back().utf16_length;
}

// 光标（UTF-16 偏移）落在的码点下标；光标在末尾返回 index.size()。
std::size_t CaretCodePointIndex(const std::vector<CaretIndexEntry>& index,
                                std::size_t total_utf16, std::size_t caret_utf16) {
    if (caret_utf16 > total_utf16) return index.size();
    for (std::size_t i = 0; i < index.size(); ++i) {
        if (caret_utf16 < index[i].utf16_offset + index[i].utf16_length) return i;
    }
    return index.size();
}

// UTF-16 偏移 → 字节偏移（越界置 *found=false）。
std::size_t ByteOffsetForUtf16(std::string_view text, std::size_t target_utf16,
                               bool* found) {
    *found = false;
    std::size_t utf16 = 0;
    std::size_t pos = 0;
    while (pos <= text.size()) {
        if (utf16 == target_utf16) {
            *found = true;
            return pos;
        }
        if (pos == text.size()) break;
        const auto cp = DecodeUtf8(text, pos);
        utf16 += cp.value > 0xFFFF ? 2 : 1;
        pos += cp.length;
    }
    return text.size();
}

// 行表：[start_byte, end_byte)（不含 \n）。
std::vector<std::pair<std::size_t, std::size_t>> BuildLineTable(std::string_view text) {
    std::vector<std::pair<std::size_t, std::size_t>> lines;
    std::size_t line_start = 0;
    for (std::size_t i = 0; i <= text.size(); ++i) {
        if (i == text.size() || text[i] == '\n') {
            lines.emplace_back(line_start, i);
            line_start = i + 1;
        }
    }
    return lines;
}

std::size_t CaretLineIndex(const std::vector<std::pair<std::size_t, std::size_t>>& lines,
                           std::size_t caret_byte) {
    for (std::size_t i = 0; i < lines.size(); ++i) {
        if (caret_byte >= lines[i].first && caret_byte <= lines[i].second) return i;
    }
    return lines.empty() ? 0 : lines.size() - 1;
}

}  // namespace

std::optional<VoiceEditCaretDeleteKind> ParseCaretDeleteCommand(std::string_view text) {
    const std::string command = NormalizeCommandText(text);
    if (command.empty()) return std::nullopt;
    static constexpr std::string_view kSentenceForms[] = {
        "删掉这句话", "删除这句话", "删掉这一句", "删除这一句",
        "删掉这句",   "这一句删掉", "这句话删掉",
    };
    static constexpr std::string_view kParagraphForms[] = {
        "删掉这一段", "删除这一段", "删掉这段", "这一段删掉", "这段删掉",
    };
    static constexpr std::string_view kLineForms[] = {
        "删掉这一行", "删除这一行", "删掉这行", "这一行删掉", "这行删掉",
    };
    for (const auto form : kSentenceForms) {
        if (command == form) return VoiceEditCaretDeleteKind::kSentence;
    }
    for (const auto form : kParagraphForms) {
        if (command == form) return VoiceEditCaretDeleteKind::kParagraph;
    }
    for (const auto form : kLineForms) {
        if (command == form) return VoiceEditCaretDeleteKind::kLine;
    }
    return std::nullopt;
}

VoiceEditTextRange FindSentenceAtCaret(std::string_view text, std::size_t caret_utf16) {
    VoiceEditTextRange range;
    if (text.empty()) return range;
    const auto index = BuildCaretIndex(text);
    const std::size_t total_utf16 = TotalUtf16(index);
    if (caret_utf16 > total_utf16) return range;
    const std::size_t caret_index =
        CaretCodePointIndex(index, total_utf16, caret_utf16);
    // 句首：光标之前最近的句末标点（含其位置之后）。
    std::size_t start_utf16 = 0;
    for (std::size_t i = caret_index; i > 0; --i) {
        if (IsSentenceBoundary(index, i - 1)) {
            start_utf16 = index[i - 1].utf16_offset + index[i - 1].utf16_length;
            break;
        }
    }
    // 句尾：从光标所在字符起第一个句末标点（含标点；无则到末尾）。
    std::size_t end_utf16 = total_utf16;
    for (std::size_t i = caret_index; i < index.size(); ++i) {
        if (IsSentenceBoundary(index, i)) {
            end_utf16 = index[i].utf16_offset + index[i].utf16_length;
            break;
        }
    }
    // 光标停在句末标点之后（start == end，下一句为空）→ 回退删上一句：
    // 以当前 start 为「上一句结尾」，再向前找上一个边界作为句首。
    if (start_utf16 >= end_utf16 && start_utf16 > 0) {
        std::size_t prev_start = 0;
        for (std::size_t i = 0; i < index.size(); ++i) {
            const std::size_t boundary_end =
                index[i].utf16_offset + index[i].utf16_length;
            if (boundary_end != start_utf16) continue;
            for (std::size_t j = i; j > 0; --j) {
                if (IsSentenceBoundary(index, j - 1)) {
                    prev_start = index[j - 1].utf16_offset + index[j - 1].utf16_length;
                    break;
                }
            }
            break;
        }
        if (prev_start < start_utf16) {
            range.start_utf16 = prev_start;
            range.end_utf16 = start_utf16;
            range.valid = true;
        }
        return range;
    }
    if (start_utf16 >= end_utf16) return range;
    range.start_utf16 = start_utf16;
    range.end_utf16 = end_utf16;
    range.valid = true;
    return range;
}

VoiceEditTextRange FindParagraphAtCaret(std::string_view text, std::size_t caret_utf16) {
    VoiceEditTextRange range;
    if (text.empty()) return range;
    bool found = false;
    const std::size_t caret_byte = ByteOffsetForUtf16(text, caret_utf16, &found);
    if (!found) return range;
    const auto lines = BuildLineTable(text);
    const std::size_t caret_line = CaretLineIndex(lines, caret_byte);
    // 段首：向前跳过非空行，遇到空行（或首行）止。
    std::size_t first = caret_line;
    while (first > 0 && lines[first - 1].first != lines[first - 1].second) --first;
    // 段尾：向后跳过非空行，遇到空行（或末行）止。
    std::size_t last = caret_line;
    while (last + 1 < lines.size() && lines[last + 1].first != lines[last + 1].second) {
        ++last;
    }
    range.start_utf16 = Utf16Length(text.substr(0, lines[first].first));
    range.end_utf16 = Utf16Length(text.substr(0, lines[last].second));
    range.valid = range.start_utf16 < range.end_utf16;
    return range;
}

VoiceEditTextRange FindLineAtCaret(std::string_view text, std::size_t caret_utf16) {
    VoiceEditTextRange range;
    if (text.empty()) return range;
    bool found = false;
    const std::size_t caret_byte = ByteOffsetForUtf16(text, caret_utf16, &found);
    if (!found) return range;
    const auto lines = BuildLineTable(text);
    const std::size_t caret_line = CaretLineIndex(lines, caret_byte);
    // 行尾含 \n（决策：吃掉行尾换行）；最后一行无 \n 则到末尾。
    const std::size_t line_end_byte = lines[caret_line].second;
    const std::size_t end_byte =
        line_end_byte < text.size() && text[line_end_byte] == '\n' ? line_end_byte + 1
                                                                   : line_end_byte;
    range.start_utf16 = Utf16Length(text.substr(0, lines[caret_line].first));
    range.end_utf16 = Utf16Length(text.substr(0, end_byte));
    range.valid = range.start_utf16 < range.end_utf16;
    return range;
}

// ======================== UIA 光标测量换算 ========================
// 只做算术：负数（RichEditD2DPT 对 INT_MAX 的内部溢出返回值）与越界一律判
// 不可得，避免无符号下溢成巨大偏移后误定位。

std::optional<std::size_t> VoiceEditCaretAbsolute(std::size_t doc_length_utf16,
                                                  int caret_to_end_utf16) {
    if (caret_to_end_utf16 < 0) return std::nullopt;
    const std::size_t to_end = static_cast<std::size_t>(caret_to_end_utf16);
    if (to_end > doc_length_utf16) return std::nullopt;
    return doc_length_utf16 - to_end;
}

std::size_t VoiceEditCaretInTail(std::size_t tail_length_utf16,
                                 int caret_to_end_utf16) {
    if (caret_to_end_utf16 < 0) return kCaretOutsideTail;
    const std::size_t to_end = static_cast<std::size_t>(caret_to_end_utf16);
    if (to_end > tail_length_utf16) return kCaretOutsideTail;
    return tail_length_utf16 - to_end;
}

}  // namespace voicestick
