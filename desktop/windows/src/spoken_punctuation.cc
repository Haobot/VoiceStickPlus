// 标点独词输入：整轮 ASR final 只说了标点名（如“逗号”）时直接产出符号
// 本身（“，”）。纯逻辑、无 Win32 依赖；与 macOS SpokenPunctuation.swift
// 同表同语义（判定向量见 core_tests_spoken_punctuation.cc）。
#include "spoken_punctuation.h"

#include <cctype>
#include <cstdint>
#include <utility>
#include <vector>

namespace voicestick {
namespace {

// ---- UTF-8 码点工具（风格对齐 text_refiner.cc 的手写解码）----

std::uint32_t DecodeCodepoint(const std::string& s, std::size_t& i) {
    const auto lead = static_cast<unsigned char>(s[i]);
    if (lead < 0x80) {
        ++i;
        return lead;
    }
    std::size_t len = 1;
    std::uint32_t cp = lead;
    if ((lead & 0xe0) == 0xc0) {
        len = 2;
        cp = lead & 0x1f;
    } else if ((lead & 0xf0) == 0xe0) {
        len = 3;
        cp = lead & 0x0f;
    } else if ((lead & 0xf8) == 0xf0) {
        len = 4;
        cp = lead & 0x07;
    }
    for (std::size_t k = 1; k < len && i + k < s.size(); ++k) {
        const auto b = static_cast<unsigned char>(s[i + k]);
        if ((b & 0xc0) != 0x80) {  // 非法序列按单字节吞掉，避免越界
            ++i;
            return lead;
        }
        cp = (cp << 6) | (b & 0x3f);
    }
    i += len;
    return cp;
}

void AppendCodepoint(std::string& out, std::uint32_t cp) {
    if (cp < 0x80) {
        out.push_back(static_cast<char>(cp));
    } else if (cp < 0x800) {
        out.push_back(static_cast<char>(0xc0 | (cp >> 6)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3f)));
    } else if (cp < 0x10000) {
        out.push_back(static_cast<char>(0xe0 | (cp >> 12)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3f)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3f)));
    } else {
        out.push_back(static_cast<char>(0xf0 | (cp >> 18)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3f)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3f)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3f)));
    }
}

// ---- 首尾噪声字符（空白另算）----
// ASR 常在词后补“。”；波浪号 〜～ 在 Unicode 分类里是符号不是标点，须
// 显式列入。与 macOS SpokenPunctuation.edgeNoiseScalars 同集合。

// 空白判定与 macOS scalar.properties.isWhitespace（Unicode White_Space）对齐：
// ASCII 空白 + 0085/00A0/1680/2000-200A/2028/2029/202F/205F/3000。
// 旧实现只覆盖 ASCII + 2000-200F：U+3000 表意空格、NBSP 等漏剥曾造成双端
// 判定分叉（「分号　」macOS 命中、Windows 直通）；200B-200F 非 White_Space，
// 为与 macOS 严格同集合不再视为噪声。
bool IsUnicodeWhitespace(std::uint32_t cp) {
    if (cp < 0x80) return std::isspace(static_cast<int>(cp)) != 0;
    switch (cp) {
        case 0x0085: case 0x00A0: case 0x1680:  // NEL NBSP Ogham
        case 0x2028: case 0x2029:               // LS PS
        case 0x202F: case 0x205F: case 0x3000:  // NNBSP MMSP 表意空格
            return true;
        default:
            return cp >= 0x2000 && cp <= 0x200A;  // quad..hair space
    }
}

bool IsEdgeNoise(std::uint32_t cp) {
    switch (cp) {
        // ASCII 标点
        case '.': case ',': case '!': case '?': case ';': case ':':
        case '(': case ')': case '"': case '\'': case '~':
            return true;
        // CJK 标点
        case 0x3001: case 0x3002:  // 、 。
        case 0xff01: case 0xff0c:  // ！ ，
        case 0xff1a: case 0xff1b:  // ： ；
        case 0xff1f:               // ？
        case 0xff08: case 0xff09:  // （ ）
        case 0x3008: case 0x3009:  // 〈 〉
        case 0x300a: case 0x300b:  // 《 》
        case 0x3010: case 0x3011:  // 【 】
        case 0x2018: case 0x2019:  // ‘ ’
        case 0x201c: case 0x201d:  // “ ”
        case 0x00b7:               // ·
        case 0x2026:               // …
        case 0x2014: case 0x2013:  // — –
        case 0xff5e: case 0x301c:  // ～ 〜
            return true;
        default:
            return IsUnicodeWhitespace(cp);
    }
}

// ---- 标点名 → 符号 ----
// 成对符号收“左/右”显式说法；裸“引号”“双引号”“单引号”“括号”“书名号”
// 映射为整对符号（注入后光标回移一格落到对中间，见
// IsSpokenPunctuationPairSymbol）。英文标点名不收（ASR 为中文引擎）。
// 与 macOS symbolsByName 同表。

struct SpokenPunctuationEntry {
    std::string_view name;
    std::string_view symbol;
};

constexpr SpokenPunctuationEntry kSpokenPunctuationTable[] = {
    {"逗号", "，"},   {"逗点", "，"},
    {"句号", "。"},   {"句点", "。"},
    {"问号", "？"},
    {"叹号", "！"},   {"感叹号", "！"}, {"惊叹号", "！"},
    {"顿号", "、"},
    {"冒号", "："},
    {"分号", "；"},
    {"省略号", "……"},
    {"破折号", "——"},
    {"波浪号", "～"},
    {"间隔号", "·"},
    {"左引号", "“"},  {"左双引号", "“"},
    {"右引号", "”"},  {"右双引号", "”"},
    {"左单引号", "‘"},
    {"右单引号", "’"},
    {"左括号", "（"},
    {"右括号", "）"},
    {"左书名号", "《"},
    {"右书名号", "》"},
    // 裸词 → 成对符号（2026-12-18 用户拍板，F1/F12）：独词场景裸说方向词
    // 几乎必然想要符号，原样注入中文词被报「书名号没法直接输入」。2026-12-18
    // 基线采样实测 5 个裸词 ASR 全部识别正确、只差映射层。精确查表先于
    // 同音归一，显式「左/右」说法优先级不变。
    {"书名号", "《》"}, {"引号", "“”"},
    {"双引号", "“”"},  {"单引号", "‘’"},
    {"括号", "（）"},
    // 数学/技术符号名（2026-12-18 晚真人首测反馈：百分号/等于号/圆括号/
    // 方括号/大括号全部原样注入中文词——表缺这些名字；连带补同场景最小
    // 集 加/减/乘/除/大于/小于，避免下一轮同场景再缺）。方括号/大括号取
    // ASCII 形（[] {}，代码与数学惯例）；圆括号与「括号」同取全角（）。
    // 与 macOS symbolsByName 同表。
    {"百分号", "%"},
    {"等号", "="},  {"等于号", "="},
    {"圆括号", "（）"},
    {"方括号", "[]"},
    {"大括号", "{}"},
    {"加号", "+"},  {"减号", "-"},
    {"乘号", "×"},  {"除号", "÷"},
    {"大于号", ">"}, {"小于号", "<"},
    // 空格（2026-12-10 用户需求 F12「空格」）：整轮只说「空格」→ 产出一个半角空格。
    // 与「逗号」同取舍：句中出现的「空格」不转（非独词直通）。
    {"空格", " "},
};

// 成对符号集合（裸词映射的产物）：注入后需把光标回移一格落到对中间
//（complete_pending_paste 处理）。省略号「……」是既有多字符符号、非成对
// 结构，不在此列。与 macOS SpokenPunctuation.pairSymbols 同集合。
constexpr std::string_view kPairSymbols[] = {"《》", "“”", "‘’", "（）", "[]", "{}"};

// 首字同音归一（只作用于标点名候选的首字；与 macOS SpokenPunctuation.swift
// firstCharHomophones 同集合）。归一后候选必须仍恰好是一个表内标点名，
// 否则直通——「豆沙包」归一成「逗沙包」不在表里，不受影响。采样证据
//（scripts/e2e_test/probe_spoken_punctuation.py，TTS 回放）：
// - 2026-12-10：「左括号」→「做括号」、「左书名号」→「做书名号」（方向词）
// - 2026-12-18 基线：「逗点」→「豆点」（腾讯）、「句点」→「据点」（双端，
//   精确同音 dòu/jù）——非方向词的同音误听，一并收录。
// - 2026-12-18 晚真人首测热词复采：「乘号」→「称号」（chēng/chéng 声调漂移，
//   同「做/左」类别；热词未兜住）。归一后必须成表内名，只有独词「称号」
//   会被改写成乘号——与「豆点」同风险取舍。
// 非同音误听不收（如火山「逗点」→「六点」）：六/逗不同音且「六点」是
// 常用词，归一会把「六点」独词误杀成逗号。
std::uint32_t NormalizeFirstCharHomophone(std::uint32_t cp) {
    switch (cp) {
        // 左 (zuǒ)：做/佐/座/昨
        case 0x505A: case 0x4F50: case 0x5EA7: case 0x662A:
            return 0x5DE6;
        // 右 (yòu)：又/佑/幼/柚
        case 0x53C8: case 0x4F51: case 0x5E7C: case 0x67DA:
            return 0x53F3;
        // 逗 (dòu)：豆
        case 0x8C46:
            return 0x9017;
        // 句 (jù)：据
        case 0x636E:
            return 0x53E5;
        // 乘 (chéng)：称
        case 0x79F0:
            return 0x4E58;
        default:
            return cp;
    }
}

// 整词近音别名（仅整轮独词精确命中才生效；首字归一兜不住的采样实证，
// 2026-12-18 晚真人复测）：「乘号」6 次尝试全被 Hy-ASR 听成人名——
// 陈浩×3 / 程浩（chéng hào 与乘号完全同音）/ 陈宇浩（中间多字，逐字
// 归一也救不了）；「小于号」首试听成「小雨后」；「除号」首试丢尾字成
// 「除」。词表热词（weight 10）实测拦不住这批漂移，必须映射层兜。
// 取舍：独词孤立说人名「陈浩/程浩」会被改写成 ×——带上下文（「陈浩
// 你好」）不受影响；只收采样实证写法，不做生成式推测（误写形式不可
// 枚举，backlog F1）。与 macOS variantAliases 同表。
struct VariantAliasEntry {
    std::string_view variant;
    std::string_view name;  // 目标标点名（再查 kSpokenPunctuationTable 取符号）
};

constexpr VariantAliasEntry kVariantAliases[] = {
    {"陈浩", "乘号"}, {"程浩", "乘号"}, {"陈宇浩", "乘号"},
    {"小雨后", "小于号"}, {"除", "除号"},
};

} // namespace

std::optional<std::string> SpokenPunctuationOnlySymbol(std::string_view text) {
    const std::string s(text);
    std::vector<std::uint32_t> cps;
    cps.reserve(s.size());
    for (std::size_t i = 0; i < s.size();) {
        cps.push_back(DecodeCodepoint(s, i));
    }
    std::size_t start = 0;
    std::size_t end = cps.size();
    while (start < end && IsEdgeNoise(cps[start])) ++start;
    while (end > start && IsEdgeNoise(cps[end - 1])) --end;
    if (start >= end) return std::nullopt;
    std::string name;
    for (std::size_t i = start; i < end; ++i) {
        AppendCodepoint(name, cps[i]);
    }
    for (const auto& entry : kSpokenPunctuationTable) {
        if (name == entry.name) return std::string(entry.symbol);
    }
    // 同音归一后重试（仅首字；见 NormalizeFirstCharHomophone 注释）：候选整体必须
    // 归一后仍恰好是一个标点名，句中出现的同音字不会被改写。
    const std::uint32_t normalized_first = NormalizeFirstCharHomophone(cps[start]);
    if (normalized_first != cps[start]) {
        std::string normalized;
        AppendCodepoint(normalized, normalized_first);
        for (std::size_t i = start + 1; i < end; ++i) AppendCodepoint(normalized, cps[i]);
        for (const auto& entry : kSpokenPunctuationTable) {
            if (normalized == entry.name) return std::string(entry.symbol);
        }
    }
    // 整词近音别名重试（采样实证，见 kVariantAliases 注释）：整轮恰好命中
    // 别名才改写，别名目标必须仍是表内标点名。
    for (const auto& alias : kVariantAliases) {
        if (name != alias.variant) continue;
        for (const auto& entry : kSpokenPunctuationTable) {
            if (alias.name == entry.name) return std::string(entry.symbol);
        }
    }
    return std::nullopt;
}

bool IsSpokenPunctuationPairSymbol(std::string_view text) {
    for (const auto& pair : kPairSymbols) {
        if (text == pair) return true;
    }
    return false;
}

const std::vector<std::string>& SpokenPunctuationAllNames() {
    static const std::vector<std::string> names = [] {
        std::vector<std::string> out;
        out.reserve(std::size(kSpokenPunctuationTable));
        for (const auto& entry : kSpokenPunctuationTable) {
            out.emplace_back(entry.name);
        }
        return out;
    }();
    return names;
}

} // namespace voicestick
