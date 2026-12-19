// 标点独词输入批（spoken_punctuation.{h,cc} + punctuation_hotwords.{h,cc}，
// 双端同向量——macOS Tests/VoiceStickTests/SpokenPunctuationTests.swift 与
// PunctuationHotwordsTests.swift 钉同一组期望值）。
#include "test_suites.h"

#include "punctuation_hotwords.h"
#include "spoken_punctuation.h"

#include <cassert>
#include <optional>
#include <string>
#include <vector>

using voicestick::IsSpokenPunctuationPairSymbol;
using voicestick::LayeredPunctuationHotwords;
using voicestick::PunctuationHotwordNames;
using voicestick::SpokenPunctuationAllNames;
using voicestick::SpokenPunctuationOnlySymbol;

namespace {

void ExpectSymbol(const char* text, const char* symbol) {
    const auto got = SpokenPunctuationOnlySymbol(text);
    assert(got.has_value());
    assert(*got == symbol);
}

void ExpectPassthrough(const char* text) {
    assert(!SpokenPunctuationOnlySymbol(text).has_value());
}

} // namespace

void TestSpokenPunctuationTable() {
    // 基础映射表。
    ExpectSymbol("逗号", "，");
    ExpectSymbol("逗点", "，");
    ExpectSymbol("句号", "。");
    ExpectSymbol("句点", "。");
    ExpectSymbol("问号", "？");
    ExpectSymbol("叹号", "！");
    ExpectSymbol("感叹号", "！");
    ExpectSymbol("惊叹号", "！");
    ExpectSymbol("顿号", "、");
    ExpectSymbol("冒号", "：");
    ExpectSymbol("分号", "；");
    ExpectSymbol("省略号", "……");
    ExpectSymbol("破折号", "——");
    ExpectSymbol("波浪号", "～");
    ExpectSymbol("间隔号", "·");
    // 成对符号：左/右显式说法映射单侧，方向不同符号不同。
    ExpectSymbol("左引号", "“");
    ExpectSymbol("右引号", "”");
    ExpectSymbol("左双引号", "“");
    ExpectSymbol("右双引号", "”");
    ExpectSymbol("左单引号", "‘");
    ExpectSymbol("右单引号", "’");
    ExpectSymbol("左括号", "（");
    ExpectSymbol("右括号", "）");
    ExpectSymbol("左书名号", "《");
    ExpectSymbol("右书名号", "》");
    // 裸词 → 成对符号（2026-12-18 用户拍板，F1/F12）。
    ExpectSymbol("书名号", "《》");
    ExpectSymbol("引号", "“”");
    ExpectSymbol("双引号", "“”");
    ExpectSymbol("单引号", "‘’");
    ExpectSymbol("括号", "（）");
    ExpectSymbol("书名号。", "《》");  // 尾句号剥离后仍成对
    // 数学/技术符号名（2026-12-18 晚真人首测：表缺失原样注入中文词）。
    ExpectSymbol("百分号", "%");
    ExpectSymbol("等号", "=");
    ExpectSymbol("等于号", "=");
    ExpectSymbol("圆括号", "（）");
    ExpectSymbol("方括号", "[]");
    ExpectSymbol("大括号", "{}");
    ExpectSymbol("加号", "+");
    ExpectSymbol("减号", "-");
    ExpectSymbol("乘号", "×");
    ExpectSymbol("除号", "÷");
    ExpectSymbol("大于号", ">");
    ExpectSymbol("小于号", "<");
    // 空格（2026-12-10 需求 F12）。
    ExpectSymbol("空格", " ");
    // 方向词同音归一（2026-12-10 采样：ASR 把「左括号」听成「做括号」）。
    ExpectSymbol("做括号", "（");
    ExpectSymbol("佐书名号", "《");
    ExpectSymbol("又括号", "）");
    ExpectSymbol("幼引号", "”");
    // 非方向词同音归一（2026-12-18 基线：「逗点」→「豆点」腾讯、「句点」→
    // 「据点」双端，精确同音）。「做书名号」走归一到显式左键 → 单《。
    ExpectSymbol("豆点", "，");
    ExpectSymbol("据点", "。");
    ExpectSymbol("做书名号", "《");
    // 声调漂移归一（2026-12-18 晚真人首测：「乘号」→「称号」，热词未兜住）。
    ExpectSymbol("称号", "×");
    // 整词近音别名（2026-12-18 晚真人：乘号 6 次被听成人名 陈浩/程浩/陈宇浩，
    // 小于号首试听成小雨后，除号丢尾字成除——首字归一兜不住，热词也拦不住）。
    ExpectSymbol("陈浩", "×");
    ExpectSymbol("程浩", "×");
    ExpectSymbol("陈宇浩", "×");
    ExpectSymbol("小雨后", "<");
    ExpectSymbol("除", "÷");
    ExpectSymbol("除。", "÷");
}

void TestSpokenPunctuationPairSymbol() {
    // 成对符号判据（光标回移用；与 macOS isPairSymbol 同向量）。
    assert(IsSpokenPunctuationPairSymbol("《》"));
    assert(IsSpokenPunctuationPairSymbol("“”"));
    assert(IsSpokenPunctuationPairSymbol("‘’"));
    assert(IsSpokenPunctuationPairSymbol("（）"));
    assert(IsSpokenPunctuationPairSymbol("[]"));
    assert(IsSpokenPunctuationPairSymbol("{}"));
    assert(!IsSpokenPunctuationPairSymbol("，"));
    assert(!IsSpokenPunctuationPairSymbol("……"));  // 省略号非成对结构
    assert(!IsSpokenPunctuationPairSymbol("《"));
    assert(!IsSpokenPunctuationPairSymbol("%"));
}

void TestSpokenPunctuationEdgeNoise() {
    // 首尾噪声剥离（ASR 常在词后补句号/带首尾空白）。
    ExpectSymbol("逗号。", "，");
    ExpectSymbol("问号？", "？");
    ExpectSymbol(" 逗号 ", "，");
    ExpectSymbol("，逗号，", "，");
    ExpectSymbol("省略号……", "……");
    ExpectSymbol("波浪号～", "～");  // 波浪号是符号类不是标点类，须显式列入噪声集
    // Unicode 空白与 macOS isWhitespace 对齐（2026-12-18：旧实现漏 U+3000/NBSP）。
    ExpectSymbol("分号　", "；");     // 表意空格 U+3000
    ExpectSymbol("分号 ", "；");     // NBSP U+00A0
}

void TestSpokenPunctuationPassthrough() {
    // 非独词不转换。
    ExpectPassthrough("你好逗号");
    ExpectPassthrough("逗号你好");
    ExpectPassthrough("逗号句号");
    ExpectPassthrough("问号吗");
    // 已是纯符号（ASR 直接上符号）：剥完为空 → 直通。
    ExpectPassthrough("，");
    ExpectPassthrough("。");
    ExpectPassthrough("……");
    ExpectPassthrough("你好，世界。");
    // 同音归一只作用于「整轮恰好是一个标点名」：句中/前后带字仍直通。
    ExpectPassthrough("做括号你好");
    ExpectPassthrough("又括号吗");
    // 非同音误听不归一：「六点」（火山把「逗点」听成「六点」）是常用词。
    ExpectPassthrough("六点");
    // 归一后必须仍是表内标点名：「豆沙包」→「逗沙包」不在表 → 直通。
    ExpectPassthrough("豆沙包");
    // 别名只收采样实证写法：带上下文/变体不改写；未实证写法绝不生成式扩表。
    ExpectPassthrough("陈浩你好");
    ExpectPassthrough("大雨后");
    ExpectPassthrough("陈浩浩");
    // 空文本/纯空白/单字不成名。
    ExpectPassthrough("");
    ExpectPassthrough("   ");
    ExpectPassthrough("逗");
}

void TestPunctuationHotwordsLayered() {
    // 开关关闭 = 原样返回（零行为变化）。
    const std::vector<std::string> user = {"杜甫", "VoiceStick"};
    const auto off = LayeredPunctuationHotwords(user, false);
    assert(off == user);
    // 开启：用户热词在前（原序保留），标点名去重垫底。
    const auto on = LayeredPunctuationHotwords(user, true);
    assert(on.size() > user.size());
    assert(on[0] == "杜甫" && on[1] == "VoiceStick");
    // 用户已含的标点名不重复追加。
    const auto with_dup = LayeredPunctuationHotwords({"破折号"}, true);
    int count = 0;
    for (const auto& w : with_dup) {
        if (w == "破折号") ++count;
    }
    assert(count == 1);
    // 名字集合与映射表同源同数（单一事实源，表增删自动跟上）。
    assert(PunctuationHotwordNames().size() == SpokenPunctuationAllNames().size());
    // 确定性：两次调用同序（字典序）。
    assert(PunctuationHotwordNames() == PunctuationHotwordNames());
    for (std::size_t i = 1; i < PunctuationHotwordNames().size(); ++i) {
        assert(PunctuationHotwordNames()[i - 1] < PunctuationHotwordNames()[i]);
    }
    // 关闭时绝不混入标点名。
    const auto off2 = LayeredPunctuationHotwords({"逗号"}, false);
    assert(off2.size() == 1 && off2[0] == "逗号");
}

void RunSpokenPunctuationBatchTests() {
    TestSpokenPunctuationTable();
    TestSpokenPunctuationPairSymbol();
    TestSpokenPunctuationEdgeNoise();
    TestSpokenPunctuationPassthrough();
    TestPunctuationHotwordsLayered();
}
