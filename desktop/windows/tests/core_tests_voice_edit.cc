// 语音编辑指令（Doc/Plan/voice-edit-commands.md）：纯逻辑解析器/删除计划单测。
// 与 macOS Tests/VoiceStickTests/VoiceEditCommandTests.swift 保持同一张向量表
//（延续 correction_pairs 双端同向量约定）；纯逻辑零 Win32 依赖，本机 macOS 已用
// clang++ -std=c++20 链接临时 main 跑通同一组向量。
#include "voice_edit_command.h"
#ifdef _WIN32
#include "app_config.h"
#include "clipboard_field_reader.h"
#include "focus_text_reader.h"
#include "remote_desktop_clipboard.h"
#include "remote_desktop_field_probe.h"
#include "test_support.h"  // 协调器 Fake（FakeBleCentral/FakeAsrClient/FakeUi/FakeInputInjector…）

#include <chrono>
#include <filesystem>
#include <fstream>
#include <functional>
#include <mutex>
#include <thread>
#endif

#include <algorithm>

#include "voice_edit_anchor.h"
#include "feedback_wake.h"
#include "short_utterance_punctuation.h"
#include "voice_targeted_domain.h"
#include "voice_targeted_edit.h"

#include <cassert>
#include <cstdio>
#include <string>
#include <vector>

using namespace voicestick;

namespace {

void ExpectParse(std::string_view text, VoiceEditAction action, int count,
                 VoiceEditCommandSource source, int default_chars = 1,
                 int max_chars = 20) {
    const auto parsed = ParseVoiceEditCommand(text, default_chars, max_chars);
    if (!parsed) {
        std::printf("FAIL voice edit parse (unexpected nullopt): %s\n",
                    std::string(text).c_str());
        assert(false && "expected voice edit command");
    }
    if (parsed->action != action || parsed->count != count || parsed->source != source) {
        std::printf("FAIL voice edit parse: %s action=%d count=%d source=%d\n",
                    std::string(text).c_str(), static_cast<int>(parsed->action),
                    parsed->count, static_cast<int>(parsed->source));
        assert(false && "voice edit parse mismatch");
    }
}

void ExpectNoParse(std::string_view text, int default_chars = 1, int max_chars = 20) {
    if (ParseVoiceEditCommand(text, default_chars, max_chars)) {
        std::printf("FAIL voice edit parse (unexpected command): %s\n",
                    std::string(text).c_str());
        assert(false && "expected no voice edit command");
    }
}

VoiceEditCommand Chars(int n) {
    return VoiceEditCommand{VoiceEditAction::kDeleteLastChars, n,
                            VoiceEditCommandSource::kExplicitCount};
}

VoiceEditCommand Sentence(int n) {
    return VoiceEditCommand{VoiceEditAction::kDeleteLastSentences, n,
                            VoiceEditCommandSource::kExplicitCount};
}

VoiceEditCommand All() {
    return VoiceEditCommand{VoiceEditAction::kDeleteAll, 0, VoiceEditCommandSource::kAll};
}

VoiceEditFieldState VerifiedField(const std::string& tail, bool caret_at_end = true,
                                  bool collapsed = true) {
    VoiceEditFieldState field;
    field.readable = true;
    field.caret_at_end = caret_at_end;
    field.selection_collapsed = collapsed;
    field.tail_text = tail;
    field.tail_utf16_length = VoiceTargetedUtf16Length(tail);
    // 批次 1：caret_at_end=true 时补窗口内偏移（= tail 末尾），激活 P1a/T10 等价
    // 路径；false 保持 kCaretOutsideTail（旧行为：仅 P1c/P2 + caret_at_end 兜底）。
    if (caret_at_end) field.caret_tail_utf16 = field.tail_utf16_length;
    return field;
}

void ExpectPlan(const std::string& remaining, bool pressed_enter,
                const VoiceEditCommand& command, const VoiceEditFieldState& field,
                VoiceEditVerifyMode mode, bool unverified_allowed, int expect_count,
                int expect_graphemes, bool expect_newline,
                const std::string& expect_remaining,
                bool expect_verified = true, bool expect_pressed_enter = false) {
    const auto plan = PlanVoiceEdit(remaining, pressed_enter, command, field, mode,
                                    unverified_allowed);
    if (!plan.ok) {
        std::printf("FAIL voice edit plan rejected: %s reason=%s\n", remaining.c_str(),
                    std::string(VoiceEditRejectReasonName(plan.reject_reason)).c_str());
        assert(false && "expected voice edit plan ok");
    }
    if (plan.backspace_count != expect_count ||
        plan.delete_graphemes != expect_graphemes ||
        plan.delete_newline != expect_newline ||
        plan.new_remaining_text != expect_remaining) {
        std::printf(
            "FAIL voice edit plan: remaining=%s got count=%d glyph=%d nl=%d rem=[%s] "
            "want count=%d glyph=%d nl=%d rem=[%s]\n",
            remaining.c_str(), plan.backspace_count, plan.delete_graphemes,
            plan.delete_newline ? 1 : 0, plan.new_remaining_text.c_str(), expect_count,
            expect_graphemes, expect_newline ? 1 : 0, expect_remaining.c_str());
        assert(false && "voice edit plan mismatch");
    }
    assert(plan.verified == expect_verified);
    assert(plan.new_pressed_enter == expect_pressed_enter);
}

void ExpectReject(const std::string& remaining, bool pressed_enter,
                  const VoiceEditCommand& command, const VoiceEditFieldState& field,
                  VoiceEditVerifyMode mode, bool unverified_allowed,
                  VoiceEditRejectReason reason) {
    const auto plan = PlanVoiceEdit(remaining, pressed_enter, command, field, mode,
                                    unverified_allowed);
    if (plan.ok || plan.reject_reason != reason) {
        std::printf("FAIL voice edit reject: %s got ok=%d reason=%s want=%s\n",
                    remaining.c_str(), plan.ok ? 1 : 0,
                    std::string(VoiceEditRejectReasonName(plan.reject_reason)).c_str(),
                    std::string(VoiceEditRejectReasonName(reason)).c_str());
        assert(false && "voice edit reject mismatch");
    }
}


// ============================ 批次 1：字段内定位器（T1-T13 双端同向量）============================
// 与 macOS Tests/VoiceStickTests/VoiceEditAnchorTests.swift 同一张向量表（双端同
// 向量约定；T14/T15 为 macOS 协调器级用例，Windows 侧仅纯逻辑可达的 stage 日志点）。

namespace {

void ExpectAnchor(const VoiceEditAnchorResult& result, VoiceEditAnchor::Kind kind,
                  std::size_t start, std::size_t end, const char* name) {
    if (!result.ok || result.anchor.kind != kind || result.anchor.anchor_start != start ||
        result.anchor.anchor_end != end) {
        std::printf("FAIL anchor %s: ok=%d kind=%d start=%zu end=%zu\n", name,
                    result.ok ? 1 : 0, static_cast<int>(result.anchor.kind),
                    result.anchor.anchor_start, result.anchor.anchor_end);
        assert(false && "anchor mismatch");
    }
}

void ExpectAnchorFailure(const VoiceEditAnchorResult& result,
                         VoiceEditAnchorFailure failure, const char* name) {
    if (result.ok || result.failure != failure) {
        std::printf("FAIL anchor failure %s: ok=%d failure=%d\n", name, result.ok ? 1 : 0,
                    static_cast<int>(result.failure));
        assert(false && "anchor failure mismatch");
    }
}

std::string Anchored(const std::string& remaining, bool pressed_enter) {
    return pressed_enter ? remaining + "\n" : remaining;
}

void TestFeedbackWakeMatcher() {
    const auto check = [](std::string_view input, bool matched, std::string_view content) {
        const auto result = MatchFeedbackWake(input);
        if (result.matched != matched || result.content != content) {
            std::printf("FAIL feedback wake matcher: input=%s matched=%d content=%s\n",
                        std::string(input).c_str(), result.matched ? 1 : 0,
                        result.content.c_str());
            assert(false);
        }
    };
    check("我要反馈", true, "");
    check("我要反馈，设备连不上蓝牙。", true, "设备连不上蓝牙");
    check("我，要，反，馈：蓝牙总是断开。", true, "蓝牙总是断开");
    check("我啊要反馈！设备没声音", true, "设备没声音");
    check("我（要）[反]『馈』：蓝牙没反应", true, "蓝牙没反应");
    check("先说结论，我要反馈：连接成功后界面卡住，另外希望增加深色模式。", true,
          "先说结论，连接成功后界面卡住，另外希望增加深色模式");
    check("我想说，我要反馈", true, "我想说");
    check("我要反馈，我要反馈，蓝牙坏了。", true, "蓝牙坏了");
    check("我 要反 馈：好", true, "好");
    check("我要求反馈一下这个问题", false, "");
    check("我想反馈这个问题", false, "");
    check("只要把问题反馈给我", false, "");
    check("反馈我要", false, "");
    check("我要反映一下这个问题", false, "");
}

void TestFeedbackDraftChoiceAndClamp() {
    assert(ChooseFeedbackDraft(true, "  已整理正文 \n", "原始口述") == "已整理正文");
    assert(ChooseFeedbackDraft(false, "network error", "原始口述") == "原始口述");
    assert(ChooseFeedbackDraft(true, " \t\n ", "原始口述") == "原始口述");
    assert(ChooseFeedbackDraft(false, "", "").empty());

    const std::string long_summary(4005, 'a');
    assert(ChooseFeedbackDraft(true, long_summary, "raw").size() == 4000);
    std::string emoji_summary;
    for (int i = 0; i < 2001; ++i) emoji_summary += "\xF0\x9F\x98\x80";
    const std::string clamped = ChooseFeedbackDraft(true, emoji_summary, "raw");
    assert(clamped.size() == 2000 * 4);  // 4000 个 UTF-16 码元，不拆代理对/UTF-8 码点
}

}  // namespace

void TestVoiceEditAnchorLocator() {
    // T1 光标紧邻段尾（P1a）。
    ExpectAnchor(LocateVoiceEditAnchor("我去北京上班", 4, 0, "北京", false),
                 VoiceEditAnchor::Kind::kCaretPrefix, 2, 4, "T1 P1a");
    // T2 光标紧邻段首（P1b）。
    ExpectAnchor(LocateVoiceEditAnchor("我去北京上班", 2, 0, "北京", false),
                 VoiceEditAnchor::Kind::kCaretSuffix, 2, 4, "T2 P1b");
    // T3 字段末尾追加：光标在末尾（P1a 同位，anchorEnd=字段末尾）+ 光标在开头（P1c）。
    ExpectAnchor(LocateVoiceEditAnchor("我去北京上班", 6, 0, "上班", false),
                 VoiceEditAnchor::Kind::kCaretPrefix, 4, 6, "T3 P1a 同位");
    ExpectAnchor(LocateVoiceEditAnchor("我去北京上班", 0, 0, "上班", false),
                 VoiceEditAnchor::Kind::kFieldEnd, 4, 6, "T3b P1c");
    // T3c/d P1c 已记录换行优先/裸回落（FieldEndAnchor 专用接口）。
    {
        const auto a = LocateVoiceEditFieldEndAnchor("我去北京上班\n", "上班", true);
        assert(a.anchor_start == 4 && a.anchor_end == 7);
        const auto b = LocateVoiceEditFieldEndAnchor("我去北京上班", "上班", true);
        assert(b.anchor_start == 4 && b.anchor_end == 6);
        const auto c = LocateVoiceEditFieldEndAnchor("我去上海\n", "上班", true);
        assert(c.anchor_start == c.anchor_end);  // miss 哨兵
    }
    // T4 段唯一出现（P2，光标在别处）。
    ExpectAnchor(LocateVoiceEditAnchor("我在杭州北京出差", 7, 0, "北京", false),
                 VoiceEditAnchor::Kind::kUniqueOccurrence, 4, 6, "T4 P2");
    // T5 段出现两次且 P1 全 miss → anchor_ambiguous。
    ExpectAnchorFailure(
        LocateVoiceEditAnchor("北京很好，我去北京出差", 11, 0, "北京", false),
        VoiceEditAnchorFailure::kAnchorAmbiguous, "T5 ambiguous");
    // T6 用户改过段内文本（全 miss）→ field_mismatch。
    ExpectAnchorFailure(LocateVoiceEditAnchor("背景很好", 4, 0, "北京", false),
                        VoiceEditAnchorFailure::kFieldMismatch, "T6 mismatch");
    // T7 pressedEnter 已记录换行 + P1a：anchored 含 \n。
    ExpectAnchor(LocateVoiceEditAnchor("我去北京上班\n吗", 7, 0, "上班\n", true),
                 VoiceEditAnchor::Kind::kCaretPrefix, 4, 7, "T7 P1a 含换行");
    // T8 anchored 自身以 \n 结尾（口述多行）：不误并前缀。
    ExpectAnchor(LocateVoiceEditAnchor("序第一行\n尾", 5, 0, "第一行\n", false),
                 VoiceEditAnchor::Kind::kCaretPrefix, 1, 5, "T8 口述换行");
    {
        const auto b = LocateVoiceEditFieldEndAnchor("序你好\n", "你好\n", true);
        assert(b.anchor_start == 1 && b.anchor_end == 4);  // 裸回落锚段=remaining
    }
    // T11 surrogate 对（emoji）：UTF-16 偏移（🙂=2 码元；🇨🇳=4 码元）。
    ExpectAnchor(LocateVoiceEditAnchor("你🙂好呀", 4, 0, "🙂好", false),
                 VoiceEditAnchor::Kind::kCaretPrefix, 1, 4, "T11 emoji");
    ExpectAnchor(LocateVoiceEditAnchor("我爱🇨🇳国", 7, 0, "🇨🇳国", false),
                 VoiceEditAnchor::Kind::kCaretPrefix, 2, 7, "T11b 国旗");
    // 补充：选区非空跳过 P1a/P1b → P1c。
    ExpectAnchor(LocateVoiceEditAnchor("我去北京上班", 2, 2, "上班", false),
                 VoiceEditAnchor::Kind::kFieldEnd, 4, 6, "选区非空 → P1c");
    // 补充：P1a 固定最优先。
    ExpectAnchor(LocateVoiceEditAnchor("你好你好", 2, 0, "你好", false),
                 VoiceEditAnchor::Kind::kCaretPrefix, 0, 2, "P1a 最优先");
}

void TestVoiceEditAnchorPlanner() {
    // T10 回归底线：caret 在锚点（P1a 同位、含换行）→ 计划与批次 1 之前逐字段
    // 等价（needs_caret_move=false、anchor_end=字段末尾）。
    {
        const auto plan = PlanVoiceEdit("你好世界", true, Chars(2),
                                        VerifiedField("你好世界\n"),
                                        VoiceEditVerifyMode::kAuto, false);
        assert(plan.ok && plan.backspace_count == 3 && plan.delete_graphemes == 2 &&
               plan.delete_newline);
        assert(!plan.needs_caret_move && plan.anchor_end_utf16 == 5);
    }
    // T9 光标不在 anchorEnd（偏移可得，段中）→ 计划成功 + needs_caret_move=true
    //（协调器先移光标；移动失败零退格由协调器级用例覆盖，见
    // TestVoiceEditCoordinatorCaretMove）。
    {
        auto field = VerifiedField("你好世界");
        field.caret_tail_utf16 = 1;  // 光标移到段中
        const auto plan = PlanVoiceEdit("你好世界", false, Chars(2), field,
                                        VoiceEditVerifyMode::kAuto, false);
        assert(plan.ok && plan.backspace_count == 2);
        assert(plan.needs_caret_move && plan.anchor_end_utf16 == 4);
    }
    // T9 变体：段后手打 + 光标在末尾 → P2 锚（anchor_end=5=段尾）需移动。
    {
        auto field = VerifiedField("你好世界\n吗");
        field.caret_tail_utf16 = 7;
        const auto plan = PlanVoiceEdit("你好世界", true, Chars(2), field,
                                        VoiceEditVerifyMode::kAuto, false);
        assert(plan.ok && plan.backspace_count == 3 && plan.delete_newline);
        assert(plan.needs_caret_move && plan.anchor_end_utf16 == 5);
    }
}

void TestTargetedAnchorPlanner() {
    // T1 P1a 句中替换（字段「我去北京上班」、光标 4、锚 [2,4)）。
    {
        const VoiceEditAnchor anchor{VoiceEditAnchor::Kind::kCaretPrefix, 2, 4};
        VoiceTargetedCommand command;
        command.action.kind = VoiceTargetedActionKind::kReplace;
        command.action.replacement = "杭州";
        command.target = "北京";
        const auto plan = PlanVoiceTargetedAnchored(command, "北京", false, true,
                                                    "我去北京上班", anchor);
        assert(plan.ok && plan.new_remaining_text == "杭州");
        assert(plan.occurrence.utf16_start == 0 && plan.occurrence.utf16_length == 2);
        assert(plan.anchor_start_utf16 == 2 && plan.anchor_end_utf16 == 4);
        assert(plan.tail_prefix == "我去" && plan.anchor_after_text == "上班");
        assert(!plan.has_recorded_newline);
    }
    // T2 P1b 段首删除。
    {
        const VoiceEditAnchor anchor{VoiceEditAnchor::Kind::kCaretSuffix, 2, 4};
        VoiceTargetedCommand command;
        command.action.kind = VoiceTargetedActionKind::kDelete;
        command.target = "北京";
        const auto plan = PlanVoiceTargetedAnchored(command, "北京", false, true,
                                                    "我去北京上班", anchor);
        assert(plan.ok && plan.new_remaining_text.empty());
    }
    // T4 P2 唯一出现替换（段后内容进 anchor_after_text，终验期望拼接用）。
    {
        const VoiceEditAnchor anchor{VoiceEditAnchor::Kind::kUniqueOccurrence, 4, 6};
        VoiceTargetedCommand command;
        command.action.kind = VoiceTargetedActionKind::kReplace;
        command.action.replacement = "上海";
        command.target = "北京";
        const auto plan = PlanVoiceTargetedAnchored(command, "北京", false, true,
                                                    "我在杭州北京出差", anchor);
        assert(plan.ok && plan.new_remaining_text == "上海");
        assert(plan.tail_prefix == "我在杭州" && plan.anchor_after_text == "出差");
    }
    // T12 targeted 恒 verified 红线：字段不可读 → verify_unavailable（锚路径同样）。
    {
        const VoiceEditAnchor anchor{VoiceEditAnchor::Kind::kCaretPrefix, 2, 4};
        VoiceTargetedCommand command;
        command.action.kind = VoiceTargetedActionKind::kDelete;
        command.target = "北京";
        const auto plan = PlanVoiceTargetedAnchored(command, "北京", false, false,
                                                    "我去北京上班", anchor);
        assert(!plan.ok && plan.failure == VoiceTargetedFailure::kVerifyUnavailable);
    }
    // T13 句中句号剥离纯函数（与 macOS stripMidlinePeriod 同表）。
    assert(StripMidlinePeriod("今天天气不错。", true) == "今天天气不错");
    assert(StripMidlinePeriod("今天天气不错．", true) == "今天天气不错");
    assert(StripMidlinePeriod("收到.", true) == "收到");
    assert(StripMidlinePeriod("真的吗！", true) == "真的吗！");
    assert(StripMidlinePeriod("是吗？", true) == "是吗？");
    assert(StripMidlinePeriod("一共3.", true) == "一共3.");
    assert(StripMidlinePeriod("升级到v1.", true) == "升级到v1.");
    assert(StripMidlinePeriod("句话.", true) == "句话");
    assert(StripMidlinePeriod("今天天气不错。", false) == "今天天气不错。");
    assert(StripMidlinePeriod("", true).empty());
    assert(MidlinePeriodStrippable("不错。"));
    assert(!MidlinePeriodStrippable("3."));
    assert(!MidlinePeriodStrippable("不错！"));
    // 裸句号守卫（与标点独词输入的交叉修复：单独说「句号」→ 注入文本恰为「。」）：
    // 句号之前去掉首尾空白后为空 → 刻意注入的标点，句中也永不剥；句号前有内容
    // 照剥。预检同口径（与 macOS 同表）。
    assert(StripMidlinePeriod("。", true) == "。");
    assert(StripMidlinePeriod("．", true) == "．");
    assert(StripMidlinePeriod(".", true) == ".");
    assert(StripMidlinePeriod(" 。", true) == " 。");
    assert(StripMidlinePeriod("\n.", true) == "\n.");
    assert(StripMidlinePeriod("今天很好。", true) == "今天很好");
    assert(!MidlinePeriodStrippable("。"));
    assert(!MidlinePeriodStrippable("．"));
    assert(!MidlinePeriodStrippable("."));
    assert(!MidlinePeriodStrippable(" 。"));
    assert(!MidlinePeriodStrippable("\n."));
    assert(MidlinePeriodStrippable("今天很好。"));
    // isMidlineInsertion：光标后同一逻辑行还有非空白字符。
    assert(IsMidlineInsertion("你好世界", 2));
    assert(!IsMidlineInsertion("你好世界", 4));
    assert(!IsMidlineInsertion("你好\n世界", 2));
    assert(!IsMidlineInsertion("你好  世界", 2));
    // 翻译模式样本（判定只看插入位置，不看模式）。
    assert(StripMidlinePeriod("今天天气很好。", true) == "今天天气很好");
    assert(StripMidlinePeriod("The weather is nice today.", true) ==
           "The weather is nice today.");  // ASCII 字母后句点保留（双端一致）
}

void TestVoiceEditParserPositive() {
    // 与 macOS Tests/VoiceStickTests/VoiceEditCommandTests.swift 同一张正例表
    //（双端同向量；任一侧增删必须同步）。

    // 单独「删除/删掉/去掉」→ 默认 1 字（决策点 D1）。
    ExpectParse("删除", VoiceEditAction::kDeleteLastChars, 1,
                VoiceEditCommandSource::kDefaultCount);
    ExpectParse("删掉", VoiceEditAction::kDeleteLastChars, 1,
                VoiceEditCommandSource::kDefaultCount);
    ExpectParse("去掉", VoiceEditAction::kDeleteLastChars, 1,
                VoiceEditCommandSource::kDefaultCount);
    ExpectParse("删掉一下", VoiceEditAction::kDeleteLastChars, 1,
                VoiceEditCommandSource::kDefaultCount);
    ExpectParse("删除一下", VoiceEditAction::kDeleteLastChars, 1,
                VoiceEditCommandSource::kDefaultCount);
    ExpectParse("请删除", VoiceEditAction::kDeleteLastChars, 1,
                VoiceEditCommandSource::kDefaultCount);

    // 删最后 N 个字（中文数字/阿拉伯数字/两/俩、字/字符/汉字/文字）。
    ExpectParse("删掉最后两个字", VoiceEditAction::kDeleteLastChars, 2,
                VoiceEditCommandSource::kExplicitCount);
    ExpectParse("删除两个字", VoiceEditAction::kDeleteLastChars, 2,
                VoiceEditCommandSource::kExplicitCount);
    ExpectParse("删掉最后 2 个字", VoiceEditAction::kDeleteLastChars, 2,
                VoiceEditCommandSource::kExplicitCount);
    ExpectParse("去掉最后两个字符", VoiceEditAction::kDeleteLastChars, 2,
                VoiceEditCommandSource::kExplicitCount);
    ExpectParse("删除最后两个汉字", VoiceEditAction::kDeleteLastChars, 2,
                VoiceEditCommandSource::kExplicitCount);
    ExpectParse("删除最后两个文字", VoiceEditAction::kDeleteLastChars, 2,
                VoiceEditCommandSource::kExplicitCount);
    ExpectParse("删除十二个字", VoiceEditAction::kDeleteLastChars, 12,
                VoiceEditCommandSource::kExplicitCount);
    ExpectParse("删除二十个字", VoiceEditAction::kDeleteLastChars, 20,
                VoiceEditCommandSource::kExplicitCount);
    ExpectParse("删除最后俩字", VoiceEditAction::kDeleteLastChars, 2,
                VoiceEditCommandSource::kExplicitCount);

    // 把字句 / 后置动词 / 常见句式（D6）。
    ExpectParse("最后两个字删掉", VoiceEditAction::kDeleteLastChars, 2,
                VoiceEditCommandSource::kExplicitCount);
    ExpectParse("把最后两个字删掉", VoiceEditAction::kDeleteLastChars, 2,
                VoiceEditCommandSource::kExplicitCount);
    ExpectParse("把最后两个字删除", VoiceEditAction::kDeleteLastChars, 2,
                VoiceEditCommandSource::kExplicitCount);

    // 删最后 N 句（含「这句话」「一句话」等变体）。
    ExpectParse("删掉最后一句", VoiceEditAction::kDeleteLastSentences, 1,
                VoiceEditCommandSource::kExplicitCount);
    ExpectParse("删除最后这句话", VoiceEditAction::kDeleteLastSentences, 1,
                VoiceEditCommandSource::kDefaultCount);
    ExpectParse("删掉最后两句话", VoiceEditAction::kDeleteLastSentences, 2,
                VoiceEditCommandSource::kExplicitCount);
    ExpectParse("删除两句话", VoiceEditAction::kDeleteLastSentences, 2,
                VoiceEditCommandSource::kExplicitCount);
    ExpectParse("把最后一句删掉", VoiceEditAction::kDeleteLastSentences, 1,
                VoiceEditCommandSource::kExplicitCount);
    ExpectParse("把最后两句话删掉", VoiceEditAction::kDeleteLastSentences, 2,
                VoiceEditCommandSource::kExplicitCount);

    // 整段删除（撤销/撤回 = 本次输入整段，决策点 D1）。
    ExpectParse("删除刚才的", VoiceEditAction::kDeleteAll, 0,
                VoiceEditCommandSource::kAll);
    ExpectParse("删掉全部", VoiceEditAction::kDeleteAll, 0,
                VoiceEditCommandSource::kAll);
    ExpectParse("全部删掉", VoiceEditAction::kDeleteAll, 0,
                VoiceEditCommandSource::kAll);
    ExpectParse("删除本次输入", VoiceEditAction::kDeleteAll, 0,
                VoiceEditCommandSource::kAll);
    ExpectParse("清空", VoiceEditAction::kDeleteAll, 0, VoiceEditCommandSource::kAll);
    ExpectParse("撤销", VoiceEditAction::kDeleteAll, 0, VoiceEditCommandSource::kAll);
    ExpectParse("撤回", VoiceEditAction::kDeleteAll, 0, VoiceEditCommandSource::kAll);
    ExpectParse("都删掉", VoiceEditAction::kDeleteAll, 0, VoiceEditCommandSource::kAll);
    ExpectParse("删除刚才说的", VoiceEditAction::kDeleteAll, 0,
                VoiceEditCommandSource::kAll);
    ExpectParse("把刚才的删掉", VoiceEditAction::kDeleteAll, 0,
                VoiceEditCommandSource::kAll);

    // 归一化：首尾空白/尾部标点/全角数字/全角空格。
    ExpectParse("删除最后两个字。", VoiceEditAction::kDeleteLastChars, 2,
                VoiceEditCommandSource::kExplicitCount);
    ExpectParse("删除最后两个字。！？", VoiceEditAction::kDeleteLastChars, 2,
                VoiceEditCommandSource::kExplicitCount);
    ExpectParse("\u3000删除最后两个字\u3000", VoiceEditAction::kDeleteLastChars, 2,
                VoiceEditCommandSource::kExplicitCount);
    ExpectParse("  删除最后两个字。 ", VoiceEditAction::kDeleteLastChars, 2,
                VoiceEditCommandSource::kExplicitCount);
    ExpectParse("删除最后\uFF12个字", VoiceEditAction::kDeleteLastChars, 2,
                VoiceEditCommandSource::kExplicitCount);

    // 位置词变体。
    ExpectParse("删掉末尾两个字", VoiceEditAction::kDeleteLastChars, 2,
                VoiceEditCommandSource::kExplicitCount);
    ExpectParse("删除结尾2个字", VoiceEditAction::kDeleteLastChars, 2,
                VoiceEditCommandSource::kExplicitCount);
    ExpectParse("去掉后面两个字符", VoiceEditAction::kDeleteLastChars, 2,
                VoiceEditCommandSource::kExplicitCount);

    // 礼貌前缀 / 语气尾。
    ExpectParse("请删除最后两个字", VoiceEditAction::kDeleteLastChars, 2,
                VoiceEditCommandSource::kExplicitCount);
    ExpectParse("帮我删掉最后一句", VoiceEditAction::kDeleteLastSentences, 1,
                VoiceEditCommandSource::kExplicitCount);
    ExpectParse("麻烦删除", VoiceEditAction::kDeleteLastChars, 1,
                VoiceEditCommandSource::kDefaultCount);
    ExpectParse("请帮我删除最后两个字", VoiceEditAction::kDeleteLastChars, 2,
                VoiceEditCommandSource::kExplicitCount);
    ExpectParse("删除最后两个字吧", VoiceEditAction::kDeleteLastChars, 2,
                VoiceEditCommandSource::kExplicitCount);
    ExpectParse("删掉最后两个字啊", VoiceEditAction::kDeleteLastChars, 2,
                VoiceEditCommandSource::kExplicitCount);
    ExpectParse("删除最后一句呀", VoiceEditAction::kDeleteLastSentences, 1,
                VoiceEditCommandSource::kExplicitCount);

    // 其它白名单动词（带数量时；“取消/清除/移除”只作带宾语动词，单独出现不识别）。
    ExpectParse("移除最后两个字符", VoiceEditAction::kDeleteLastChars, 2,
                VoiceEditCommandSource::kExplicitCount);
    ExpectParse("清除最后两个字", VoiceEditAction::kDeleteLastChars, 2,
                VoiceEditCommandSource::kExplicitCount);
    ExpectParse("删去最后两个字", VoiceEditAction::kDeleteLastChars, 2,
                VoiceEditCommandSource::kExplicitCount);
    ExpectParse("取消最后两个字", VoiceEditAction::kDeleteLastChars, 2,
                VoiceEditCommandSource::kExplicitCount);
    ExpectParse("删两个字", VoiceEditAction::kDeleteLastChars, 2,
                VoiceEditCommandSource::kExplicitCount);

    // 配置参数：default_chars / max_chars。
    ExpectParse("删除", VoiceEditAction::kDeleteLastChars, 3,
                VoiceEditCommandSource::kDefaultCount, /*default_chars=*/3);
    ExpectParse("删除", VoiceEditAction::kDeleteLastChars, 1,
                VoiceEditCommandSource::kDefaultCount, /*default_chars=*/0);
    ExpectParse("删除", VoiceEditAction::kDeleteLastChars, 20,
                VoiceEditCommandSource::kDefaultCount, /*default_chars=*/50,
                /*max_chars=*/20);
    ExpectParse("删除最后两个字", VoiceEditAction::kDeleteLastChars, 2,
                VoiceEditCommandSource::kExplicitCount, /*default_chars=*/5);
    ExpectParse("删除三个字", VoiceEditAction::kDeleteLastChars, 3,
                VoiceEditCommandSource::kExplicitCount, /*default_chars=*/1,
                /*max_chars=*/3);
}

// 与 macOS deleteAllForms 39 条逐条对拍（Lead 独立 parity 用例）。
// 批量替换/删除（Doc/Plan/voice-edit-batch-replace.md）：「全部」与「第A到第B」
// 范围（端点支持正序/倒数任意组合，另收「从A到B」「头N个/前N个」「最后N个」）。
void TestTargetedBatchParser() {
    // 前置「全部」：把全部的北京改成上海
    const auto all_front = ParseVoiceTargetedCommand("把全部的北京改成上海");
    assert(all_front.has_value());
    assert(all_front->command.position == VoiceTargetedPosition::kAll);
    assert(all_front->command.target == "北京");

    // 后置「全部」：把北京全部改成上海
    const auto all_back = ParseVoiceTargetedCommand("把北京全部改成上海");
    assert(all_back.has_value());
    assert(all_back->command.position == VoiceTargetedPosition::kAll);
    assert(all_back->command.target == "北京");

    // 范围（正序）
    const auto range = ParseVoiceTargetedCommand("把第一个到第三个北京改成上海");
    assert(range.has_value());
    assert(range->command.position == VoiceTargetedPosition::kRange);
    assert(range->command.range_start == 1);
    assert(range->command.range_end == 3);

    // 范围（混合端点：正序起点 + 倒数终点）
    const auto mixed = ParseVoiceTargetedCommand("把第二个到倒数第三个北京改成上海");
    assert(mixed.has_value());
    assert(mixed->command.position == VoiceTargetedPosition::kRange);
    assert(mixed->command.range_start == 2);
    assert(mixed->command.range_end == -3);

    // 更多说法：从A到B / 头N个 / 最后N个
    const auto from_to = ParseVoiceTargetedCommand("把从第一个到第三个北京改成上海");
    assert(from_to.has_value());
    assert(from_to->command.position == VoiceTargetedPosition::kRange);

    const auto head = ParseVoiceTargetedCommand("把头三个北京改成上海");
    assert(head.has_value());
    assert(head->command.position == VoiceTargetedPosition::kRange);
    assert(head->command.range_start == 1);
    assert(head->command.range_end == 3);

    const auto tail = ParseVoiceTargetedCommand("把最后三个北京改成上海");
    assert(tail.has_value());
    assert(tail->command.position == VoiceTargetedPosition::kRange);
    assert(tail->command.range_start == -3);
    assert(tail->command.range_end == -1);

    // 负向：无「全部/范围」的普通指令保持原语义（单点/未指定）。
    const auto plain = ParseVoiceTargetedCommand("把北京改成上海");
    assert(plain.has_value());
    assert(plain->command.position == VoiceTargetedPosition::kUnspecified);
}

// 光标结构化删除（Doc/Plan/voice-edit-structural-delete.md）：句子/段落/行定位。
void TestCaretDeleteLocators() {
    // 句子：含句末标点；光标在句中 → 整句；光标在句末标点后 → 归属下一句。
    const std::string text = "北京很好。上海也很好。";
    auto r = FindSentenceAtCaret(text, 2);
    assert(r.valid && r.start_utf16 == 0 && r.end_utf16 == 5);  // "北京很好。"
    r = FindSentenceAtCaret(text, 7);
    assert(r.valid && r.start_utf16 == 5 && r.end_utf16 == 11);  // "上海也很好。"
    r = FindSentenceAtCaret(text, 5);  // 句末标点后 = 第二句开头
    assert(r.valid && r.start_utf16 == 5 && r.end_utf16 == 11);

    // 段落：空行分隔（单换行属段内换行）；段尾不含空行。
    const std::string para = "第一段第一行\n第一段第二行\n\n第二段";
    r = FindParagraphAtCaret(para, 3);
    assert(r.valid && r.start_utf16 == 0 && r.end_utf16 == 13);
    r = FindParagraphAtCaret(para, 16);
    assert(r.valid && r.start_utf16 == 15 && r.end_utf16 == 18);  // "第二段"

    // 行：行尾含 \n（决策：吃掉行尾换行）；最后一行无 \n。
    const std::string lines = "第一行\n第二行\n第三行";
    r = FindLineAtCaret(lines, 1);
    assert(r.valid && r.start_utf16 == 0 && r.end_utf16 == 4);  // "第一行\n"
    r = FindLineAtCaret(lines, 5);
    assert(r.valid && r.start_utf16 == 4 && r.end_utf16 == 8);  // "第二行\n"
    r = FindLineAtCaret(lines, 9);
    assert(r.valid && r.start_utf16 == 8 && r.end_utf16 == 11);  // "第三行"

    // 边界：空文本 / 光标越界 → invalid。
    assert(!FindSentenceAtCaret("", 0).valid);
    assert(!FindSentenceAtCaret(text, 999).valid);

    // 规则增强：数字小数点不算句末（版本号/小数）。
    const std::string ver = "版本 3.14 发布了。谢谢。";
    r = FindSentenceAtCaret(ver, 5);
    assert(r.valid && r.start_utf16 == 0 && r.end_utf16 == 12);

    // 规则增强：常见英文缩写（Mr./Dr./etc.）不算句末。
    const std::string abbr = "Mr. Smith is here. Thanks.";
    r = FindSentenceAtCaret(abbr, 5);
    assert(r.valid && r.start_utf16 == 0 && r.end_utf16 == 18);

    // 规则增强：省略号「……」算句末（连续 ≥2 个 '…'，边界取最后一个）。
    const std::string ellipsis = "等等……然后呢。";
    r = FindSentenceAtCaret(ellipsis, 1);
    assert(r.valid && r.start_utf16 == 0 && r.end_utf16 == 4);

    // 光标停在末尾句号之后（下一句为空）→ 回退删上一句。
    r = FindSentenceAtCaret("第一句。", 4);
    assert(r.valid && r.start_utf16 == 0 && r.end_utf16 == 4);
}

// UIA 光标测量换算（focus_text_reader 用）：绝对值由「文档长度 - 光标到末尾
// 移动数」求出；RichEditD2DPT 对 INT_MAX 返回负数（真机实锤 -9）必须判不可得，
// 不得下溢成巨大偏移。
void TestCaretMeasurementVectors() {
    assert(VoiceEditCaretAbsolute(24, 9) == std::size_t{15});
    assert(VoiceEditCaretAbsolute(24, 24) == std::size_t{0});
    assert(VoiceEditCaretAbsolute(0, 0) == std::size_t{0});
    assert(!VoiceEditCaretAbsolute(24, -9).has_value());  // RichEdit 溢出返回值
    assert(!VoiceEditCaretAbsolute(10, 11).has_value());  // 越界不得下溢

    // 尾窗：光标距末尾 2、尾窗 5 → 窗内偏移 3；恰在窗起点 → 0；窗外 → 哨兵。
    assert(VoiceEditCaretInTail(5, 2) == std::size_t{3});
    assert(VoiceEditCaretInTail(5, 5) == std::size_t{0});
    assert(VoiceEditCaretInTail(5, 6) == kCaretOutsideTail);
    assert(VoiceEditCaretInTail(0, 0) == std::size_t{0});
    assert(VoiceEditCaretInTail(5, -1) == kCaretOutsideTail);
}

// 光标结构化删除解析：整句精确白名单；普通说话不吞。
void TestCaretDeleteParser() {
    assert(ParseCaretDeleteCommand("删掉这句话") == VoiceEditCaretDeleteKind::kSentence);
    assert(ParseCaretDeleteCommand("删除这一句") == VoiceEditCaretDeleteKind::kSentence);
    assert(ParseCaretDeleteCommand("删掉这段") == VoiceEditCaretDeleteKind::kParagraph);
    assert(ParseCaretDeleteCommand("删掉这一行") == VoiceEditCaretDeleteKind::kLine);
    assert(!ParseCaretDeleteCommand("你好").has_value());
    assert(!ParseCaretDeleteCommand("删掉北京").has_value());
}

void TestVoiceEditParserDeleteAllForms() {
    const std::vector<std::string> mac_forms = {
        "删除刚才的", "删除刚才", "删掉刚才的", "删掉刚才", "删除刚才的内容",
        "删掉刚才的内容", "删除刚才说的", "删掉刚才说的", "删除刚才输入",
        "删除刚才输入的", "删掉刚才输入的", "删除刚输入的", "删掉刚输入的",
        "删除上次输入", "删掉上次输入", "删除本次输入", "删掉本次输入",
        "删除这次输入", "删掉这次输入", "删除全部", "删掉全部", "全部删除",
        "全部删掉", "都删掉", "都删除", "删除所有", "删掉所有", "清空",
        "清空刚才的", "撤销", "撤回", "撤销刚才的", "撤回刚才的",
        "把刚才的删掉", "把刚才删掉", "把刚才的删除", "把刚才输入的删掉",
        "把本次输入删掉", "把这次输入删掉",
    };
    assert(mac_forms.size() == 39);
    for (const auto& form : mac_forms) {
        const auto parsed = ParseVoiceEditCommand(form);
        if (!parsed || parsed->action != VoiceEditAction::kDeleteAll ||
            parsed->source != VoiceEditCommandSource::kAll) {
            std::printf("FAIL deleteAllForms parity: %s\n", form.c_str());
            assert(false && "macOS deleteAllForms parity");
        }
    }
}

void TestVoiceEditParserNegative() {
    // 与 macOS Tests/VoiceStickTests/VoiceEditCommandTests.swift 同一张负例表。

    // 混合正文 / 包含式 / 否定 / 问句：一律按普通文本上屏。
    ExpectNoParse("请把删除按钮改成红色");
    ExpectNoParse("你好世界删除最后两个字");
    ExpectNoParse("把文件删除");
    ExpectNoParse("把所有内容删除");
    ExpectNoParse("别删除");
    ExpectNoParse("不要删除最后两个字");
    ExpectNoParse("要不要删除");
    ExpectNoParse("删不删");
    ExpectNoParse("删除功能");
    ExpectNoParse("清空输入框");
    ExpectNoParse("撤销删除");
    ExpectNoParse("删掉这个文件");
    ExpectNoParse("删除最后两个字然后粘贴");
    ExpectNoParse("最后两个字删掉了吗");
    ExpectNoParse("删掉最后两个字符呢");

    // 不支持的位置词/单位/动作。
    ExpectNoParse("删除前面两个字");
    ExpectNoParse("删除开头两个字");
    ExpectNoParse("删除第一个字");
    ExpectNoParse("删除最后一段");
    ExpectNoParse("删除最后一行");
    ExpectNoParse("删除最后一个词");
    ExpectNoParse("删除最后两个");

    // 数量越界/非法。
    ExpectNoParse("删除 100 个字");
    ExpectNoParse("删除二十一个字");
    ExpectNoParse("删除零个字");
    ExpectNoParse("删除五个字", /*default_chars=*/1, /*max_chars=*/3);
    ExpectNoParse("删除 2 个文件");

    // 空/纯标点/单独「删」/单独「移除」「清除」「取消」。
    ExpectNoParse("");
    ExpectNoParse("   ");
    ExpectNoParse("。。。");
    ExpectNoParse("删");
    ExpectNoParse("移除");
    ExpectNoParse("清除");
    ExpectNoParse("取消");
    ExpectNoParse("取消一下");
    ExpectNoParse("删了");
    ExpectNoParse("删去");

    // 长度上限（kVoiceEditMaxCommandChars=24）：剥掉语气尾后本可命中，超长即不识别。
    std::string long_tail = "删除最后两个字";
    for (int i = 0; i < 20; ++i) long_tail += "吧";
    ExpectNoParse(long_tail);
}

void TestVoiceEditGraphemes() {
    assert(GraphemeCount("你好世界") == 4);
    assert(GraphemeCount("") == 0);
    assert(GraphemeCount("ab") == 2);
    assert(GraphemeCount("😀") == 1);
    assert(GraphemeCount("👨‍👩‍👧") == 1);   // ZWJ 家庭
    assert(GraphemeCount("👍🏽") == 1);     // emoji + 肤色修饰符
    assert(GraphemeCount("🇨🇳") == 1);     // 国旗（区域指示符对）
    assert(GraphemeCount("e\u0301") == 1);  // e + 组合重音
    assert(IsValidUtf8("你好😀"));
    assert(!IsValidUtf8(std::string("\xF0\x28\x8C\x28")));
    assert(DropLastGraphemes("你好世界", 0) == "你好世界");
    assert(DropLastGraphemes("你好世界", 2) == "你好");
    assert(DropLastGraphemes("你好世界", 4).empty());
    assert(DropLastGraphemes("你好世界", 99).empty());
    assert(DropLastGraphemes("a😀b", 1) == "a😀");
    assert(DropLastGraphemes("👨‍👩‍👧x", 1) == "👨‍👩‍👧");
    assert(NormalizeVoiceEditLineBreaks("a\r\nb\rc\n") == "a\nb\nc\n");
    const auto sentences = VoiceEditSentenceGraphemes("你好。世界！再见");
    assert((sentences == std::vector<std::size_t>{3, 3, 2}));
    assert(VoiceEditSentenceGraphemes("没有标点").size() == 1);
    assert(VoiceEditSentenceGraphemes("多标点！？好").size() == 2);
    assert(VoiceEditSentenceGraphemes("换行\n下一句").size() == 2);
}

void TestVoiceEditPlannerVerified() {
    // Lead 真机 spike 确认的基准向量：remaining="你好世界"、pressedEnter=true、
    // 字段尾 "你好世界"+LF、光标在文末 → 1 换行 + 2 字 = 3 次退格。
    ExpectPlan("你好世界", true, Chars(2), VerifiedField("你好世界\n"),
               VoiceEditVerifyMode::kAuto, false, /*count=*/3, /*graphemes=*/2,
               /*newline=*/true, "你好");

    // 批次 1 语义更新：字段尾被用户手动删过（字段只剩前缀）——零容错拒绝
    //（旧「最长前缀」容错已移除：偏移不可靠宁拒勿错）。
    ExpectReject("你好世界", true, Chars(2), VerifiedField("你好世\n"),
                 VoiceEditVerifyMode::kAuto, false, VoiceEditRejectReason::kTextMismatch);

    // 无 auto_enter：字段 = 注入文本、光标在文末 → count=2。
    ExpectPlan("你好世界", false, Chars(2), VerifiedField("你好世界"),
               VoiceEditVerifyMode::kAuto, false, 2, 2, false, "你好");

    // 单说“删除”（默认 1 字）+ auto_enter → count=2。
    const auto bare_delete = ParseVoiceEditCommand("删除");
    assert(bare_delete.has_value());
    ExpectPlan("你好世界", true, *bare_delete, VerifiedField("你好世界\n"),
               VoiceEditVerifyMode::kAuto, false, 2, 1, true, "你好世");

    // 句子删除：整句（含句末标点）。
    ExpectPlan("你好。世界！", false, Sentence(1), VerifiedField("你好。世界！"),
               VoiceEditVerifyMode::kAuto, false, 3, 3, false, "你好。");
    ExpectPlan("你好。世界！再见", false, Sentence(2),
               VerifiedField("你好。世界！再见"), VoiceEditVerifyMode::kAuto, false, 5, 5,
               false, "你好。");

    // 整段删除（含 auto_enter 换行）。
    ExpectPlan("你好世界", true, All(), VerifiedField("你好世界\n"),
               VoiceEditVerifyMode::kAuto, false, 5, 4, true, "");

    // N 超过剩余 → clamp。
    ExpectPlan("你好世界", false, Chars(10), VerifiedField("你好世界"),
               VoiceEditVerifyMode::kAuto, false, 4, 4, false, "");

    // emoji 按 1 个 grapheme 计（自动回车：删 1 emoji + 换行 = 2 次）。
    ExpectPlan("你好😀", true, Chars(1), VerifiedField("你好😀\n"),
               VoiceEditVerifyMode::kAuto, false, 2, 1, true, "你好");

    // 字段前还有用户既有内容：只要求字段尾部匹配注入文本。
    ExpectPlan("你好世界", false, Chars(2), VerifiedField("前面的话你好世界"),
               VoiceEditVerifyMode::kAuto, false, 2, 2, false, "你好");

    // 批次 1 语义更新：字段尾被追加手打内容（光标在末尾）——P2 唯一出现锚命中，
    // 计划成功（协调器先移光标到锚点再退格）。
    ExpectPlan("你好世界", true, Chars(2), VerifiedField("你好世界\n吗"),
               VoiceEditVerifyMode::kAuto, false, 3, 2, true, "你好");
    // 字段文本已不在输入框（已发送/切换应用）→ 拒绝。
    ExpectReject("你好世界", false, Chars(2), VerifiedField(""),
                 VoiceEditVerifyMode::kAuto, false, VoiceEditRejectReason::kTextMismatch);
    // 批次 1 语义更新：光标不在文末（偏移不可得，caret_at_end=false 兜底）→
    // P1c 命中且 needs_caret_move=true（协调器先移光标），不再 caret_not_end。
    {
        const auto plan = PlanVoiceEdit("你好世界", false, Chars(2),
                                        VerifiedField("你好世界", false),
                                        VoiceEditVerifyMode::kAuto, false);
        assert(plan.ok && plan.backspace_count == 2 && plan.needs_caret_move);
        assert(plan.anchor_end_utf16 == 4);
    }
    // 选区非空 → 拒绝。
    ExpectReject("你好世界", false, Chars(2), VerifiedField("你好世界", true, false),
                 VoiceEditVerifyMode::kAuto, false,
                 VoiceEditRejectReason::kSelectionActive);
    // 密码框 → 拒绝。
    {
        auto field = VerifiedField("你好世界");
        field.is_password = true;
        ExpectReject("你好世界", false, Chars(2), field, VoiceEditVerifyMode::kAuto, false,
                     VoiceEditRejectReason::kPasswordField);
    }
    // 空记录 → 拒绝。
    ExpectReject("", false, Chars(2), VerifiedField(""),
                 VoiceEditVerifyMode::kAuto, false, VoiceEditRejectReason::kEmptyTarget);
}

void TestVoiceEditPlannerUnverified() {
    VoiceEditFieldState unreadable;
    // strict：不可读一律拒绝。
    ExpectReject("你好世界", false, Chars(2), unreadable, VoiceEditVerifyMode::kStrict,
                 true, VoiceEditRejectReason::kFieldUnreadable);
    // auto：unverified 窗口内允许不可验证分支（verified=false）；窗口外拒绝。
    ExpectPlan("你好世界", false, Chars(2), unreadable, VoiceEditVerifyMode::kAuto, true, 2,
               2, false, "你好", /*expect_verified=*/false);
    ExpectReject("你好世界", false, Chars(2), unreadable, VoiceEditVerifyMode::kAuto, false,
                 VoiceEditRejectReason::kUnverifiedNotAllowed);
    // auto 不可读 + auto_enter：多发 1 次退格清换行（Doc §6.5）。
    ExpectPlan("你好世界", true, Chars(2), unreadable, VoiceEditVerifyMode::kAuto, true, 3,
               2, true, "你好", /*expect_verified=*/false);
    // off：不校验，按不可验证分支执行。
    ExpectPlan("你好世界", true, All(), unreadable, VoiceEditVerifyMode::kOff, false, 5, 4,
               true, "", /*expect_verified=*/false);
    // 不可验证但用户已手动删光：仍按记录删（短时间窗风险，Doc §6.5）。
    ExpectPlan("你好世界", false, Chars(6), unreadable, VoiceEditVerifyMode::kAuto, true, 4,
               4, false, "", /*expect_verified=*/false);
}

void TestVoiceEditVerifyModeNames() {
    assert(VoiceEditVerifyModeFromName("strict", VoiceEditVerifyMode::kAuto) ==
           VoiceEditVerifyMode::kStrict);
    assert(VoiceEditVerifyModeFromName("auto", VoiceEditVerifyMode::kStrict) ==
           VoiceEditVerifyMode::kAuto);
    assert(VoiceEditVerifyModeFromName("off", VoiceEditVerifyMode::kAuto) ==
           VoiceEditVerifyMode::kOff);
    assert(VoiceEditVerifyModeFromName("bogus", VoiceEditVerifyMode::kAuto) ==
           VoiceEditVerifyMode::kAuto);
    assert(VoiceEditVerifyModeName(VoiceEditVerifyMode::kStrict) == "strict");
    assert(VoiceEditVerifyModeName(VoiceEditVerifyMode::kAuto) == "auto");
    assert(VoiceEditVerifyModeName(VoiceEditVerifyMode::kOff) == "off");
}

// 2026-12-10「删除不要时限 / 鼠标选中的内容可以删除 / 不限字数」：
// WIN命令（2026-12-10 F13）：整句白名单解析（与 macOS parseWinCommand 同向量；
// 归一化口径与语音编辑指令一致：空白/尾标点/礼貌前缀/语气尾）。
void TestWinCommandParser() {
    const auto expect = [](const char* text, std::optional<VoiceWinCommand> want) {
        const auto got = ParseWinCommand(text);
        if (got != want) {
            std::printf("FAIL win command: '%s' got=%d want=%d\n", text,
                        static_cast<int>(got.value_or(VoiceWinCommand::kCopy)),
                        static_cast<int>(want.value_or(VoiceWinCommand::kCut)));
            assert(false && "win command mismatch");
        }
    };
    expect("复制", VoiceWinCommand::kCopy);
    expect("拷贝", VoiceWinCommand::kCopy);
    expect("复制一下", VoiceWinCommand::kCopy);
    expect("请复制", VoiceWinCommand::kCopy);
    expect("帮我复制", VoiceWinCommand::kCopy);
    expect("复制。", VoiceWinCommand::kCopy);
    expect("复制吧", VoiceWinCommand::kCopy);
    expect("  复制  ", VoiceWinCommand::kCopy);
    expect("粘贴", VoiceWinCommand::kPaste);
    expect("粘贴一下", VoiceWinCommand::kPaste);
    expect("请帮我粘贴", VoiceWinCommand::kPaste);
    expect("剪切", VoiceWinCommand::kCut);
    expect("剪切一下", VoiceWinCommand::kCut);
    expect("麻烦剪切", VoiceWinCommand::kCut);
    // 非整句/歧义一律不命中（按普通文本上屏，避免吞掉正常口述）。
    expect("复制粘贴", std::nullopt);
    expect("复制一下试试", std::nullopt);
    expect("请把这段复制到别处", std::nullopt);
    expect("删除", std::nullopt);        // 删除走语音编辑删除指令
    expect("", std::nullopt);
    expect("。。", std::nullopt);
}

// 回车命令（2026-12-22）：「回车 / 换行」→ 一次 Return。整句白名单与 macOS
// VoiceEditParser.isEnterCommand 同向量（归一化：空白/尾标点/礼貌前缀/语气尾）。
void TestEnterCommandParser() {
    const char* positives[] = {
        "回车", "换行", "请回车", "帮我换行", "请帮我换行。", "回车。", "换行！",
        "回车吧", "  换行  ", "回车一下", "换行一下", "按回车", "按一下回车",
        "按换行", "换行键", "回车键", "换一行", "换个行", "回车换行", "敲回车",
        "回 车", "发送", "发送一下",
    };
    for (const char* text : positives) {
        if (!IsEnterCommand(text)) {
            std::printf("FAIL enter command (unexpected false): '%s'\n", text);
            assert(false && "enter command mismatch");
        }
    }
    const char* negatives[] = {
        "请把回车键改成红色", "按回车键发送消息", "换行符", "换一行试试",
        "回车键在哪", "回", "", "。。", "回车键和换行键", "回车吧回车",
        "发送消息", "请把这段发送给张三",
    };
    for (const char* text : negatives) {
        if (IsEnterCommand(text)) {
            std::printf("FAIL enter command (unexpected true): '%s'\n", text);
            assert(false && "enter command mismatch");
        }
    }
}

// 选区删除资格与 auto 盲删窗判定（双端同判定，macOS 同名用例钉同一组向量）。
void TestVoiceEditSelectionDeleteAndWindow() {
    // 选区删除资格 = 字段可读 + 选区非空 + 非密码框 + 非只读控件。
    auto field = VerifiedField("手打的这一段", true, /*collapsed=*/false);
    assert(VoiceEditSelectionDeleteEligible(field));
    field.selection_collapsed = true;   // 无选区 → 回落注入文本删除路径
    assert(!VoiceEditSelectionDeleteEligible(field));
    field.selection_collapsed = false;
    field.read_only = true;             // 只读控件上的退格可能触发导航等意外 → 不删
    assert(!VoiceEditSelectionDeleteEligible(field));
    field.read_only = false;
    field.is_password = true;           // 密码框纵深防御
    assert(!VoiceEditSelectionDeleteEligible(field));
    field.is_password = false;
    field.readable = false;             // 读不到字段 → 不删（绝不盲删）
    assert(!VoiceEditSelectionDeleteEligible(field));
    assert(!VoiceEditSelectionDeleteEligible(VoiceEditFieldState{}));

    // 盲删窗：0/负数 = 关闭（2026-12-10 起默认 0，含刚注入的 elapsed=0）；
    // >0 才按注入后秒数开窗（旧 8s 行为作为显式配置的逃生舱保留）。
    assert(!VoiceEditUnverifiedWindowOpen(0, 0));
    assert(!VoiceEditUnverifiedWindowOpen(0, 3));
    assert(!VoiceEditUnverifiedWindowOpen(-1, 0));
    assert(VoiceEditUnverifiedWindowOpen(8, 0));
    assert(VoiceEditUnverifiedWindowOpen(8, 8));
    assert(!VoiceEditUnverifiedWindowOpen(8, 9));
}


#ifdef _WIN32
// ======================= Windows 集成：配置持久化 + 协调器接线 =======================
// 纯逻辑部分在本机 macOS 可独立编译对拍；Windows-only 部分（配置读写/UIA Fake/
// 协调器推进状态机）用 _WIN32 包裹，避免污染纯逻辑的对拍编译。

void TestVoiceEditConfigDefaultsAndPersistence() {
    // 产品默认值（已确认）：功能默认开启；单独“删除”删 1 字；verify_mode=auto；
    // 2026-12-10「删除不要时限」：不可验证一律拒绝（unverified_seconds 默认 0），
    // 语音删除不再受 scope_seconds 限制（该字段仅供 targeted/撤销）。
    // WriteTo 白名单必须含 [voice_edit]（否则重启回默认，
    // 参考 xiaomi_gateway_repeat_interval_ms 只 load 不 save 的既有坑）。
    const AppConfig defaults = AppConfig::Defaults();
    assert(defaults.voice_edit.enabled);
    assert(defaults.voice_edit.default_chars == 1);
    assert(defaults.voice_edit.max_chars == 20);
    assert(defaults.voice_edit.scope_seconds == 120);
    assert(defaults.voice_edit.verify_mode == VoiceEditVerifyMode::kAuto);
    assert(defaults.voice_edit.unverified_seconds == 0);
    // 新默认：始终整框检索（不再优先最近注入域，无 scope_seconds 时间窗）。
    assert(defaults.voice_edit.domain_mode == VoiceEditDomainMode::kWholeField);

    const auto temp =
        std::filesystem::temp_directory_path() / "voicestick_voice_edit_config_test.toml";
    std::filesystem::remove(temp);
    {
        std::ofstream out(temp);
        out << "[voice_edit]\n";
        out << "enabled = false\n";
        out << "default_chars = 9\n";
        out << "max_chars = 0\n";              // 越界 → 钳到 1
        out << "scope_seconds = 1\n";          // 越界 → 钳到 10
        out << "verify_mode = \"bogus\"\n";    // 未知 → 回落 auto
        out << "unverified_seconds = 99\n";    // 越界 → 钳到 30
        out << "domain_mode = \"bogus\"\n";     // 未知 → 回落 whole_field
    }
    AppConfig loaded = AppConfig::Load(temp);
    assert(!loaded.voice_edit.enabled);
    assert(loaded.voice_edit.default_chars == 9);
    assert(loaded.voice_edit.max_chars == 1);
    assert(loaded.voice_edit.scope_seconds == 10);
    assert(loaded.voice_edit.verify_mode == VoiceEditVerifyMode::kAuto);
    assert(loaded.voice_edit.unverified_seconds == 30);
    assert(loaded.voice_edit.domain_mode == VoiceEditDomainMode::kWholeField);

    // 2026-12-10 策略迁移：旧配置里的历史默认 8 秒盲删窗统一迁到 0（读不到字段
    // 一律拒绝）；1..7 / 9..30 作为显式逃生舱原样保留。
    {
        const auto migrated =
            std::filesystem::temp_directory_path() / "voicestick_voice_edit_migrate.toml";
        std::filesystem::remove(migrated);
        {
            std::ofstream out(migrated);
            out << "[voice_edit]\n";
            out << "unverified_seconds = 8\n";
        }
        assert(AppConfig::Load(migrated).voice_edit.unverified_seconds == 0);
        std::ofstream out(migrated, std::ios::trunc);
        out << "[voice_edit]\n";
        out << "unverified_seconds = 15\n";
        out.close();
        assert(AppConfig::Load(migrated).voice_edit.unverified_seconds == 15);
        std::filesystem::remove(migrated);
    }

    // Save → Load 往返（WriteTo 白名单覆盖全部 6 个字段）。
    AppConfig config = AppConfig::Defaults();
    config.voice_edit.enabled = true;
    config.voice_edit.default_chars = 4;
    config.voice_edit.max_chars = 30;
    config.voice_edit.scope_seconds = 300;
    config.voice_edit.verify_mode = VoiceEditVerifyMode::kStrict;
    config.voice_edit.unverified_seconds = 5;
    config.voice_edit.domain_mode = VoiceEditDomainMode::kRecentFirst;
    config.Save(temp);
    const AppConfig roundtrip = AppConfig::Load(temp);
    assert(roundtrip.voice_edit.enabled);
    assert(roundtrip.voice_edit.default_chars == 4);
    assert(roundtrip.voice_edit.max_chars == 30);
    assert(roundtrip.voice_edit.scope_seconds == 300);
    assert(roundtrip.voice_edit.verify_mode == VoiceEditVerifyMode::kStrict);
    assert(roundtrip.voice_edit.unverified_seconds == 5);
    assert(roundtrip.voice_edit.domain_mode == VoiceEditDomainMode::kRecentFirst);
    std::filesystem::remove(temp);
}

class VoiceEditFakeForegroundProbe : public IForegroundProcessProbe {
public:
    bool IsForegroundHigherIntegrity(std::wstring& process_name) override {
        process_name = elevated_process;
        return elevated;
    }
    std::uintptr_t ForegroundWindow() override { return window; }
    std::string ForegroundProcessName() override { return process; }

    std::uintptr_t window = 0x1234;
    std::string process = "notepad.exe";
    bool elevated = false;
    std::wstring elevated_process = L"admin.exe";
};

class VoiceEditFakeFocusReader : public IFocusTextReader {
public:
    bool ReadFocusedField(VoiceEditFieldState* out) override {
        if (out == nullptr) return false;
        *out = state;
        return state.readable;
    }
    // 批次 2（整框域）：Fake 直接把 tail 当全文（测试字段都远小于上限）。
    bool ReadFocusedFieldFullText(VoiceEditFieldState* out) override {
        if (out == nullptr) return false;
        *out = state;
        if (!state.readable) return false;
        out->full_text = state.tail_text;
        out->full_utf16_length = state.tail_utf16_length;
        out->full_truncated = false;
        if (out->caret_tail_utf16 != kCaretOutsideTail) {
            out->caret_abs_utf16 = out->caret_tail_utf16;  // Fake：tail 覆盖全文
        }
        return true;
    }
    VoiceEditFieldState state;
};

// 协调器级集成测试台：Fake BLE/ASR/UI/Injector/ForegroundProbe/FocusReader + 可泵
// 的 UI dispatcher（生产 RunOnUiThread 的等价物，保证状态机/断言都在测试线程上）。
class VoiceEditHarness {
public:
    explicit VoiceEditHarness(const AppConfig& config) : config_(config) {
        auto ble = std::make_unique<FakeBleCentral>();
        ble_ = ble.get();
        auto asr = std::make_unique<FakeAsrClient>();
        asr_ = asr.get();
        auto probe = std::make_unique<VoiceEditFakeForegroundProbe>();
        probe_ = probe.get();
        auto focus = std::make_unique<VoiceEditFakeFocusReader>();
        focus_ = focus.get();
        coordinator_ = std::make_unique<VoiceStickCoordinator>(
            config_, std::move(ble), std::move(asr), &ui_, &input_);
        coordinator_->SetForegroundProbe(std::move(probe));
        coordinator_->SetFocusTextReader(std::move(focus));
        coordinator_->SetUiDispatcher([this](std::function<void()> action) {
            std::lock_guard<std::mutex> lock(queue_mutex_);
            queue_.push_back(std::move(action));
        });
        coordinator_->Start();
    }
    ~VoiceEditHarness() {
        if (coordinator_) coordinator_->Shutdown();
    }

    FakeBleCentral& ble() { return *ble_; }
    FakeAsrClient& asr() { return *asr_; }
    FakeUi& ui() { return ui_; }
    FakeInputInjector& input() { return input_; }
    VoiceEditFakeForegroundProbe& probe() { return *probe_; }
    VoiceEditFakeFocusReader& focus() { return *focus_; }
    VoiceStickCoordinator& coordinator() { return *coordinator_; }
    UiLanguage language() const { return EffectiveUiLanguage(config_.ui_language); }

    bool PumpOnce() {
        std::function<void()> action;
        {
            std::lock_guard<std::mutex> lock(queue_mutex_);
            if (queue_.empty()) return false;
            action = std::move(queue_.front());
            queue_.erase(queue_.begin());
        }
        action();
        return true;
    }
    bool PumpUntil(const std::function<bool()>& done, int timeout_ms = 3000) {
        const auto deadline =
            std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
        while (true) {
            if (done()) return true;
            if (std::chrono::steady_clock::now() >= deadline) return done();
            if (!PumpOnce()) std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
    }

    // 一轮正常录音：button_down → 首帧 → 过 0.5s 最短门槛 → button_up → END 帧
    //（同步进入 finalizing），随后由调用方触发 ASR final。
    void RecordAndStop(std::uint32_t session_id) {
        ble_->on_state_event("5A74", ButtonEvent("button_down", "primary", session_id));
        ble_->on_audio_frame("5A74", AudioDataFrame(session_id, 1));
        std::this_thread::sleep_for(std::chrono::milliseconds(520));
        ble_->on_state_event("5A74", ButtonEvent("button_up", "primary", session_id));
        ble_->on_audio_frame("5A74", EmptyEndFrame(session_id, 2));
    }

    // 普通文本会话：泵到粘贴完成。
    bool PasteText(const std::string& text, std::uint32_t session_id) {
        RecordAndStop(session_id);
        asr_->on_final(text);
        return PumpUntil([this, text] { return input_.pasted_text == text; });
    }

    // 指令会话：命令轮不粘贴，泵到出现一条 timed message（成功/拒绝都会有）。
    bool RunCommand(const std::string& command_text, std::uint32_t session_id) {
        const std::size_t toasts_before = ui_.timed_messages.size();
        RecordAndStop(session_id);
        asr_->on_final(command_text);
        return PumpUntil([this, toasts_before] {
            return ui_.timed_messages.size() > toasts_before;
        });
    }

private:
    AppConfig config_;
    FakeUi ui_;
    FakeInputInjector input_;
    VoiceEditFakeForegroundProbe* probe_ = nullptr;
    VoiceEditFakeFocusReader* focus_ = nullptr;
    FakeBleCentral* ble_ = nullptr;
    FakeAsrClient* asr_ = nullptr;
    std::mutex queue_mutex_;
    std::vector<std::function<void()>> queue_;
    std::unique_ptr<VoiceStickCoordinator> coordinator_;  // 最后析构（先于 queue_）
};

std::string WithToastDuration(std::string message) {
    return message + ":3000";
}

// 远控窗口字段探针 Fake：测试里用回调随字段变化动态返回 probed state。
class FakeRemoteDesktopFieldProbe : public IRemoteDesktopFieldProbe {
public:
    std::optional<VoiceEditFieldState> ProbeState() override {
        ++probe_calls;
        return probe ? probe() : std::optional<VoiceEditFieldState>{};
    }
    void SelectAll() override {
        ++select_all_calls;
        if (select_all) select_all();
    }
    std::function<std::optional<VoiceEditFieldState>()> probe;
    std::function<void()> select_all;
    int probe_calls = 0;
    int select_all_calls = 0;
};

// U1：注入“你好世界”+ auto_enter → 说“删掉最后两个字” → 3 次退格（换行+2 字），
// 不调用 Paste、状态回 ready、记录更新（后续“删除”按剩余文本继续删）。
void TestVoiceEditCoordinatorDeletesWithBackspace() {
    AppConfig config = AppConfig::Defaults();
    config.refine_enabled = false;
    config.auto_enter = true;
    VoiceEditHarness harness(config);
    harness.focus().state = VerifiedField("你好世界\n");
    assert(harness.PasteText("你好世界", 21));
    assert(harness.input().pasted_enter);

    assert(harness.RunCommand("删掉最后两个字", 22));
    assert(harness.input().sent_key_combos.size() == 3);
    for (const auto& combo : harness.input().sent_key_combos) {
        assert(combo == "Backspace");
    }
    // 命令轮不得写正文（Paste 只有首轮一次）、状态回 ready。
    assert(harness.input().pasted_text == "你好世界");
    assert(harness.ui().statuses.back() == "Ready");
    assert(HasUiState(harness.ble(), "ready", "5A74"));
    std::string expected_chars = Tr(StringId::kVoiceEditDeletedChars, harness.language());
    const auto marker = expected_chars.find("%d");
    assert(marker != std::string::npos);
    expected_chars.replace(marker, 2, "2");
    assert(harness.ui().timed_messages.back() == WithToastDuration(expected_chars));

    // 记录已更新为 remaining="你好"、pressedEnter=false（换行已消费）：字段同步为
    // “你好”后再说“删除”（默认 1 字）→ 只 1 次退格。
    harness.focus().state = VerifiedField("你好");
    assert(harness.RunCommand("删除", 23));
    assert(harness.input().sent_key_combos.size() == 4);
    assert(harness.input().sent_key_combos.back() == "Backspace");

    // 普通语音输入回归：非指令 final 仍照常粘贴。
    harness.focus().state = VerifiedField("");
    assert(harness.PasteText("今天天气不错", 24));
    assert(harness.input().pasted_text == "今天天气不错");
}

// L0：没有注入记录 → 拒绝且不注入任何按键（命令文本也不得作为正文粘贴）。
void TestVoiceEditCoordinatorRejectsWithoutRecord() {
    AppConfig config = AppConfig::Defaults();
    config.refine_enabled = false;
    config.auto_enter = false;
    VoiceEditHarness harness(config);
    harness.focus().state = VerifiedField("");
    const std::size_t toasts_before = harness.ui().timed_messages.size();
    harness.RecordAndStop(31);
    harness.asr().on_final("删除");
    assert(harness.PumpUntil([&] {
        return harness.ui().timed_messages.size() > toasts_before;
    }));
    assert(harness.ui().timed_messages.back() ==
           WithToastDuration(Tr(StringId::kVoiceEditNoTarget, harness.language())));
    assert(harness.input().sent_key_combos.empty());
    assert(harness.input().pasted_text.empty());
    assert(HasUiState(harness.ble(), "ready", "5A74"));
}

// L0：注入后前台窗口变化（切应用/文本已提交到别处）→ 拒绝。
void TestVoiceEditCoordinatorRejectsChangedWindow() {
    AppConfig config = AppConfig::Defaults();
    config.refine_enabled = false;
    config.auto_enter = false;
    VoiceEditHarness harness(config);
    harness.focus().state = VerifiedField("你好世界");
    assert(harness.PasteText("你好世界", 41));
    harness.probe().window = 0x9999;
    const std::size_t toasts_before = harness.ui().timed_messages.size();
    harness.RecordAndStop(42);
    harness.asr().on_final("删除");
    assert(harness.PumpUntil([&] {
        return harness.ui().timed_messages.size() > toasts_before;
    }));
    assert(harness.ui().timed_messages.back() ==
           WithToastDuration(Tr(StringId::kVoiceEditWrongWindow, harness.language())));
    assert(harness.input().sent_key_combos.empty());
    assert(harness.input().pasted_text == "你好世界");
}

// L0：提权前台（UIPI 会吞 SendInput）→ 拒绝并提示。
void TestVoiceEditCoordinatorRejectsElevatedForeground() {
    AppConfig config = AppConfig::Defaults();
    config.refine_enabled = false;
    config.auto_enter = false;
    VoiceEditHarness harness(config);
    harness.focus().state = VerifiedField("你好世界");
    assert(harness.PasteText("你好世界", 51));
    harness.probe().elevated = true;
    const std::size_t toasts_before = harness.ui().timed_messages.size();
    harness.RecordAndStop(52);
    harness.asr().on_final("删除");
    assert(harness.PumpUntil([&] {
        return harness.ui().timed_messages.size() > toasts_before;
    }));
    assert(harness.ui().timed_messages.back() ==
           WithToastDuration(Tr(StringId::kVoiceEditElevated, harness.language())));
    assert(harness.input().sent_key_combos.empty());
}

// verify_mode=auto 且 UIA 不可读：8s 窗口内按记录盲删（unverified）。
void TestVoiceEditCoordinatorUnverifiedWindowExecutes() {
    AppConfig config = AppConfig::Defaults();
    config.refine_enabled = false;
    config.auto_enter = false;
    config.voice_edit.verify_mode = VoiceEditVerifyMode::kAuto;
    config.voice_edit.unverified_seconds = 8;
    VoiceEditHarness harness(config);
    harness.focus().state = VoiceEditFieldState{};  // 不可验证
    assert(harness.PasteText("你好世界", 61));
    assert(harness.RunCommand("删掉最后两个字", 62));
    assert(harness.input().sent_key_combos.size() == 2);  // 无 auto_enter：2 字
    assert(harness.input().pasted_text == "你好世界");
}

// 2026-12-10 选区删除：手打文本 + 鼠标选中 → 说“删除”→ 一次退格删掉整段选区，
// 不要求注入记录、不受任何时间窗限制（旧版在此直接 no_injection 拒绝）。
void TestVoiceEditCoordinatorSelectionDeleteWithoutRecord() {
    AppConfig config = AppConfig::Defaults();
    config.refine_enabled = false;
    config.auto_enter = false;
    VoiceEditHarness harness(config);
    harness.focus().state = VerifiedField("手打的这一段", true, /*collapsed=*/false);
    assert(harness.RunCommand("删除", 101));
    assert(harness.input().sent_key_combos.size() == 1);
    assert(harness.input().sent_key_combos.back() == "Backspace");
    assert(harness.input().pasted_text.empty());  // 命令轮绝不写正文
    assert(harness.ui().statuses.back() == "Ready");
    assert(HasUiState(harness.ble(), "ready", "5A74"));
    assert(harness.ui().timed_messages.back() ==
           WithToastDuration(Tr(StringId::kVoiceEditDeletedSelection, harness.language())));
}

// 选区删除后注入记录去留：记录文本仍在框内 → 保留（后续按记录删除照常）；
// 已不在框内 → 作废（此后提示「没有可删除的语音输入」，绝不拿失效锚点盲删）。
void TestVoiceEditCoordinatorSelectionDeleteRecordLifecycle() {
    AppConfig config = AppConfig::Defaults();
    config.refine_enabled = false;
    config.auto_enter = false;
    VoiceEditHarness harness(config);
    harness.focus().state = VerifiedField("你好世界");
    assert(harness.PasteText("你好世界", 111));  // 有注入记录

    // (a) 选中的是一段手打文本，注入文本仍在框内 → 记录保留。
    harness.focus().state = VerifiedField("你好世界手打的一段", true, /*collapsed=*/false);
    assert(harness.RunCommand("删除", 112));
    assert(harness.input().sent_key_combos.size() == 1);
    harness.focus().state = VerifiedField("你好世界");
    assert(harness.RunCommand("删除", 113));  // 记录仍在 → 按记录删 1 字
    assert(harness.input().sent_key_combos.size() == 2);

    // (b) 选中并删掉了注入文本本身 → 记录作废 → 2026-12-23 起 field_scope 字段级尾删兜底。
    harness.focus().state = VerifiedField("别的内容", true, /*collapsed=*/false);
    assert(harness.RunCommand("删除", 114));
    assert(harness.input().sent_key_combos.size() == 3);
    harness.focus().state = VerifiedField("别的内容");
    const std::size_t toasts_before = harness.ui().timed_messages.size();
    assert(harness.RunCommand("删除", 115));
    assert(harness.input().sent_key_combos.size() == 4);  // 字段级尾删 1 字（不再 no_injection）
    assert(harness.ui().timed_messages.size() == toasts_before + 1);
    std::string expected_one = Tr(StringId::kVoiceEditDeletedChars, harness.language());
    const auto one_marker = expected_one.find("%d");
    assert(one_marker != std::string::npos);
    expected_one.replace(one_marker, 2, "1");
    assert(harness.ui().timed_messages.back() == WithToastDuration(expected_one));
}

// 2026-12-10「不要时限」的另一半：默认 unverified_seconds=0 → auto 读不到字段
// 一律拒绝（不盲删），提示用「无法校验」文案而非「超时」。
void TestVoiceEditCoordinatorUnreadableRejectsByDefault() {
    AppConfig config = AppConfig::Defaults();
    config.refine_enabled = false;
    config.auto_enter = false;
    assert(config.voice_edit.unverified_seconds == 0);
    VoiceEditHarness harness(config);
    harness.focus().state = VoiceEditFieldState{};  // 不可验证
    assert(harness.PasteText("你好世界", 121));
    const std::size_t toasts_before = harness.ui().timed_messages.size();
    harness.RecordAndStop(122);
    harness.asr().on_final("删除");
    assert(harness.PumpUntil([&] {
        return harness.ui().timed_messages.size() > toasts_before;
    }));
    assert(harness.ui().timed_messages.back() ==
           WithToastDuration(Tr(StringId::kVoiceEditUnreadable, harness.language())));
    assert(harness.input().sent_key_combos.empty());
}

// WIN命令（2026-12-10 F13）：整句「复制/粘贴/剪切」→ 注入 Ctrl+C/V/X；
// 命令轮不粘贴正文；含这些词的普通句子照常上屏（白名单整句命中才吞轮）。
void TestWinCommandCoordinatorInjectsShortcut() {
    AppConfig config = AppConfig::Defaults();
    config.refine_enabled = false;
    config.auto_enter = false;
    VoiceEditHarness harness(config);
    harness.focus().state = VerifiedField("");
    assert(harness.PasteText("开始复制", 141));  // 普通文本含「复制」不被吞
    assert(harness.input().pasted_text == "开始复制");
    assert(harness.input().sent_key_combos.empty());

    assert(harness.RunCommand("复制", 142));
    assert(harness.input().sent_key_combos.size() == 1);
    assert(harness.input().sent_key_combos.back() == "Ctrl+C");
    assert(harness.input().pasted_text == "开始复制");  // 命令轮不写正文
    assert(harness.ui().timed_messages.back() ==
           WithToastDuration(Tr(StringId::kVoiceWinCommandCopy, harness.language())));
    assert(harness.ui().statuses.back() == "Ready");

    assert(harness.RunCommand("粘贴", 143));
    assert(harness.input().sent_key_combos.size() == 2);
    assert(harness.input().sent_key_combos.back() == "Ctrl+V");
    assert(harness.ui().timed_messages.back() ==
           WithToastDuration(Tr(StringId::kVoiceWinCommandPaste, harness.language())));

    assert(harness.RunCommand("剪切", 144));
    assert(harness.input().sent_key_combos.size() == 3);
    assert(harness.input().sent_key_combos.back() == "Ctrl+X");
    assert(harness.ui().timed_messages.back() ==
           WithToastDuration(Tr(StringId::kVoiceWinCommandCut, harness.language())));

    // 含关键词但非整句 → 不吞轮，照常粘贴。
    assert(harness.PasteText("请复制这段话", 145));
    assert(harness.input().pasted_text == "请复制这段话");
    assert(harness.input().sent_key_combos.size() == 3);
}

// 回车命令（2026-12-22）：「回车/换行」→ 注入一次 Enter；命令轮不粘贴正文；
// 含关键词的普通句子照常上屏；回车后注入记录按 auto_enter 口径记入换行。
void TestEnterCommandCoordinatorInjectsReturn() {
    AppConfig config = AppConfig::Defaults();
    config.refine_enabled = false;
    config.auto_enter = false;
    VoiceEditHarness harness(config);
    harness.focus().state = VerifiedField("");
    assert(harness.PasteText("开始回车", 151));  // 普通文本含「回车」不被吞
    assert(harness.input().pasted_text == "开始回车");
    assert(harness.input().sent_key_combos.empty());

    assert(harness.RunCommand("回车", 152));
    assert(harness.input().sent_key_combos.size() == 1);
    assert(harness.input().sent_key_combos.back() == "Enter");
    assert(harness.input().pasted_text == "开始回车");  // 命令轮不写正文
    assert(harness.ui().timed_messages.back() ==
           WithToastDuration(Tr(StringId::kVoiceEnterCommandSent, harness.language())));
    assert(harness.ui().statuses.back() == "Ready");

    assert(harness.RunCommand("换行", 153));
    assert(harness.input().sent_key_combos.size() == 2);
    assert(harness.input().sent_key_combos.back() == "Enter");

    // 2026-12-22 用户追加：单独说「发送」→ 同样注入一次 Enter。
    assert(harness.RunCommand("发送", 158));
    assert(harness.input().sent_key_combos.size() == 3);
    assert(harness.input().sent_key_combos.back() == "Enter");

    // 含关键词但非整句 → 不吞轮，照常粘贴。
    assert(harness.PasteText("请把回车键改成红色", 154));
    assert(harness.input().pasted_text == "请把回车键改成红色");
    assert(harness.input().sent_key_combos.size() == 3);

    // 回车后注入记录按 auto_enter 口径记换行：后续「删除最后两个字」
    // 连同换行一并删（2 字 + 换行 = 3 次退格）。
    VoiceEditHarness h2(config);
    h2.focus().state = VerifiedField("你好世界");
    assert(h2.PasteText("你好世界", 155));
    assert(h2.RunCommand("回车", 156));
    assert(h2.input().sent_key_combos.back() == "Enter");
    h2.focus().state = VerifiedField("你好世界\n");
    assert(h2.RunCommand("删除最后两个字", 157));
    assert(h2.input().sent_key_combos.size() == 4);
    for (std::size_t i = 1; i < 4; ++i) {
        assert(h2.input().sent_key_combos[i] == "Backspace");
    }
}

// verify_mode=strict 且 UIA 不可读：一律拒绝（无任何注入）。
void TestVoiceEditCoordinatorStrictRejectsUnreadable() {
    AppConfig config = AppConfig::Defaults();
    config.refine_enabled = false;
    config.auto_enter = false;
    config.voice_edit.verify_mode = VoiceEditVerifyMode::kStrict;
    VoiceEditHarness harness(config);
    harness.focus().state = VoiceEditFieldState{};
    assert(harness.PasteText("你好世界", 71));
    const std::size_t toasts_before = harness.ui().timed_messages.size();
    harness.RecordAndStop(72);
    harness.asr().on_final("删除");
    assert(harness.PumpUntil([&] {
        return harness.ui().timed_messages.size() > toasts_before;
    }));
    assert(harness.ui().timed_messages.back() ==
           WithToastDuration(Tr(StringId::kVoiceEditUnreadable, harness.language())));
    assert(harness.input().sent_key_combos.empty());
}

// [voice_edit].enabled=false：完全回到现状，命令文本按普通文本上屏。
void TestVoiceEditCoordinatorDisabledPastesNormally() {
    AppConfig config = AppConfig::Defaults();
    config.refine_enabled = false;
    config.auto_enter = false;
    config.voice_edit.enabled = false;
    VoiceEditHarness harness(config);
    harness.focus().state = VerifiedField("你好世界");
    assert(harness.PasteText("你好世界", 81));
    assert(harness.PasteText("删除", 82));  // 非拦截：作为正文粘贴
    assert(harness.input().pasted_text == "删除");
    assert(harness.input().sent_key_combos.empty());
    assert(harness.ui().timed_messages.empty());
}

// UIPI：前台为高完整性进程（2026-11-04 微信实锤 Weixin.exe = S-1-16-12288 High，
// 本进程 Medium）时，中完整性本进程的 SendInput 注入被系统静默丢弃——粘贴无效
// 且 Paste 无回执，还会写入假成功的编辑记录污染后续 targeted。不粘贴、不写记录，
// toast 提示以管理员运行。
void TestVoiceEditCoordinatorElevatedForegroundSkipsPaste() {
    AppConfig config = AppConfig::Defaults();
    config.refine_enabled = false;
    config.auto_enter = false;
    VoiceEditHarness harness(config);
    harness.probe().elevated = true;
    harness.probe().elevated_process = L"Weixin.exe";
    const std::size_t toasts_before = harness.ui().timed_messages.size();
    harness.RecordAndStop(91);
    harness.asr().on_final("我要去北京吃烤鸭");
    assert(harness.PumpUntil([&] {
        return harness.ui().timed_messages.size() > toasts_before;
    }));
    assert(harness.input().pasted_text.empty());  // 不粘贴
    assert(harness.ui().timed_messages.back() ==
           WithToastDuration(Tr(StringId::kPasteElevated, harness.language())));
    // 记录未写：紧接着的旧删除命令按 noInjection 拒绝（零退格）。
    const std::size_t toasts_mid = harness.ui().timed_messages.size();
    harness.RecordAndStop(92);
    harness.asr().on_final("删除刚才的");
    assert(harness.PumpUntil([&] {
        return harness.ui().timed_messages.size() > toasts_mid;
    }));
    assert(harness.input().sent_key_combos.empty());  // 无退格 = 记录确实未写
}

// ======================= targeted 编辑：协调器级 Fake 验证 =======================
// 与 macOS Tests/VoiceStickTests/CoordinatorFsmTests.swift 的 targeted 段同向量：
// 完整调用顺序（select → 读回 → 一次 delete/paste(false) → 恢复末尾 → 终验 → 更新）、
// 读回不符零修改、终验失败记录失效、stale generation 不覆盖新记录、off 仍拒绝盲改。

std::wstring Utf16FromUtf8ForTest(std::string_view text) {
    if (text.empty()) return {};
    const int length = MultiByteToWideChar(CP_UTF8, 0, text.data(),
                                           static_cast<int>(text.size()), nullptr, 0);
    std::wstring out(static_cast<std::size_t>(length), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()),
                        out.data(), length);
    return out;
}

std::string Utf8FromUtf16ForTest(std::wstring_view text) {
    if (text.empty()) return {};
    const int length = WideCharToMultiByte(CP_UTF8, 0, text.data(),
                                           static_cast<int>(text.size()), nullptr, 0,
                                           nullptr, nullptr);
    std::string out(static_cast<std::size_t>(length), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()),
                        out.data(), length, nullptr, nullptr);
    return out;
}

// 模拟焦点应用字段（UTF-16 文档 + 选区）。
class VoiceTargetedFakeField {
public:
    std::wstring doc;
    std::size_t sel_start = 0;  // UTF-16
    std::size_t sel_len = 0;

    // Backspace：选区非空删选区，否则删最后一个字符（surrogate 对整体）。
    void ApplyBackspace() {
        if (sel_len > 0) {
            doc.erase(sel_start, sel_len);
        } else if (!doc.empty()) {
            std::size_t count = 1;
            if (doc.size() >= 2 &&
                (doc[doc.size() - 1] & 0xFC00) == 0xDC00 &&   // low surrogate
                (doc[doc.size() - 2] & 0xFC00) == 0xD800) {  // high surrogate
                count = 2;
            }
            doc.erase(doc.size() - count, count);
        }
        sel_len = 0;
    }
};

// 剪贴板回读通道 fake（微信 4.2.0.8 MMUI 不暴露 UIA 的兜底读通道）：
// 默认读 fake 字段当前全文；available=false 模拟剪贴板不可用；script 非空时按
// 读取次数依次返回（模拟初读成功、终验读回旧文本的时序）。
class VoiceTargetedFakeClipboardReader : public IClipboardFieldReader {
public:
    bool ReadFieldFullText(std::string* out) override {
        ++reads;
        if (out == nullptr) return false;
        out->clear();
        if (!available || field == nullptr) return false;
        if (!script.empty()) {
            const std::size_t index =
                static_cast<std::size_t>(reads - 1) < script.size() ? reads - 1 : script.size() - 1;
            *out = script[index];
            return true;
        }
        *out = Utf8FromUtf16ForTest(field->doc);
        return true;
    }
    VoiceTargetedFakeField* field = nullptr;
    bool available = true;
    std::vector<std::string> script;
    int reads = 0;
};

class VoiceTargetedFakeFocusReader : public IFocusTextReader {
public:
    bool ReadFocusedField(VoiceEditFieldState* out) override {
        if (out == nullptr) return false;
        *out = VoiceEditFieldState{};
        if (!readable || field == nullptr) return false;
        constexpr std::size_t kTail = 512;
        const std::size_t tail_len = std::min(kTail, field->doc.size());
        const std::size_t tail_start = field->doc.size() - tail_len;
        out->readable = true;
        out->tail_text = Utf8FromUtf16ForTest(
            std::wstring_view(field->doc).substr(tail_start, tail_len));
        out->tail_utf16_length = tail_len;
        out->selection_collapsed = field->sel_len == 0;
        out->caret_at_end = field->sel_start + field->sel_len == field->doc.size();
        // 批次 1（字段内定位）：小字段 tail 覆盖全文，tail 相对偏移 = 绝对偏移。
        const std::size_t caret = field->sel_start + field->sel_len;
        out->caret_tail_utf16 = caret <= tail_start + tail_len && caret >= tail_start
                                    ? caret - tail_start
                                    : kCaretOutsideTail;
        return true;
    }
    // 批次 2（整框域）：Fake 读全文（测试字段都远小于 200k 上限）。
    bool ReadFocusedFieldFullText(VoiceEditFieldState* out) override {
        if (out == nullptr) return false;
        *out = VoiceEditFieldState{};
        ++fulltext_reads;
        // fulltext_truncated：超 200k 上限形态（生产置 full_truncated 且返回 false）。
        if (fulltext_truncated) {
            out->full_truncated = true;
            return false;
        }
        // fulltext_fail_streak：模拟微信 MMUI a11y 冷态（2026-11-04 实锤：树按需
        // 激活异步构建，前 N 次全文读失败后收敛为可用）。
        if (fulltext_fail_streak > 0) {
            --fulltext_fail_streak;
            return false;
        }
        if (!readable || field == nullptr) return false;
        out->readable = true;
        if (empty_field_newline && field->doc.empty()) {
            // Chromium 空 contenteditable：GetText 返回占位段落 "\n"（ZCode 真机
            // 实测；删空后终验 expected="" 与实际 "\n" 永不相等 → 误报未确认）。
            out->full_text = "\n";
            out->full_utf16_length = 1;
            out->full_truncated = false;
            out->selection_collapsed = true;
            out->caret_at_end = true;
            out->caret_abs_utf16 = 0;
            out->tail_text = "\n";
            out->tail_utf16_length = 1;
            out->caret_tail_utf16 = 0;
            return true;
        }
        out->full_text = Utf8FromUtf16ForTest(std::wstring_view(field->doc));
        out->full_utf16_length = field->doc.size();
        out->full_truncated = false;
        out->selection_collapsed = field->sel_len == 0;
        out->caret_at_end = field->sel_start + field->sel_len == field->doc.size();
        out->caret_abs_utf16 = field->sel_start + field->sel_len;
        // caret_missing：模拟微信形态——GetSelection 间歇失败读不到绝对光标
        //（选区状态未初始化），caret_abs/caret_tail 双哨兵。
        if (caret_missing) {
            out->caret_abs_utf16 = kCaretOutsideTail;
            out->caret_tail_utf16 = kCaretOutsideTail;
        }
        // 尾窗字段同步（既有消费方保持可用；小字段 tail = 全文）。
        constexpr std::size_t kTail = 512;
        const std::size_t tail_len = std::min(kTail, field->doc.size());
        const std::size_t tail_start = field->doc.size() - tail_len;
        out->tail_text = Utf8FromUtf16ForTest(
            std::wstring_view(field->doc).substr(tail_start, tail_len));
        out->tail_utf16_length = tail_len;
        out->caret_tail_utf16 = out->caret_abs_utf16 >= tail_start
                                    ? out->caret_abs_utf16 - tail_start
                                    : kCaretOutsideTail;
        return true;
    }
    VoiceTargetedFakeField* field = nullptr;
    bool readable = true;
    // caret_missing：ReadFocusedFieldFullText 强制 caret 哨兵（微信 GetSelection
    // 间歇失败形态）。
    bool caret_missing = false;
    // fulltext_fail_streak：全文读前 N 次失败后收敛（微信 a11y 冷态→热态形态）；
    // fulltext_reads：全文读取计数（断言重试次数）；fulltext_truncated：超上限形态。
    int fulltext_fail_streak = 0;
    int fulltext_reads = 0;
    bool fulltext_truncated = false;
    // empty_field_newline：模拟 Chromium 空 contenteditable 的 GetText——字段删空
    // 后读回 "\n"（占位段落）而不是空串。
    bool empty_field_newline = false;
};

class VoiceTargetedFakeEditor : public ITargetedFieldEditor {
public:
    // ---- 写/读分离（读回轮询，2026-11-04 对齐 macOS 780d1a2）----
    bool SelectTailRange(std::size_t tail_relative_start_utf16,
                         std::size_t length_utf16) override {
        if (field == nullptr || select_fails) return false;
        ops->push_back("select");
        // swallow_select：模拟 Chromium UIA Select() 返回 S_OK 但选区写零落地
        // （GetSelection 恒折叠光标，2026-11-04 复测 got_len=0 实锤形态）。
        if (swallow_select) return true;
        constexpr std::size_t kTail = 512;
        const std::size_t tail_len = std::min(kTail, field->doc.size());
        const std::size_t tail_start = field->doc.size() - tail_len;
        if (tail_relative_start_utf16 + length_utf16 > tail_len) return false;
        field->sel_start = tail_start + tail_relative_start_utf16;
        field->sel_len = length_utf16;
        return true;
    }
    bool SelectAbsoluteRange(std::size_t abs_start_utf16,
                             std::size_t length_utf16) override {
        if (field == nullptr || select_fails) return false;
        ops->push_back("select");
        if (swallow_select) return true;  // 同上：S_OK 但不落地
        if (abs_start_utf16 + length_utf16 > field->doc.size()) return false;
        field->sel_start = abs_start_utf16;
        field->sel_len = length_utf16;
        return true;
    }
    // 读回当前选中文本；stale_reads > 0 时返回漂移旧值并递减——模拟 Chromium 系
    // 目标选区写经 renderer 异步生效（写后前 N 次读回仍是写入前旧选区内容）。
    bool ReadSelectedText(std::string* selected_text) override {
        if (selected_text == nullptr || field == nullptr) return false;
        ops->push_back("read");
        if (stale_reads > 0) {
            --stale_reads;
            *selected_text = "北";  // 选区写未在目标落地（读回 ≠ target）
            return true;
        }
        *selected_text = Utf8FromUtf16ForTest(
            std::wstring_view(field->doc).substr(field->sel_start, field->sel_len));
        return true;
    }

    bool MoveCaretTo(std::size_t tail_relative_utf16) override {
        if (field == nullptr) return false;
        ++tail_moves;
        constexpr std::size_t kTail = 512;
        const std::size_t tail_len = std::min(kTail, field->doc.size());
        const std::size_t tail_start = field->doc.size() - tail_len;
        // 尾删前置光标移动（批次 1）：记录 op 与终验末尾恢复区分（end/move）。
        ops->push_back(tail_start + tail_relative_utf16 >= field->doc.size() ? "end" : "move");
        if (move_fails) return false;
        field->sel_start = tail_start + tail_relative_utf16;
        field->sel_len = 0;
        return true;
    }
    bool MoveCaretToEnd() override {
        ops->push_back("end");
        if (field == nullptr) return false;
        field->sel_start = field->doc.size();
        field->sel_len = 0;
        return true;
    }
    bool MoveCaretToAbsolute(std::size_t abs_utf16) override {
        if (field == nullptr) return false;
        ++abs_moves;
        ops->push_back(abs_utf16 >= field->doc.size() ? "end" : "abs");
        if (move_fails) return false;
        field->sel_start = abs_utf16;
        field->sel_len = 0;
        return true;
    }
    VoiceTargetedFakeField* field = nullptr;
    std::vector<std::string>* ops = nullptr;
    bool move_fails = false;  // 批次 1：模拟 UIA 移动失败（caret_move_failed 路径）
    // 整框域跳过 UIA 光标恢复的断言计数（2026-11-05：Chromium 上 Select() 会让
    // 后续字符输入失效）；批次 1 尾窗路径仍用 MoveCaretTo。
    int tail_moves = 0;
    int abs_moves = 0;
    // 读回轮询脚本（对齐 macOS Chromium 异步生效语义）：stale_reads = 尚未落地的
    // 读回次数（每次读回返回旧值并递减）；select_fails = 模拟 UIA 写选区失败。
    int stale_reads = 0;
    bool select_fails = false;
    // swallow_select：SelectTailRange/SelectAbsoluteRange 返回 true 但不落位选区
    // （模拟 Chromium UIA「S_OK no-op」，键盘选区兜底用例的触发开关）。
    bool swallow_select = false;
};

class VoiceTargetedInputInjector : public FakeInputInjector {
public:
    void Paste(const std::string& text, bool press_enter) override {
        FakeInputInjector::Paste(text, press_enter);
        if (field == nullptr) return;
        const std::wstring w = Utf16FromUtf8ForTest(text);
        field->doc.replace(field->sel_start, field->sel_len, w);
        field->sel_start += w.size();
        field->sel_len = 0;
        if (press_enter) {
            field->doc.push_back(L'\n');
            ++field->sel_start;
        }
    }
    void SendKeyCombo(const KeySpec& spec) override {
        FakeInputInjector::SendKeyCombo(spec);
        if (spec.display_text == "Backspace") {
            ops->push_back("backspace");
            if (swallow_backspace) {
                field->sel_len = 0;  // 吞掉注入：字段保持原样（终验失败路径）
            } else {
                field->ApplyBackspace();
            }
        }
    }
    // 全选粘贴整框替换（Ctrl+A 语义固定=全选，无光标算术）：fake 直接落全文。
    void ReplaceAllWithPaste(const std::string& text) override {
        FakeInputInjector::ReplaceAllWithPaste(text);
        if (paste_all_fails || field == nullptr) return;
        ops->push_back("paste_all");
        field->doc = Utf16FromUtf8ForTest(text);
        field->sel_start = field->doc.size();
        field->sel_len = 0;
    }
    VoiceTargetedFakeField* field = nullptr;
    std::vector<std::string>* ops = nullptr;
    bool swallow_backspace = false;
    // paste_all_fails：模拟全选粘贴未落地（焦点错/粘贴被忽略）——兜底拒绝路径。
    bool paste_all_fails = false;
};

class VoiceTargetedHarness {
public:
    explicit VoiceTargetedHarness(const AppConfig& config) : config_(config) {
        auto ble = std::make_unique<FakeBleCentral>();
        ble_ = ble.get();
        auto asr = std::make_unique<FakeAsrClient>();
        asr_ = asr.get();
        auto probe = std::make_unique<VoiceEditFakeForegroundProbe>();
        probe_ = probe.get();
        auto reader = std::make_unique<VoiceTargetedFakeFocusReader>();
        reader_ = reader.get();
        auto editor = std::make_unique<VoiceTargetedFakeEditor>();
        editor_ = editor.get();
        auto clip = std::make_unique<VoiceTargetedFakeClipboardReader>();
        clip_ = clip.get();
        coordinator_ = std::make_unique<VoiceStickCoordinator>(
            config_, std::move(ble), std::move(asr), &ui_, &input_);
        coordinator_->SetForegroundProbe(std::move(probe));
        coordinator_->SetFocusTextReader(std::move(reader));
        coordinator_->SetTargetedFieldEditor(std::move(editor));
        coordinator_->SetClipboardFieldReader(std::move(clip));
        reader_->field = &field_;
        editor_->field = &field_;
        editor_->ops = &ops_;
        clip_->field = &field_;
        input_.field = &field_;
        input_.ops = &ops_;
        coordinator_->SetUiDispatcher([this](std::function<void()> action) {
            std::lock_guard lock(queue_mutex_);
            queue_.push_back(std::move(action));
        });
        coordinator_->Start();
    }
    ~VoiceTargetedHarness() {
        if (coordinator_) coordinator_->Shutdown();
    }

    FakeBleCentral& ble() { return *ble_; }
    FakeAsrClient& asr() { return *asr_; }
    FakeUi& ui() { return ui_; }
    VoiceTargetedInputInjector& input() { return input_; }
    VoiceTargetedFakeField& field() { return field_; }
    std::vector<std::string>& ops() { return ops_; }
    VoiceTargetedFakeEditor& editor() { return *editor_; }
    VoiceTargetedFakeFocusReader& reader() { return *reader_; }
    VoiceTargetedFakeClipboardReader& clip_reader() { return *clip_; }
    VoiceEditFakeForegroundProbe& probe() { return *probe_; }
    VoiceStickCoordinator& coordinator() { return *coordinator_; }
    UiLanguage language() const { return EffectiveUiLanguage(config_.ui_language); }

    bool PumpOnce() {
        std::function<void()> action;
        {
            std::lock_guard lock(queue_mutex_);
            if (queue_.empty()) return false;
            action = std::move(queue_.front());
            queue_.erase(queue_.begin());
        }
        action();
        return true;
    }
    bool PumpUntil(const std::function<bool()>& done, int timeout_ms = 3000) {
        const auto deadline =
            std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
        while (true) {
            if (done()) return true;
            if (std::chrono::steady_clock::now() >= deadline) return done();
            if (!PumpOnce()) std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
    }
    void RecordAndStop(std::uint32_t session_id) {
        ble_->on_state_event("5A74", ButtonEvent("button_down", "primary", session_id));
        ble_->on_audio_frame("5A74", AudioDataFrame(session_id, 1));
        std::this_thread::sleep_for(std::chrono::milliseconds(520));
        ble_->on_state_event("5A74", ButtonEvent("button_up", "primary", session_id));
        ble_->on_audio_frame("5A74", EmptyEndFrame(session_id, 2));
    }
    bool PasteText(const std::string& text, std::uint32_t session_id) {
        RecordAndStop(session_id);
        asr_->on_final(text);
        return PumpUntil([this, text] { return input_.pasted_text == text; });
    }
    bool RunCommand(const std::string& command_text, std::uint32_t session_id,
                    int timeout_ms = 3000) {
        const std::size_t toasts_before = ui_.timed_messages.size();
        RecordAndStop(session_id);
        asr_->on_final(command_text);
        return PumpUntil(
            [this, toasts_before] { return ui_.timed_messages.size() > toasts_before; },
            timeout_ms);
    }
    // 直通协调器 UpdateConfig（清注入记录 + 代际 +1）：测试里唯一能赶在 200ms
    // 终验窗口前使在途回调变 stale 的触发源（会话路径受 500ms 最短时长约束）。
    void UpdateConfig(AppConfig config) { coordinator_->UpdateConfig(std::move(config)); }

private:
    AppConfig config_;
    FakeUi ui_;
    VoiceTargetedInputInjector input_;
    VoiceTargetedFakeField field_;
    std::vector<std::string> ops_;
    VoiceEditFakeForegroundProbe* probe_ = nullptr;
    VoiceTargetedFakeFocusReader* reader_ = nullptr;
    VoiceTargetedFakeEditor* editor_ = nullptr;
    VoiceTargetedFakeClipboardReader* clip_ = nullptr;
    FakeBleCentral* ble_ = nullptr;
    FakeAsrClient* asr_ = nullptr;
    std::mutex queue_mutex_;
    std::vector<std::function<void()>> queue_;
    std::unique_ptr<VoiceStickCoordinator> coordinator_;
};

std::string TargetedToast(const char* text) { return std::string(text) + ":3000"; }


// 批次 1（字段内定位）T9：尾删前置光标移动——光标在段中 → MoveCaretTo(anchorEnd)
// 轮询确认后退格；移动失败 → caret_move_failed 零退格、记录保留。
// TODO(win): 待 Windows 机编译+CTest 验证（与 macOS CoordinatorFsmTests T9 同语义）。
void TestVoiceEditCoordinatorCaretMove() {
    AppConfig config = AppConfig::Defaults();
    config.refine_enabled = false;
    config.auto_enter = false;
    VoiceTargetedHarness harness(config);
    assert(harness.PasteText("你好世界", 171));
    // 光标移到段中（1）→ P1c 锚 anchor_end=4 → move(4) → 退格 1 次删「界」。
    harness.field().sel_start = 1;
    harness.field().sel_len = 0;
    harness.ops().clear();
    assert(harness.RunCommand("删除", 172));
    // Fake 的 MoveCaretTo 记录规则：目标==字段末尾归一化为 "end"（anchor_end=4
    // == doc.size()），故期望 {"end","backspace"}；终态光标 4 == anchorEnd（与
    // macOS CoordinatorFsmTests T9 断言的 caretUTF16==4 同语义）。
    assert((harness.ops() == std::vector<std::string>{"end", "backspace"}));
    assert(harness.field().doc == L"你好世");
    assert(harness.field().sel_start == 4 && harness.field().sel_len == 0);
    assert(harness.field().doc == L"你好世");
    assert(harness.input().sent_key_combos.size() == 1);

    // 移动失败（Fake editor 拒绝）→ caret_move_failed，零退格、记录保留。
    VoiceTargetedHarness h2(config);
    assert(h2.PasteText("你好世界", 173));
    h2.field().sel_start = 1;
    h2.field().sel_len = 0;
    h2.editor().move_fails = true;
    h2.ops().clear();
    assert(h2.RunCommand("删除", 174));
    assert(std::find(h2.ops().begin(), h2.ops().end(), "backspace") == h2.ops().end());
    assert(h2.input().sent_key_combos.empty());
    assert(h2.field().doc == L"你好世界");  // 字段未被改动
    assert(h2.ui().timed_messages.back() ==
           TargetedToast(Tr(StringId::kVoiceEditCaretMoveFailed, h2.language()).c_str()));
    // 记录保留：解除移动失败后同命令重试直接生效（remaining 仍完整）。
    h2.editor().move_fails = false;
    h2.ops().clear();
    assert(h2.RunCommand("删除", 175));
    // 同上：anchor_end=4 == doc.size() → Fake 归一化记录 "end"。
    assert((h2.ops() == std::vector<std::string>{"end", "backspace"}));
    assert(h2.field().doc == L"你好世");
}

// 基本删除：选区 → 读回 → 一次 Backspace → 恢复末尾 → 终验 → 记录更新；
// 命令轮不 Paste 指令本身；第二次 targeted 命令基于更新后的 remaining 继续执行。
void TestTargetedCoordinatorDelete() {
    AppConfig config = AppConfig::Defaults();
    config.refine_enabled = false;
    config.auto_enter = false;
    VoiceTargetedHarness harness(config);
    harness.field().doc = L"";
    assert(harness.PasteText("我去北京上班", 121));
    // 粘贴后 fake 字段与记录一致（reader 从字段读，tail=全文）。
    harness.ops().clear();
    assert(harness.RunCommand("删除刚才的北京", 122));
    assert((harness.ops() == std::vector<std::string>{"select", "read", "backspace"}));
    assert(harness.input().sent_key_combos.size() == 1);
    assert(harness.input().pasted_text == "我去北京上班");  // 命令轮不粘贴
    assert(harness.field().doc == L"我去上班");
    std::string expected = Tr(StringId::kVoiceTargetedDeleted, harness.language());
    const auto marker = expected.find("%d");
    expected.replace(marker, 2, "2");
    assert(harness.ui().timed_messages.back() == TargetedToast(expected.c_str()));

    // 记录已更新（remaining="我去上班"）：第二次删「上班」→ 字段「我去」。
    harness.ops().clear();
    assert(harness.RunCommand("删除刚才的上班", 123));
    assert((harness.ops() == std::vector<std::string>{"select", "read", "backspace"}));
    assert(harness.field().doc == L"我去");
}

// 替换：paste(pressEnter=false) + 终验新文本。
void TestTargetedCoordinatorReplace() {
    AppConfig config = AppConfig::Defaults();
    config.refine_enabled = false;
    config.auto_enter = false;
    VoiceTargetedHarness harness(config);
    assert(harness.PasteText("我去北京上班", 131));
    assert(harness.RunCommand("把刚才的北京改成上海", 132));
    assert(harness.input().pasted_text == "上海");
    assert(harness.input().pasted_enter == false);
    assert(harness.field().doc == L"我去上海上班");
    std::string expected = Tr(StringId::kVoiceTargetedReplaced, harness.language());
    const auto marker = expected.find("%d");
    expected.replace(marker, 2, "2");
    assert(harness.ui().timed_messages.back() == TargetedToast(expected.c_str()));
}

// auto_enter 换行保留：字段「你好世界\n」，删「世界」→ 「你好\n」。
void TestTargetedCoordinatorKeepsAutoEnterNewline() {
    AppConfig config = AppConfig::Defaults();
    config.refine_enabled = false;
    config.auto_enter = true;
    VoiceTargetedHarness harness(config);
    assert(harness.PasteText("你好世界", 141));
    assert(harness.field().doc == L"你好世界\n");
    assert(harness.RunCommand("删除刚才的世界", 142));
    assert(harness.field().doc == L"你好\n");
}

// 选区读回不符用例已由 TestTargetedCoordinatorReadbackPollExhausts 覆盖
// （2026-11-04 读回轮询改造：drift 恒漂移 = stale_reads 耗尽语义的特例）。

// 读回轮询收敛（Chromium 异步生效，对齐 macOS 780d1a2）：选区写经 renderer
// 异步落地，前 2 次读回仍是旧值，第 3 次读回命中后才执行动作——写一次选区、
// 轮询只追加读操作；原生目标（stale_reads=0）首次读即命中，零重试。
void TestTargetedCoordinatorReadbackPollConverges() {
    AppConfig config = AppConfig::Defaults();
    config.refine_enabled = false;
    config.auto_enter = false;
    VoiceTargetedHarness harness(config);
    assert(harness.PasteText("我去北京上班", 221));
    harness.editor().stale_reads = 2;
    harness.ops().clear();
    assert(harness.RunCommand("删除刚才的北京", 222));
    // 1 次写选区 + 3 次读回（前 2 次旧值）→ 命中 → 一次 Backspace → 终验。
    // 整框域不做 UIA 光标恢复（Chromium Select() 会让后续输入失效），故无 "end"。
    assert((harness.ops() == std::vector<std::string>{"select", "read", "read", "read",
                                                      "backspace"}));
    assert(harness.input().sent_key_combos.size() == 1);
    assert(harness.field().doc == L"我去上班");
    std::string expected = Tr(StringId::kVoiceTargetedDeleted, harness.language());
    const auto marker = expected.find("%d");
    expected.replace(marker, 2, "2");
    assert(harness.ui().timed_messages.back() == TargetedToast(expected.c_str()));
}

// 读回轮询耗尽：目标选区写彻底不生效（5 次读回全旧值）→ 零改动拒绝（零退格/
// 零粘贴、恢复末尾光标、TextChanged toast）；字段未被改动 → 记录保留，同命令
// 重试直接生效（安全模型：验证不过绝不盲改）。
void TestTargetedCoordinatorReadbackPollExhausts() {
    AppConfig config = AppConfig::Defaults();
    config.refine_enabled = false;
    config.auto_enter = false;
    VoiceTargetedHarness harness(config);
    assert(harness.PasteText("我去北京上班", 231));
    harness.editor().stale_reads = 99;
    harness.ops().clear();
    assert(harness.RunCommand("删除刚才的北京", 232));
    // UIA 写路径耗尽（5 次读回全旧值）→ 整框重写兜底（ValuePattern.SetValue）
    // 成功 → 终验通过（整框域不做 UIA 光标恢复 → 无 "end"）。
    assert((harness.ops() ==
            std::vector<std::string>{"select", "read", "read", "read", "read", "read",
                                     "paste_all"}));
    assert(harness.field().doc == L"我去上班");
    std::string expected_deleted = Tr(StringId::kVoiceTargetedDeleted, harness.language());
    {
        const auto marker = expected_deleted.find("%d");
        expected_deleted.replace(marker, 2, "2");
    }
    assert(harness.ui().timed_messages.back() == TargetedToast(expected_deleted.c_str()));
    // 记录已更新（remaining="我去上班"）：再删「上班」走 UIA 原生路径直命中。
    harness.editor().stale_reads = 0;
    harness.ops().clear();
    assert(harness.RunCommand("删除刚才的上班", 233));
    assert((harness.ops() == std::vector<std::string>{"select", "read", "backspace"}));
    assert(harness.field().doc == L"我去");
}

// 兜底层级：整框重写（ValuePattern.SetValue）优先——Chromium 目标选区读写
// 通道全死时（2026-11-04 ZCode 实测 Select() 写与 GetSelection 读均失效），
// 整框重写不依赖选区通道，正是「对整个输入框内容进行编辑」的用户语义。
void TestTargetedCoordinatorWholeFieldRewriteSucceeds() {
    AppConfig config = AppConfig::Defaults();
    config.refine_enabled = false;
    config.auto_enter = false;
    VoiceTargetedHarness harness(config);
    assert(harness.PasteText("我去北京上班", 281));
    harness.editor().swallow_select = true;
    harness.ops().clear();
    assert(harness.RunCommand("删除刚才的北京", 282));
    // UIA 选区写耗尽（read×5）→ 全选粘贴整框替换（paste_all）→ 终验通过。
    assert(std::find(harness.ops().begin(), harness.ops().end(), "paste_all") !=
           harness.ops().end());
    assert(harness.field().doc == L"我去上班");
    std::string expected = Tr(StringId::kVoiceTargetedDeleted, harness.language());
    const auto marker = expected.find("%d");
    expected.replace(marker, 2, "2");
    assert(harness.ui().timed_messages.back() == TargetedToast(expected.c_str()));
    // 无键盘选区序列（整框重写优先于键盘兜底）。
    assert(std::find(harness.input().sent_key_combos.begin(),
                     harness.input().sent_key_combos.end(),
                     "Ctrl+End") == harness.input().sent_key_combos.end());
    // swallow 解除后回归 UIA 原生路径（原生目标零回归底线）。
    harness.editor().swallow_select = false;
    harness.ops().clear();
    assert(harness.RunCommand("删除刚才的上班", 283));
    assert((harness.ops() == std::vector<std::string>{"select", "read", "backspace"}));
    assert(harness.field().doc == L"我去");
}

// caret 缺失（微信 GetSelection 间歇失败，选区状态未初始化 → caret_abs 哨兵）：
// 整框替换不依赖光标——不再被「无法校验光标」门槛拒绝，跳过 recent 域直接整框域。
void TestTargetedCoordinatorCaretMissingWholeFieldRewrite() {
    AppConfig config = AppConfig::Defaults();
    config.refine_enabled = false;
    config.auto_enter = false;
    VoiceTargetedHarness harness(config);
    assert(harness.PasteText("我去北京上班", 311));
    harness.reader().caret_missing = true;
    harness.ops().clear();
    assert(harness.RunCommand("删除刚才的北京", 312));
    assert((harness.ops() == std::vector<std::string>{"select", "read", "backspace"}));
    assert(harness.field().doc == L"我去上班");
    std::string expected = Tr(StringId::kVoiceTargetedDeleted, harness.language());
    const auto marker = expected.find("%d");
    expected.replace(marker, 2, "2");
    assert(harness.ui().timed_messages.back() == TargetedToast(expected.c_str()));
}

// 冷态重试（微信 MMUI a11y 树按需激活，2026-11-04 实锤：闲置后树被回收，首次
// 查询触发异步构建，单次查询拿不到 TextPattern）：全文读不可用按 100/200/400/
// 800ms 重试等树建好，streak 内收敛 → 编辑正常执行；验证语义零放宽。
void TestTargetedCoordinatorFieldRereadRecovers() {
    AppConfig config = AppConfig::Defaults();
    config.refine_enabled = false;
    config.auto_enter = false;
    VoiceTargetedHarness harness(config);
    assert(harness.PasteText("我去北京上班", 331));
    harness.reader().fulltext_fail_streak = 3;  // 首读 + 2 次重试失败，第 4 次收敛
    harness.ops().clear();
    assert(harness.RunCommand("删除刚才的北京", 332));
    // 读取计数 = 接管链 4 次（首读 + 3 次重试，第 4 次收敛）+ 终验读回 1 次。
    assert(harness.reader().fulltext_reads == 5);
    assert((harness.ops() == std::vector<std::string>{"select", "read", "backspace"}));
    assert(harness.field().doc == L"我去上班");
    std::string expected = Tr(StringId::kVoiceTargetedDeleted, harness.language());
    const auto marker = expected.find("%d");
    expected.replace(marker, 2, "2");
    assert(harness.ui().timed_messages.back() == TargetedToast(expected.c_str()));
}

// 冷态重试耗尽（树始终不暴露）：按 verify_unavailable 拒绝——零写入、字段零改动
//（安全模型：验证不过绝不盲改）。
void TestTargetedCoordinatorFieldRereadExhaustedRejects() {
    AppConfig config = AppConfig::Defaults();
    config.refine_enabled = false;
    config.auto_enter = false;
    VoiceTargetedHarness harness(config);
    assert(harness.PasteText("我去北京上班", 333));
    harness.reader().fulltext_fail_streak = 999;  // 恒冷
    harness.clip_reader().available = false;      // 剪贴板通道也不可用（全通道拒绝）
    harness.ops().clear();
    assert(harness.RunCommand("删除刚才的北京", 334, 6000));
    assert(harness.reader().fulltext_reads == 5);  // 首读 + 4 次重试
    assert(harness.ops().empty());                 // 零写入
    assert(harness.field().doc == L"我去北京上班");
    assert(harness.ui().timed_messages.back() ==
           TargetedToast(Tr(StringId::kVoiceEditUnreadable, harness.language()).c_str()));
}

// full_truncated（超 200k 上限）不走冷态重试（重试救不了超长）：单次读取即拒。
void TestTargetedCoordinatorFieldTruncatedNoReread() {
    AppConfig config = AppConfig::Defaults();
    config.refine_enabled = false;
    config.auto_enter = false;
    VoiceTargetedHarness harness(config);
    assert(harness.PasteText("我去北京上班", 335));
    harness.reader().fulltext_truncated = true;
    harness.ops().clear();
    assert(harness.RunCommand("删除刚才的北京", 336));
    assert(harness.reader().fulltext_reads == 1);  // 无重试
    assert(harness.ops().empty());
    assert(harness.field().doc == L"我去北京上班");
}

// 剪贴板回读 fallback（微信 4.2.0.8 MMUI 不暴露 UIA，路线 A「标志点火 + 重启」
// 已真机证伪）：UIA 全文读不可用（重试耗尽）→ 剪贴板通道（Ctrl+A/C）读全文 →
// 整框域替换 → 终验同样走剪贴板读回 → ok。
void TestTargetedCoordinatorClipboardFallbackRewriteSucceeds() {
    AppConfig config = AppConfig::Defaults();
    config.refine_enabled = false;
    config.auto_enter = false;
    VoiceTargetedHarness harness(config);
    assert(harness.PasteText("我去北京上班", 341));
    harness.reader().fulltext_fail_streak = 999;  // UIA 恒不可用（微信形态）
    harness.editor().select_fails = true;         // UIA 选区写也不可用（微信形态）
    harness.ops().clear();
    assert(harness.RunCommand("删除刚才的北京", 342, 6000));
    // 两次读取（接管初读 + 终验读回）；构造替换文本复用接管阶段的全文，
    // 避免第三次全选闪烁。
    assert(harness.clip_reader().reads == 2);
    assert(std::find(harness.ops().begin(), harness.ops().end(), "paste_all") !=
           harness.ops().end());
    assert(harness.field().doc == L"我去上班");
    std::string expected = Tr(StringId::kVoiceTargetedDeleted, harness.language());
    const auto marker = expected.find("%d");
    expected.replace(marker, 2, "2");
    assert(harness.ui().timed_messages.back() == TargetedToast(expected.c_str()));
}

// 剪贴板通道也不可用（剪贴板被占用/目标不响应 Ctrl+C）：重试耗尽后
// verify_unavailable 拒绝——零写入、字段零改动。
void TestTargetedCoordinatorClipboardFallbackUnavailableRejects() {
    AppConfig config = AppConfig::Defaults();
    config.refine_enabled = false;
    config.auto_enter = false;
    VoiceTargetedHarness harness(config);
    assert(harness.PasteText("我去北京上班", 343));
    harness.reader().fulltext_fail_streak = 999;
    harness.clip_reader().available = false;
    harness.ops().clear();
    assert(harness.RunCommand("删除刚才的北京", 344, 6000));
    assert(harness.reader().fulltext_reads == 5);  // 首读 + 4 次重试
    assert(harness.ops().empty());
    assert(harness.field().doc == L"我去北京上班");
    assert(harness.ui().timed_messages.back() ==
           TargetedToast(Tr(StringId::kVoiceEditUnreadable, harness.language()).c_str()));
}

// 剪贴板读到的全文不含目标：域解析拒绝，零写入（绝不盲改）。
void TestTargetedCoordinatorClipboardFallbackMismatchRejects() {
    AppConfig config = AppConfig::Defaults();
    config.refine_enabled = false;
    config.auto_enter = false;
    VoiceTargetedHarness harness(config);
    assert(harness.PasteText("我去北京上班", 345));
    harness.reader().fulltext_fail_streak = 999;
    harness.clip_reader().script = {"完全无关的内容"};
    harness.ops().clear();
    assert(harness.RunCommand("删除刚才的北京", 346, 6000));
    assert(harness.ops().empty());
    assert(harness.field().doc == L"我去北京上班");
}

// 剪贴板终验读回旧文本（粘贴未落地）：result_unconfirmed，不伪造成功。
void TestTargetedCoordinatorClipboardFinalVerifyMismatch() {
    AppConfig config = AppConfig::Defaults();
    config.refine_enabled = false;
    config.auto_enter = false;
    VoiceTargetedHarness harness(config);
    assert(harness.PasteText("我去北京上班", 347));
    harness.reader().fulltext_fail_streak = 999;
    harness.editor().select_fails = true;  // UIA 选区写也不可用（微信形态）
    // 接管与构造替换文本读回旧全文；终验仍读回旧全文（粘贴未落地）。
    harness.clip_reader().script = {"我去北京上班", "我去北京上班", "我去北京上班"};
    harness.ops().clear();
    assert(harness.RunCommand("删除刚才的北京", 348, 8000));
    assert(harness.ui().timed_messages.back() ==
           TargetedToast(Tr(StringId::kVoiceTargetedUnconfirmed, harness.language()).c_str()));
}

// domain_mode=whole_field（新默认）：刚说完的话也在**整个输入框**检索——即使
// recent 域可唯一命中，整框有两处「北京」时按整框规则追问「第几个」；旧行为
// （recent_first）会直接改 recent 那处。同时验证该模式不构建 recent 域，
// scope_seconds 时间窗对 targeted 不再生效。
void TestTargetedWholeFieldScopeIgnoresRecent() {
    AppConfig config = AppConfig::Defaults();
    config.refine_enabled = false;
    config.auto_enter = false;
    assert(config.voice_edit.domain_mode == VoiceEditDomainMode::kWholeField);
    VoiceTargetedHarness harness(config);
    assert(harness.PasteText("我去北京上班", 351));
    // 用户手动追加第二处「北京」：整框两处，recent（remaining）仍唯一。
    harness.field().doc = L"我去北京上班，北京很好";
    harness.field().sel_start = harness.field().doc.size();
    harness.field().sel_len = 0;
    harness.ops().clear();
    assert(harness.RunCommand("把北京改成上海", 352));
    // 整框两处 → 追问「第几个」，零写入、字段不变。
    assert(harness.ops().empty());
    assert(harness.field().doc == L"我去北京上班，北京很好");
    assert(harness.ui().timed_messages.back().find("北京") != std::string::npos);

    // 对比：recent_first 同场景直接改 recent 唯一命中的那处（旧行为回归）。
    AppConfig recent_config = AppConfig::Defaults();
    recent_config.refine_enabled = false;
    recent_config.auto_enter = false;
    recent_config.voice_edit.domain_mode = VoiceEditDomainMode::kRecentFirst;
    VoiceTargetedHarness recent_harness(recent_config);
    assert(recent_harness.PasteText("我去北京上班", 353));
    recent_harness.field().doc = L"我去北京上班，北京很好";
    recent_harness.field().sel_start = recent_harness.field().doc.size();
    recent_harness.field().sel_len = 0;
    recent_harness.ops().clear();
    assert(recent_harness.RunCommand("把北京改成上海", 354));
    assert(recent_harness.field().doc == L"我去上海上班，北京很好");
}

// 批量替换「全部」：整个输入框两处「北京」都改成「上海」（一次整框粘贴）。
void TestTargetedBatchReplaceAll() {
    AppConfig config = AppConfig::Defaults();
    config.refine_enabled = false;
    config.auto_enter = false;
    VoiceTargetedHarness harness(config);
    assert(harness.PasteText("北京很好", 361));
    harness.field().doc = L"北京很好，北京很美";
    harness.field().sel_start = harness.field().doc.size();
    harness.field().sel_len = 0;
    harness.ops().clear();
    assert(harness.RunCommand("把北京全部改成上海", 362));
    assert(harness.field().doc == L"上海很好，上海很美");
    assert(std::find(harness.ops().begin(), harness.ops().end(), "paste_all") !=
           harness.ops().end());
}

// 批量替换范围「第一个到第二个」：只改前两处，第三处保留。
void TestTargetedBatchReplaceRange() {
    AppConfig config = AppConfig::Defaults();
    config.refine_enabled = false;
    config.auto_enter = false;
    VoiceTargetedHarness harness(config);
    assert(harness.PasteText("北京一", 363));
    harness.field().doc = L"北京一，北京二，北京三";
    harness.field().sel_start = harness.field().doc.size();
    harness.field().sel_len = 0;
    harness.ops().clear();
    assert(harness.RunCommand("把第一个到第二个北京改成上海", 364));
    assert(harness.field().doc == L"上海一，上海二，北京三");
}

// 「全部」匹配超过 50 处：拒绝（防高频词误伤），零写入。
void TestTargetedBatchTooManyRejects() {
    AppConfig config = AppConfig::Defaults();
    config.refine_enabled = false;
    config.auto_enter = false;
    VoiceTargetedHarness harness(config);
    assert(harness.PasteText("北京", 365));
    std::wstring many;
    for (int i = 0; i < 51; ++i) many += L"北京";
    harness.field().doc = many;
    harness.field().sel_start = harness.field().doc.size();
    harness.field().sel_len = 0;
    harness.ops().clear();
    assert(harness.RunCommand("把北京全部改成上海", 366, 6000));
    assert(harness.ops().empty());
    assert(harness.field().doc == many);  // 字段零改动
}

// 批量删除导致字段清空：拒绝并提示（决策：不支持删除全部内容），零写入。
void TestTargetedBatchDeleteAllRejects() {
    AppConfig config = AppConfig::Defaults();
    config.refine_enabled = false;
    config.auto_enter = false;
    VoiceTargetedHarness harness(config);
    assert(harness.PasteText("北京北京北京", 367));
    harness.field().doc = L"北京北京北京";
    harness.field().sel_start = harness.field().doc.size();
    harness.field().sel_len = 0;
    harness.ops().clear();
    assert(harness.RunCommand("把北京全部删掉", 368, 6000));
    assert(harness.ops().empty());
    assert(harness.field().doc == L"北京北京北京");  // 字段零改动
}

// 光标结构化删除：删光标所在句（含句末标点），不依赖语音输入记录。
void TestCaretDeleteSentence() {
    AppConfig config = AppConfig::Defaults();
    config.refine_enabled = false;
    config.auto_enter = false;
    VoiceTargetedHarness harness(config);
    assert(harness.PasteText("第一句。第二句。第三句。第四句。", 371));
    harness.field().sel_start = 5;  // 「第二句」中间
    harness.field().sel_len = 0;
    harness.ops().clear();
    assert(harness.RunCommand("删掉这句话", 372));
    assert(harness.field().doc == L"第一句。第三句。第四句。");
}

// 无光标（微信剪贴板通道）：明确拒绝，不降级为「删最后一句」。
void TestCaretDeleteNoCaretRejects() {
    AppConfig config = AppConfig::Defaults();
    config.refine_enabled = false;
    config.auto_enter = false;
    VoiceTargetedHarness harness(config);
    assert(harness.PasteText("第一句。第二句。第三句。第四句。", 375));
    harness.reader().caret_missing = true;
    harness.ops().clear();
    assert(harness.RunCommand("删掉这句话", 376, 6000));
    assert(harness.ops().empty());
    assert(harness.field().doc == L"第一句。第二句。第三句。第四句。");
}

// 「删掉这句话」整段只有一句（无句末标点）→ 允许删空（清空输入框）。
// 与批量「全部删掉」不同：光标位置明确，删空是用户意图。
void TestCaretDeleteAllAllowed() {
    AppConfig config = AppConfig::Defaults();
    config.refine_enabled = false;
    config.auto_enter = false;
    VoiceTargetedHarness harness(config);
    assert(harness.PasteText("版本3.14发布了，谢谢", 377));
    harness.field().sel_start = 5;
    harness.field().sel_len = 0;
    harness.ops().clear();
    assert(harness.RunCommand("删掉这句话", 378, 6000));
    assert(harness.field().doc.empty());  // 允许删空
}

// 整框域（批量/结构化删除/替换）不做 UIA 光标恢复：ReplaceAllWithPaste 已把
// 光标放在自然位置；UIA TextRange.Select() 在 Chromium contenteditable 上会让
// 后续字符输入失效（2026-11-05 真机复刻：ZCode 删空后无法继续输入，UIA 焦点
// 仍报在 Edit，但 SendInput 字符被吞；对照组不做 MoveCaret 时输入正常）。
void TestWholeFieldSkipsUiaCaretRestore() {
    AppConfig config = AppConfig::Defaults();
    config.refine_enabled = false;
    config.auto_enter = false;
    VoiceTargetedHarness harness(config);
    assert(harness.PasteText("版本3.14发布了，谢谢", 381));
    harness.field().sel_start = 5;
    harness.field().sel_len = 0;
    harness.ops().clear();
    harness.editor().abs_moves = 0;
    assert(harness.RunCommand("删掉这句话", 382, 6000));
    assert(harness.field().doc.empty());       // 删空仍生效
    assert(harness.editor().abs_moves == 0);   // 未调用 MoveCaretToAbsolute
}

// 删空终验：Chromium 空 contenteditable 的 GetText 返回占位换行 "\n"（ZCode
// 真机实测），期望空串必须判一致——否则轮询 5 次后误报「修改结果未能确认」
//（2026-11-05 用户实报：删空成功、光标正常，但浮窗显示未能确认）。
void TestCaretDeleteAllPlaceholderNewlineVerifies() {
    AppConfig config = AppConfig::Defaults();
    config.refine_enabled = false;
    config.auto_enter = false;
    VoiceTargetedHarness harness(config);
    assert(harness.PasteText("版本3.14发布了，谢谢", 383));
    harness.field().sel_start = 5;
    harness.field().sel_len = 0;
    harness.reader().empty_field_newline = true;
    harness.ops().clear();
    assert(harness.RunCommand("删掉这句话", 384, 6000));
    assert(harness.field().doc.empty());  // 删空仍生效
    const std::string unconfirmed =
        TargetedToast(Tr(StringId::kVoiceTargetedUnconfirmed, harness.language()).c_str());
    for (const auto& toast : harness.ui().timed_messages) {
        assert(toast != unconfirmed);
    }
}

// 全兜底失败（全选粘贴未落地）：Ctrl+End 恢复 + fieldMismatch，
// 零改动、记录保留（安全模型：验证不过绝不盲改）。
void TestTargetedCoordinatorAllFallbacksFailRejects() {
    AppConfig config = AppConfig::Defaults();
    config.refine_enabled = false;
    config.auto_enter = false;
    VoiceTargetedHarness harness(config);
    assert(harness.PasteText("我去北京上班", 291));
    harness.editor().swallow_select = true;
    harness.input().paste_all_fails = true;
    harness.ops().clear();
    assert(harness.RunCommand("删除刚才的北京", 292, 6000));
    assert(std::find(harness.ops().begin(), harness.ops().end(), "backspace") ==
           harness.ops().end());
    assert(harness.field().doc == L"我去北京上班");  // 零改动
    // 粘贴未落地 = still_old → 记录保留 + 「结果未确认」提示（窗末分类语义）。
    assert(harness.ui().timed_messages.back() ==
           TargetedToast(Tr(StringId::kVoiceTargetedUnconfirmed, harness.language()).c_str()));
    // 记录保留：开关全关后同命令重试，UIA 原生路径直接生效。
    harness.editor().swallow_select = false;
    harness.input().paste_all_fails = false;
    harness.ops().clear();
    assert(harness.RunCommand("删除刚才的北京", 293, 3000));
    assert(harness.field().doc == L"我去上班");
}

// 终验不符（应用吞掉退格）：不重试、提示检查；动作未落地（字段仍为动作前
// 原样 → still_old）按 §17.2-7 2026-10-31 修订**记录保留**，允许同命令直接
// 重试（与 macOS 同构：VoiceStickCoordinator.swift "记录保留，允许同命令直接
// 重试"；Mac 侧批次 2 已按此语义更新对应用例「未落地重试 select(2,0)」）。
void TestTargetedCoordinatorFinalVerifyFailsInvalidates() {
    AppConfig config = AppConfig::Defaults();
    config.refine_enabled = false;
    config.auto_enter = false;
    VoiceTargetedHarness harness(config);
    assert(harness.PasteText("我去北京上班", 161));
    harness.input().swallow_backspace = true;
    assert(harness.RunCommand("删除刚才的北京", 162));
    assert(harness.ui().timed_messages.back() ==
           TargetedToast(Tr(StringId::kVoiceTargetedUnconfirmed, harness.language()).c_str()));
    // 记录保留（动作未落地）：swallow 关闭后同命令重试直接生效（批次 2 整框域
    // 绝对坐标路径：绝对选区 → 退格；整框域不做 UIA 光标恢复 → 无 "abs"）。
    harness.input().swallow_backspace = false;
    harness.ops().clear();
    assert(harness.RunCommand("删除刚才的北京", 163));
    assert((harness.ops() == std::vector<std::string>{"select", "read", "backspace"}));
    assert(harness.field().doc == L"我去上班");
}

// verify_mode=off 且 UIA 不可读：targeted 恒 verified → 拒绝（严禁盲改）。
void TestTargetedCoordinatorOffModeUnreadableRejects() {
    AppConfig config = AppConfig::Defaults();
    config.refine_enabled = false;
    config.auto_enter = false;
    config.voice_edit.verify_mode = VoiceEditVerifyMode::kOff;
    VoiceTargetedHarness harness(config);
    harness.reader().readable = false;
    harness.clip_reader().available = false;  // 剪贴板通道也不可用（严禁盲改）
    assert(harness.PasteText("我去北京上班", 171));
    assert(harness.RunCommand("删除刚才的北京", 172));
    assert(harness.input().sent_key_combos.empty());
    assert(harness.ui().timed_messages.back() ==
           TargetedToast(Tr(StringId::kVoiceEditUnreadable, harness.language()).c_str()));
}

// stale generation：命令执行后、终验前发生新注入 → 旧回调不覆盖新记录。
void TestTargetedCoordinatorStaleGeneration() {
    AppConfig config = AppConfig::Defaults();
    config.refine_enabled = false;
    config.auto_enter = false;
    VoiceTargetedHarness harness(config);
    assert(harness.PasteText("我去北京上班", 181));
    // 只泵到 backspace 已发、延时终验（200ms）未触发。
    harness.RecordAndStop(182);
    harness.asr().on_final("删除刚才的北京");
    assert(harness.PumpUntil([&] { return harness.input().sent_key_combos.size() == 1; }));
    // Windows 时序事实：会话最短 500ms（kMinimumRecordingDurationSeconds），下一次
    // 注入最早 +520ms 落地，必然晚于 +200ms 终验——macOS 测试「注入先于终验触发
    // stale」的时序在本平台经会话路径不可达。真实可赶在终验前的 stale 触发源是
    // UpdateConfig（清记录 + 代际 +1，macOS 同款语义），借它使在途终验失效。
    harness.UpdateConfig(config);
    // 新注入（覆盖记录、代际再 +1）。stale 终验被丢弃（光标未回末尾），
    // 直接重置 fake 字段为干净的新注入态。
    assert(harness.PasteText("全新输入", 183));
    harness.field().doc = L"全新输入";
    harness.field().sel_start = 4;
    harness.field().sel_len = 0;
    // 等过 200ms 终验窗口：stale 回调被丢弃（无 "end" op、无成功 toast）。
    std::this_thread::sleep_for(std::chrono::milliseconds(400));
    while (harness.PumpOnce()) {
    }
    assert((harness.ops() == std::vector<std::string>{"select", "read", "backspace"}));
    std::string expected = Tr(StringId::kVoiceTargetedDeleted, harness.language());
    for (const auto& toast : harness.ui().timed_messages) {
        assert(toast.find(expected.substr(0, expected.find("%d"))) == std::string::npos);
    }
    // 新记录未被旧 new_remaining 覆盖：基于「全新输入」再编辑可用。
    assert(harness.RunCommand("删除刚才的全新", 184));
    assert(harness.field().doc == L"输入");
}

// 旧解析器优先：「删除刚才的」仍走旧整段删除（退格×N，不走 targeted 选区）。
void TestTargetedCoordinatorOldParserPriority() {
    AppConfig config = AppConfig::Defaults();
    config.refine_enabled = false;
    config.auto_enter = true;
    VoiceTargetedHarness harness(config);
    assert(harness.PasteText("你好世界", 191));
    harness.ops().clear();
    assert(harness.RunCommand("删除刚才的", 192));
    assert(harness.input().sent_key_combos.size() == 5);  // 4 字 + 换行
    assert(std::find(harness.ops().begin(), harness.ops().end(), "select") ==
           harness.ops().end());
}

// 无作用域简写 → 普通文本上屏；invalid 结构 → 吞掉提示、不粘贴。
void TestTargetedCoordinatorScopeAndInvalid() {
    AppConfig config = AppConfig::Defaults();
    config.refine_enabled = false;
    config.auto_enter = false;
    VoiceTargetedHarness harness(config);
    assert(harness.PasteText("把北京改成上海", 201));  // 非指令：作为正文
    assert(harness.input().pasted_text == "把北京改成上海");
    assert(harness.PasteText("我去北京上班", 202));
    assert(harness.RunCommand("把刚才的改成上海", 203));  // invalid：吞掉不粘贴
    assert(harness.input().pasted_text == "我去北京上班");
    assert(harness.ui().timed_messages.back() ==
           TargetedToast(Tr(StringId::kVoiceTargetedInvalid, harness.language()).c_str()));
}

// 用户实报场景：两轮独立语音，自然简写在目标存在时执行，无目标时回退普通文本。
void TestTargetedCoordinatorUnscopedReplace() {
    AppConfig config = AppConfig::Defaults();
    config.refine_enabled = false;
    config.auto_enter = false;
    VoiceTargetedHarness harness(config);
    assert(harness.PasteText("我今天早上九点去北京上班。", 206));
    assert(harness.RunCommand("把北京改成上海。", 207));
    assert(harness.field().doc == L"我今天早上九点去上海上班。");
    assert(harness.input().pasted_text == "上海");
    // 最近注入已是“我今天早上九点去上海上班。”，杭州指令中的“上海”虽存在，但目标
    // “广州”不存在时必须作为普通正文，不得吞掉或误改。
    assert(harness.PasteText("把广州改成杭州", 208));
    assert(harness.input().pasted_text == "把广州改成杭州");
    // 整框域不再做 UIA 光标恢复（Chromium TextRange.Select 会让后续字符输入
    // 失效，2026-11-05 真机复刻）：第一次替换走 UIA 选区路径后光标留在编辑点
    //（「上海」之后），后续普通正文粘贴落在这里——不再跳到全文末尾。
    assert(harness.field().doc == L"我今天早上九点去上海把广州改成杭州上班。");
}

// 长文档终验：tail 恰为 512 窗口、替换变长使 expected_tail=514（>512）时，公共后缀
// 比较必须判成功并更新记录（修复前 tail.size() >= expected_tail.size() 必误判
// resultUnconfirmed）。
void TestTargetedCoordinatorLongDocLengtheningReplace() {
    AppConfig config = AppConfig::Defaults();
    config.refine_enabled = false;
    config.auto_enter = false;
    VoiceTargetedHarness harness(config);
    assert(harness.PasteText("我去北京上班", 211));
    // 构造 512 UTF-16 前缀 + 注入文本（tail 窗口恰好满 512）。
    harness.field().doc = std::wstring(506, L'前') + harness.field().doc;
    harness.field().sel_start = harness.field().doc.size();
    harness.field().sel_len = 0;
    assert(harness.RunCommand("把刚才的北京改成上海上海", 212));
    const std::wstring expected_doc =
        std::wstring(506, L'前') + L"我去上海上海上班";
    assert(harness.field().doc == expected_doc);
    std::string expected = Tr(StringId::kVoiceTargetedReplaced, harness.language());
    const auto marker = expected.find("%d");
    expected.replace(marker, 2, "2");
    assert(harness.ui().timed_messages.back() == TargetedToast(expected.c_str()));
    // 记录已更新（remaining=我去上海上海上班）：基于新 remaining 再编辑可用。
    assert(harness.RunCommand("把刚才的上海上海改成北京", 213));
    assert(harness.field().doc == std::wstring(506, L'前') + L"我去北京上班");
}

#endif  // _WIN32

// ======================= targeted 语音编辑（纯逻辑，双端同向量） =======================
// 与 macOS Tests/VoiceStickTests/VoiceTargetedEditTests.swift 使用同一张向量表
//（VoiceTargetedEdit.swift <-> voice_targeted_edit.cc 语法表逐字一致）。

// 2026-12-23 macOS 短句去尾标点的 Windows 同向量（与 Swift 的 11 条用例一致）。
void TestShortUtterancePunctuation() {
    using voicestick::StripTrailingPunctuationForShortUtterance;
    assert(StripTrailingPunctuationForShortUtterance("上海。") == "上海");
    assert(StripTrailingPunctuationForShortUtterance("上海") == "上海");
    assert(StripTrailingPunctuationForShortUtterance("你好！") == "你好");
    assert(StripTrailingPunctuationForShortUtterance("hello.") == "hello");
    assert(StripTrailingPunctuationForShortUtterance("上海……") == "上海");
    assert(StripTrailingPunctuationForShortUtterance("。") == "。");
    assert(StripTrailingPunctuationForShortUtterance("？！") == "？！");
    const std::string long_text = "这是一句超过十二个字的长句子，末尾应该保留句号。";
    assert(StripTrailingPunctuationForShortUtterance(long_text) == long_text);
    assert(StripTrailingPunctuationForShortUtterance("上海。天气") == "上海。天气");
    assert(StripTrailingPunctuationForShortUtterance("  上海。  ") == "上海");
    assert(StripTrailingPunctuationForShortUtterance("句号") == "句号");
}

// 2026-12-23 macOS 键盘平替：字段级删除计划/开头 N 句/整框清空确认词表。
void TestVoiceEditFieldScopeKeyboardLogic() {
    const auto c100 = ParseVoiceEditCommand("删除100个字", 1, 999);
    assert(c100 && c100->action == VoiceEditAction::kDeleteLastChars && c100->count == 100);
    assert(!ParseVoiceEditCommand("删除100个字", 1, 20).has_value());
    const auto leading = ParseVoiceEditCommand("删除前面三句话", 1, 999);
    assert(leading && leading->action == VoiceEditAction::kDeleteFirstSentences &&
           leading->count == 3);
    const auto trailing = ParseVoiceEditCommand("把前面三句话删掉", 1, 999);
    assert(trailing && trailing->action == VoiceEditAction::kDeleteFirstSentences &&
           trailing->count == 3);
    const auto last = ParseVoiceEditCommand("删除最后三句话", 1, 999);
    assert(last && last->action == VoiceEditAction::kDeleteLastSentences && last->count == 3);

    assert(IsWholeFieldClearPhrase("删除全部"));
    assert(IsWholeFieldClearPhrase("清空全部"));
    assert(!IsWholeFieldClearPhrase("删除刚才的"));
    assert(IsFieldClearConfirmPhrase("确认"));
    assert(IsFieldClearCancelPhrase("取消"));
    assert(LeadingSentenceGraphemeCount("你好。世界！再见", 2) == 6);

    const std::string four = "第一句。第二句。第三句。第四句。";
    const auto lead_plan = PlanVoiceEditFieldScope(
        VoiceEditCommand{VoiceEditAction::kDeleteFirstSentences, 3,
                         VoiceEditCommandSource::kExplicitCount},
        four, four.size(), 999);
    assert(lead_plan && lead_plan->char_count == 12);
    assert(lead_plan->new_field_text == "第四句。");
    assert(lead_plan->backspace_count == 0);

    std::string hundred_fifty;
    for (int i = 0; i < 150; ++i) hundred_fifty += "字";
    const auto tail100 = PlanVoiceEditFieldScope(
        VoiceEditCommand{VoiceEditAction::kDeleteLastChars, 100,
                         VoiceEditCommandSource::kExplicitCount},
        hundred_fifty, 150, 999);
    assert(tail100 && tail100->char_count == 100 && tail100->backspace_count == 100);
    assert(tail100->new_field_text == hundred_fifty.substr(0, 50 * 3));
}

void ExpectTargetedCommand(std::string_view text, VoiceTargetedActionKind kind,
                           std::string_view target, std::string_view replacement,
                           VoiceTargetedPosition pos, const char* name,
                           bool has_explicit_scope = true) {
    const auto r = ParseVoiceTargetedCommand(text);
    if (!r || r->invalid) {
        std::printf("FAIL targeted parse (expected command): %s [%s]\n", name,
                    std::string(text).c_str());
        assert(false && "expected targeted command");
    }
    if (r->command.target != target || r->command.position != pos ||
        r->command.action.kind != kind ||
        r->command.has_explicit_scope != has_explicit_scope) {
        std::printf(
            "FAIL targeted parse: %s target=[%s] want=[%s] pos=%d want=%d kind=%d want=%d "
            "scope=%d want=%d\n",
            name, r->command.target.c_str(), std::string(target).c_str(),
            static_cast<int>(r->command.position), static_cast<int>(pos),
            static_cast<int>(r->command.action.kind), static_cast<int>(kind),
            r->command.has_explicit_scope ? 1 : 0, has_explicit_scope ? 1 : 0);
        assert(false && "targeted command mismatch");
    }
    if (kind == VoiceTargetedActionKind::kReplace &&
        r->command.action.replacement != replacement) {
        std::printf("FAIL targeted replacement: %s got [%s] want [%s]\n", name,
                    r->command.action.replacement.c_str(), std::string(replacement).c_str());
        assert(false && "targeted replacement mismatch");
    }
}

void ExpectTargetedInvalid(std::string_view text, const char* name) {
    const auto r = ParseVoiceTargetedCommand(text);
    if (!r || !r->invalid) {
        std::printf("FAIL targeted parse (expected invalid): %s [%s]\n", name,
                    std::string(text).c_str());
        assert(false && "expected targeted invalid");
    }
}

void ExpectNoTargeted(std::string_view text, const char* name) {
    if (ParseVoiceTargetedCommand(text).has_value()) {
        std::printf("FAIL targeted parse (expected non-command): %s [%s]\n", name,
                    std::string(text).c_str());
        assert(false && "expected no targeted command");
    }
}

VoiceTargetedCommand TargetedDelete(std::string target,
                                    VoiceTargetedPosition pos = VoiceTargetedPosition::kUnspecified) {
    VoiceTargetedCommand cmd;
    cmd.action = VoiceTargetedAction{VoiceTargetedActionKind::kDelete, {}};
    cmd.target = std::move(target);
    cmd.position = pos;
    return cmd;
}

VoiceTargetedCommand TargetedReplace(std::string target, std::string replacement,
                                     VoiceTargetedPosition pos = VoiceTargetedPosition::kUnspecified) {
    VoiceTargetedCommand cmd;
    cmd.action = VoiceTargetedAction{VoiceTargetedActionKind::kReplace, std::move(replacement)};
    cmd.target = std::move(target);
    cmd.position = pos;
    return cmd;
}

void TestTargetedParserPositive() {
    ExpectTargetedCommand("删除刚才的北京", VoiceTargetedActionKind::kDelete, "北京", "",
                          VoiceTargetedPosition::kUnspecified, "删除刚才的北京");
    ExpectTargetedCommand("删掉刚才的北京", VoiceTargetedActionKind::kDelete, "北京", "",
                          VoiceTargetedPosition::kUnspecified, "删掉刚才的北京");
    ExpectTargetedCommand("删去刚才的北京", VoiceTargetedActionKind::kDelete, "北京", "",
                          VoiceTargetedPosition::kUnspecified, "删去刚才的北京");
    ExpectTargetedCommand("去掉刚才的北京", VoiceTargetedActionKind::kDelete, "北京", "",
                          VoiceTargetedPosition::kUnspecified, "去掉刚才的北京");
    ExpectTargetedCommand("删除刚刚的北京", VoiceTargetedActionKind::kDelete, "北京", "",
                          VoiceTargetedPosition::kUnspecified, "刚刚作用域");
    ExpectTargetedCommand("删除刚才北京", VoiceTargetedActionKind::kDelete, "北京", "",
                          VoiceTargetedPosition::kUnspecified, "无「的」作用域");
    ExpectTargetedCommand("删除刚才第一个北京", VoiceTargetedActionKind::kDelete, "北京", "",
                          VoiceTargetedPosition::kFirst, "第一个");
    ExpectTargetedCommand("删除刚才最后一个北京", VoiceTargetedActionKind::kDelete, "北京", "",
                          VoiceTargetedPosition::kLast, "最后一个");
    ExpectTargetedCommand("把刚才第一个北京删掉", VoiceTargetedActionKind::kDelete, "北京", "",
                          VoiceTargetedPosition::kFirst, "把字句第一个");
    ExpectTargetedCommand("把刚才最后一个北京删掉", VoiceTargetedActionKind::kDelete, "北京", "",
                          VoiceTargetedPosition::kLast, "把字句最后一个");
    ExpectTargetedCommand("把刚才的最后一个北京删掉", VoiceTargetedActionKind::kDelete, "北京", "",
                          VoiceTargetedPosition::kLast, "的最后一个语序");
    ExpectTargetedCommand("把刚才的北京删掉", VoiceTargetedActionKind::kDelete, "北京", "",
                          VoiceTargetedPosition::kUnspecified, "把字句删掉");
    ExpectTargetedCommand("把刚才的北京删除", VoiceTargetedActionKind::kDelete, "北京", "",
                          VoiceTargetedPosition::kUnspecified, "把字句删除");
    ExpectTargetedCommand("把刚才的北京去掉", VoiceTargetedActionKind::kDelete, "北京", "",
                          VoiceTargetedPosition::kUnspecified, "把字句去掉");
    ExpectTargetedCommand("把刚才的北京删去", VoiceTargetedActionKind::kDelete, "北京", "",
                          VoiceTargetedPosition::kUnspecified, "把字句删去");
    ExpectTargetedCommand("请把刚才的北京删除", VoiceTargetedActionKind::kDelete, "北京", "",
                          VoiceTargetedPosition::kUnspecified, "句尾删除动词（LastTokenIndex 边界）");
    // 分隔符优先：句中/句尾出现删除动词仍按替换解析（最小复现回归）。
    ExpectTargetedCommand("把刚才的删除按钮改成红色", VoiceTargetedActionKind::kReplace,
                          "删除按钮", "红色", VoiceTargetedPosition::kUnspecified,
                          "目标含删除动词的替换");
    ExpectTargetedCommand("把刚才的北京改成删除", VoiceTargetedActionKind::kReplace, "北京",
                          "删除", VoiceTargetedPosition::kUnspecified, "替换值为删除动词");
    // 目标本身含删除动词、句尾动词的纯删除。
    ExpectTargetedCommand("把刚才的删除删掉", VoiceTargetedActionKind::kDelete, "删除", "",
                          VoiceTargetedPosition::kUnspecified, "目标=删除");
    ExpectTargetedCommand("把刚才的删掉删除", VoiceTargetedActionKind::kDelete, "删掉", "",
                          VoiceTargetedPosition::kUnspecified, "目标=删掉");
    ExpectTargetedCommand("把刚才的北京改成上海", VoiceTargetedActionKind::kReplace, "北京", "上海",
                          VoiceTargetedPosition::kUnspecified, "改成");
    ExpectTargetedCommand("把刚才的北京改为上海", VoiceTargetedActionKind::kReplace, "北京", "上海",
                          VoiceTargetedPosition::kUnspecified, "改为");
    ExpectTargetedCommand("把刚才的北京换成上海", VoiceTargetedActionKind::kReplace, "北京", "上海",
                          VoiceTargetedPosition::kUnspecified, "换成");
    ExpectTargetedCommand("把刚才的北京替换为上海", VoiceTargetedActionKind::kReplace, "北京", "上海",
                          VoiceTargetedPosition::kUnspecified, "替换为");
    ExpectTargetedCommand("把刚才的北京替换成上海", VoiceTargetedActionKind::kReplace, "北京", "上海",
                          VoiceTargetedPosition::kUnspecified, "替换成");
    ExpectTargetedCommand("把刚才最后一个北京改成上海", VoiceTargetedActionKind::kReplace, "北京",
                          "上海", VoiceTargetedPosition::kLast, "最后一个+改成");
    ExpectTargetedCommand("删除刚才的北京大学", VoiceTargetedActionKind::kDelete, "北京大学", "",
                          VoiceTargetedPosition::kUnspecified, "多字目标");
    ExpectTargetedCommand("把刚才的北京大学改成清华大学", VoiceTargetedActionKind::kReplace,
                          "北京大学", "清华大学", VoiceTargetedPosition::kUnspecified,
                          "多字替换");
    ExpectTargetedCommand("把刚才的new york改成上海", VoiceTargetedActionKind::kReplace,
                          "new york", "上海", VoiceTargetedPosition::kUnspecified,
                          "内部空白保留");
    ExpectTargetedCommand("删除刚才的北京。", VoiceTargetedActionKind::kDelete, "北京", "",
                          VoiceTargetedPosition::kUnspecified, "尾部句号");
    ExpectTargetedCommand("  把刚才的北京改成上海。 ", VoiceTargetedActionKind::kReplace,
                          "北京", "上海", VoiceTargetedPosition::kUnspecified, "空白+句号");
    ExpectTargetedCommand("请把刚才的北京删掉", VoiceTargetedActionKind::kDelete, "北京", "",
                          VoiceTargetedPosition::kUnspecified, "请前缀");
    ExpectTargetedCommand("请帮我删除刚才的北京", VoiceTargetedActionKind::kDelete, "北京", "",
                          VoiceTargetedPosition::kUnspecified, "请帮我前缀");
    ExpectTargetedCommand("麻烦把刚才的北京改成上海", VoiceTargetedActionKind::kReplace, "北京",
                          "上海", VoiceTargetedPosition::kUnspecified, "麻烦前缀");
    ExpectTargetedCommand("把刚才的北京删掉吧", VoiceTargetedActionKind::kDelete, "北京", "",
                          VoiceTargetedPosition::kUnspecified, "吧语气尾");
    ExpectTargetedCommand("把刚才的北京改成上海吧", VoiceTargetedActionKind::kReplace, "北京",
                          "上海", VoiceTargetedPosition::kUnspecified, "替换+吧");
    ExpectTargetedCommand("删除刚才的北京啊", VoiceTargetedActionKind::kDelete, "北京", "",
                          VoiceTargetedPosition::kUnspecified, "啊语气尾");
    ExpectTargetedCommand("删除刚才的吧", VoiceTargetedActionKind::kDelete, "吧", "",
                          VoiceTargetedPosition::kUnspecified, "target=吧");
    std::string t32, t33, r64, r65;
    for (int i = 0; i < 32; ++i) t32 += "字";
    for (int i = 0; i < 33; ++i) t33 += "字";
    for (int i = 0; i < 64; ++i) r64 += "替";
    for (int i = 0; i < 65; ++i) r65 += "替";
    ExpectTargetedCommand("删除刚才的" + t32, VoiceTargetedActionKind::kDelete, t32, "",
                          VoiceTargetedPosition::kUnspecified, "目标32边界");
    ExpectTargetedCommand("把刚才的" + t32 + "改成" + r64, VoiceTargetedActionKind::kReplace,
                          t32, r64, VoiceTargetedPosition::kUnspecified, "替换64边界");
    ExpectTargetedInvalid("删除刚才的" + t33, "目标33超限");
    ExpectTargetedInvalid("把刚才的" + t32 + "改成" + r65, "替换65超限");
}

void TestTargetedParserNegative() {
    // 自然简写：解析为 has_explicit_scope=false 的候选，协调器仅在目标存在时接管。
    ExpectTargetedCommand("把北京改成上海", VoiceTargetedActionKind::kReplace, "北京", "上海",
                          VoiceTargetedPosition::kUnspecified, "自然简写替换", false);
    ExpectTargetedCommand("删除北京", VoiceTargetedActionKind::kDelete, "北京", "",
                          VoiceTargetedPosition::kUnspecified, "自然简写删除", false);
    ExpectTargetedCommand("把北京删掉", VoiceTargetedActionKind::kDelete, "北京", "",
                          VoiceTargetedPosition::kUnspecified, "自然简写把字句删除", false);
    ExpectTargetedCommand("把第一个北京改成上海", VoiceTargetedActionKind::kReplace, "北京", "上海",
                          VoiceTargetedPosition::kFirst, "自然简写带位置", false);
    ExpectTargetedCommand("请把删除按钮改成红色", VoiceTargetedActionKind::kReplace, "删除按钮", "红色",
                          VoiceTargetedPosition::kUnspecified, "礼貌前缀自然简写", false);
    ExpectNoTargeted("把改成上海", "简写空目标");
    ExpectNoTargeted("把北京改成", "简写空替换");
    ExpectNoTargeted("把北京改成上海改成广州", "简写多分隔符");
    ExpectNoTargeted("删除刚才的", "旧整段删除优先");
    ExpectTargetedCommand("删除最后两个字", VoiceTargetedActionKind::kDelete, "最后两个字", "",
                          VoiceTargetedPosition::kUnspecified, "简写候选但协调器旧解析优先", false);
    ExpectNoTargeted("删除", "单独删除");
    ExpectNoTargeted("你好删除刚才的北京", "混说");
    ExpectNoTargeted("把刚才的文件删除一下可以吗", "疑问夹带");
    ExpectNoTargeted("不删除刚才的北京", "否定前导");
    ExpectTargetedInvalid("把刚才的北京不要删掉", "否定把字句");
    ExpectTargetedInvalid("把刚才的别删掉", "别删掉");
    ExpectNoTargeted("把刚才的北京删掉吗", "疑问吗");
    ExpectNoTargeted("删除刚才的北京好吗", "疑问好吗");
    ExpectTargetedInvalid("把刚才的改成上海", "空目标");
    ExpectTargetedInvalid("把刚才的改成", "空目标无替换");
    ExpectTargetedInvalid("把刚才的北京改成", "空替换");
    ExpectTargetedInvalid("把刚才的 改成上海", "空白空目标");
    ExpectTargetedInvalid("把刚才的北京改成上海改成广州", "多分隔符");
    ExpectTargetedInvalid("把刚才的改成改成上海", "目标含分隔符");
    ExpectTargetedInvalid("把刚才的第一个改成上海", "位置后无目标");
    ExpectTargetedInvalid("把刚才的北京改成改成", "空替换多分隔符");
    ExpectTargetedInvalid("删除刚才的北\n京", "多行目标");
    ExpectTargetedInvalid("把刚才的北京改成上\n海", "多行替换");
    ExpectTargetedInvalid("删除刚才的北\r京", "CR 目标（单行约束）");
    ExpectTargetedInvalid("把刚才的北京改成上\r海", "CR 替换（单行约束）");
    ExpectTargetedInvalid("删除刚才的别删", "动宾否定别");
    ExpectTargetedInvalid("删除刚才的北京不要", "动宾否定不要");
    ExpectNoTargeted("", "空串");
    ExpectNoTargeted("把", "单字");
    ExpectNoTargeted("把刚才的", "作用域后无内容");
    ExpectNoTargeted("把刚才的北京", "把字句无动词");
    ExpectNoTargeted("把刚才的北京删掉快点", "动词后夹带");
    ExpectTargetedCommand("把刚才的北京改成上海然后继续", VoiceTargetedActionKind::kReplace,
                          "北京", "上海然后继续", VoiceTargetedPosition::kUnspecified,
                          "替换取剩余全文");
    std::string huge = "删除刚才的" + std::string(130, 'x');
    ExpectNoTargeted(huge, "超长指令");
}

void TestTargetedMatcher() {
    const auto cjk = FindTargetedOccurrences("北京", "我去北京上班");
    assert(cjk.size() == 1);
    assert(cjk[0].grapheme_start == 2 && cjk[0].grapheme_end == 4);
    assert(cjk[0].utf16_start == 2 && cjk[0].utf16_length == 2);
    assert(cjk[0].total == 1);

    const auto ascii = FindTargetedOccurrences("ab", "xabcab");
    assert(ascii.size() == 2);
    assert(ascii[0].grapheme_start == 1 && ascii[1].grapheme_start == 4);
    assert(ascii[1].utf16_start == 4);

    // 非重叠："aa" in "aaaa" → 2 处（0、2），不是 3 处。
    const auto overlap = FindTargetedOccurrences("aa", "aaaa");
    assert(overlap.size() == 2);
    assert(overlap[0].grapheme_start == 0 && overlap[1].grapheme_start == 2);

    // emoji（surrogate pair = 2 UTF-16，1 grapheme）。
    const auto emoji = FindTargetedOccurrences("🙂", "好🙂吗🙂");
    assert(emoji.size() == 2);
    assert(emoji[0].utf16_start == 1 && emoji[0].utf16_length == 2);
    assert(emoji[1].utf16_start == 4);

    // 组合字符（e + U+0301 = 2 UTF-16，1 grapheme）。
    const auto combining = FindTargetedOccurrences("é", "caféx");
    assert(combining.size() == 1);
    assert(combining[0].utf16_start == 3 && combining[0].utf16_length == 2);

    // 开头/中间/末尾与空输入。
    assert(FindTargetedOccurrences("你", "你好").size() == 1);
    assert(FindTargetedOccurrences("你", "好你").front().grapheme_start == 1);
    assert(FindTargetedOccurrences("你", "他好").empty());
    assert(FindTargetedOccurrences("你", "").empty());
    assert(FindTargetedOccurrences("", "你好").empty());
}

void TestTargetedPlanner() {
    const auto del = TargetedDelete("北京");
    const auto rep = TargetedReplace("北京", "上海");

    auto p1 = PlanVoiceTargeted(del, "我去北京上班", false, true, "我去北京上班", true, true);
    assert(p1.ok && p1.new_remaining_text == "我去上班");
    assert(p1.target_graphemes == 2);
    assert(p1.occurrence.utf16_start == 2 && p1.occurrence.utf16_length == 2);
    assert(p1.tail_prefix.empty() && !p1.has_recorded_newline);
    assert(p1.remaining_utf16_length == 6);

    auto p2 = PlanVoiceTargeted(rep, "我去北京上班", false, true, "我去北京上班", true, true);
    assert(p2.ok && p2.new_remaining_text == "我去上海上班");

    // auto_enter 换行：pressedEnter=true、tail 以 \n 结尾 → 通过且换行保留。
    auto p3 = PlanVoiceTargeted(del, "我去北京上班", true, true, "我去北京上班\n", true, true);
    assert(p3.ok && p3.has_recorded_newline && p3.new_remaining_text == "我去上班");
    // 未记录换行（pressedEnter=false 但 tail 多 \n）→ field_mismatch。
    auto p4 = PlanVoiceTargeted(del, "我去北京上班", false, true, "我去北京上班\n", true, true);
    assert(!p4.ok && p4.failure == VoiceTargetedFailure::kFieldMismatch);
    // 字段前缀（用户既有内容）。
    auto p5 = PlanVoiceTargeted(del, "我去北京上班", false, true, "前面的话我去北京上班", true, true);
    assert(p5.ok && p5.tail_prefix == "前面的话" && p5.new_remaining_text == "我去上班");
    // 手工改动 → 不用旧「最长前缀」容错。
    auto p6 = PlanVoiceTargeted(del, "我去北京上班", false, true, "我去北上班", true, true);
    assert(!p6.ok && p6.failure == VoiceTargetedFailure::kFieldMismatch);
    auto p6b = PlanVoiceTargeted(del, "我去北京上班", false, true, "我去北京上班吗", true, true);
    assert(!p6b.ok && p6b.failure == VoiceTargetedFailure::kFieldMismatch);
    // 歧义 / 第一个 / 最后一个。
    auto p7 = PlanVoiceTargeted(del, "北京和北京", false, true, "北京和北京", true, true);
    assert(!p7.ok && p7.failure == VoiceTargetedFailure::kAmbiguous);
    auto p8 = PlanVoiceTargeted(TargetedDelete("北京", VoiceTargetedPosition::kFirst),
                                "北京和北京", false, true, "北京和北京", true, true);
    assert(p8.ok && p8.new_remaining_text == "和北京" && p8.occurrence.index == 0);
    auto p9 = PlanVoiceTargeted(TargetedReplace("北京", "上海", VoiceTargetedPosition::kLast),
                                "北京和北京", false, true, "北京和北京", true, true);
    assert(p9.ok && p9.new_remaining_text == "北京和上海" && p9.occurrence.index == 1);
    // notFound / 不可读（targeted 恒 verified，无 verify_mode 分支）。
    auto p10 = PlanVoiceTargeted(TargetedDelete("上海"), "我去北京上班", false, true,
                                 "我去北京上班", true, true);
    assert(!p10.ok && p10.failure == VoiceTargetedFailure::kNotFound);
    // 光标/选区不拦截（2026-10-31 放宽：双击核对目标词是常态动作）→ 计划成功。
    auto p11 = PlanVoiceTargeted(del, "我去北京上班", false, true, "我去北京上班", false, true);
    assert(p11.ok && p11.new_remaining_text == "我去上班");
    auto p12 = PlanVoiceTargeted(del, "我去北京上班", false, true, "我去北京上班", true, false);
    assert(p12.ok && p12.new_remaining_text == "我去上班");
    auto p13 = PlanVoiceTargeted(del, "我去北京上班", false, false, "", true, true);
    assert(!p13.ok && p13.failure == VoiceTargetedFailure::kVerifyUnavailable);
    // 连续两次编辑（计划级）。
    auto p14 = PlanVoiceTargeted(TargetedDelete("上班"), p1.new_remaining_text, false, true,
                                 "我去上班", true, true);
    assert(p14.ok && p14.new_remaining_text == "我去");
    // emoji 删除选区（UTF-16 长度 2）。
    auto p15 = PlanVoiceTargeted(TargetedDelete("🙂"), "好🙂吗", false, true, "好🙂吗", true, true);
    assert(p15.ok && p15.occurrence.utf16_start == 1 && p15.occurrence.utf16_length == 2 &&
           p15.new_remaining_text == "好吗");
    // remaining 自身以换行结尾（口述多行文本）：pressedEnter 优先按 remaining+"\n"
    // 判定，避免误配裸后缀（与 macOS 协调器拆解同顺序）。
    auto p16 = PlanVoiceTargeted(TargetedDelete("你好"), "你好\n", true, true, "你好\n\n", true, true);
    assert(p16.ok && p16.new_remaining_text == "\n" && p16.occurrence.utf16_start == 0);
    assert(p16.has_recorded_newline && p16.tail_prefix.empty());
    // 无 auto_enter 换行（tail 恰为 remaining 裸后缀）同样通过。
    auto p17 = PlanVoiceTargeted(TargetedDelete("你好"), "你好\n", true, true, "你好\n", true, true);
    assert(p17.ok && p17.new_remaining_text == "\n" && !p17.has_recorded_newline);
    // pressedEnter=false 但 tail 多一个换行 → 来历不明，拒绝。
    auto p18 = PlanVoiceTargeted(TargetedDelete("你好"), "你好\n", false, true, "你好\n\n", true, true);
    assert(!p18.ok && p18.failure == VoiceTargetedFailure::kFieldMismatch);
}

// ======================= 批次 2（追问 + 整框）纯逻辑（双端同向量） =======================

// 位置限定扩展：第 N 个 / 倒数第 N 个（解析 + 选择 + 越界）。
void TestTargetedPositionParse() {
    ExpectTargetedCommand("删除刚才的第二个北京", VoiceTargetedActionKind::kDelete, "北京", "",
                          VoiceTargetedPosition::kOrdinal, "第二个");
    assert(ParseVoiceTargetedCommand("删除刚才的第二个北京")->command.position_n == 2);
    ExpectTargetedCommand("删除刚才的第2个北京", VoiceTargetedActionKind::kDelete, "北京", "",
                          VoiceTargetedPosition::kOrdinal, "第2个");
    assert(ParseVoiceTargetedCommand("删除刚才的第2个北京")->command.position_n == 2);
    ExpectTargetedCommand("删除刚才的第十一个北京", VoiceTargetedActionKind::kDelete, "北京", "",
                          VoiceTargetedPosition::kOrdinal, "第十一个");
    assert(ParseVoiceTargetedCommand("删除刚才的第十一个北京")->command.position_n == 11);
    ExpectTargetedCommand("删除刚才的第二十三个北京", VoiceTargetedActionKind::kDelete, "北京",
                          "", VoiceTargetedPosition::kOrdinal, "二十三个");
    assert(ParseVoiceTargetedCommand("删除刚才的第二十三个北京")->command.position_n == 23);
    ExpectTargetedCommand("删除刚才的第二处北京", VoiceTargetedActionKind::kDelete, "北京", "",
                          VoiceTargetedPosition::kOrdinal, "第N处");
    ExpectTargetedCommand("删除刚才的倒数第二个北京", VoiceTargetedActionKind::kDelete, "北京",
                          "", VoiceTargetedPosition::kFromEnd, "倒数第二个");
    assert(ParseVoiceTargetedCommand("删除刚才的倒数第二个北京")->command.position_n == 2);
    ExpectTargetedCommand("删除刚才的倒数第3个北京", VoiceTargetedActionKind::kDelete, "北京",
                          "", VoiceTargetedPosition::kFromEnd, "倒数阿拉伯");
    ExpectTargetedCommand("删除刚才最后一个北京", VoiceTargetedActionKind::kDelete, "北京", "",
                          VoiceTargetedPosition::kLast, "最后一个（保留专词）");
    ExpectTargetedCommand("把刚才第二个北京改成上海", VoiceTargetedActionKind::kReplace, "北京",
                          "上海", VoiceTargetedPosition::kOrdinal, "把字句第二个");
    ExpectTargetedCommand("删除刚才的第一百个北京", VoiceTargetedActionKind::kDelete,
                          "第一百个北京", "", VoiceTargetedPosition::kUnspecified,
                          "第一百个不识别（进目标）");
    ExpectTargetedCommand("删除刚才的第100个北京", VoiceTargetedActionKind::kDelete,
                          "第100个北京", "", VoiceTargetedPosition::kUnspecified,
                          "阿拉伯 100 不识别（进目标）");
    ExpectTargetedCommand("删除刚才的第零个北京", VoiceTargetedActionKind::kDelete,
                          "第零个北京", "", VoiceTargetedPosition::kUnspecified, "零不识别");
    ExpectTargetedCommand("删除刚才的倒数第0个北京", VoiceTargetedActionKind::kDelete,
                          "倒数第0个北京", "", VoiceTargetedPosition::kUnspecified,
                          "倒数 0 不识别");
    // 计划：序数选择 + 越界（域内 3 处；TargetedDelete 不带 n，单独构造）。
    VoiceTargetedCommand ordinal2;
    ordinal2.action = VoiceTargetedAction{VoiceTargetedActionKind::kDelete, {}};
    ordinal2.target = "北京";
    ordinal2.position = VoiceTargetedPosition::kOrdinal;
    ordinal2.position_n = 2;
    auto second2 = PlanVoiceTargeted(ordinal2, "北京和北京再北京", false, true,
                                     "北京和北京再北京", true, true);
    assert(second2.ok && second2.occurrence.index == 1 &&
           second2.occurrence.utf16_start == 3 && second2.new_remaining_text == "北京和再北京");
    VoiceTargetedCommand fromEnd2 = ordinal2;
    fromEnd2.position = VoiceTargetedPosition::kFromEnd;
    auto fromEnd = PlanVoiceTargeted(fromEnd2, "北京和北京再北京", false, true,
                                     "北京和北京再北京", true, true);
    assert(fromEnd.ok && fromEnd.occurrence.index == 1);
    VoiceTargetedCommand ordinal4 = ordinal2;
    ordinal4.position_n = 4;
    auto oor = PlanVoiceTargeted(ordinal4, "北京和北京再北京", false, true,
                                 "北京和北京再北京", true, true);
    assert(!oor.ok && oor.failure == VoiceTargetedFailure::kPositionOutOfRange);
}

// 域解析全规则表 + 光标平移 + 整框映射（与 macOS VoiceTargetedDomainTests 同向量）。
void TestTargetedDomainResolve() {
    const std::string field = "手打开头北京和北京以及手打北京结尾";
    const auto recent = [](std::string_view remaining, std::size_t anchor_start) {
        return VoiceTargetedRecentDomain{
            std::string(remaining),
            VoiceEditAnchor{VoiceEditAnchor::Kind::kFieldEnd, anchor_start,
                            anchor_start + VoiceTargetedUtf16Length(remaining)}};
    };
    // 无显式作用域（自然简写语义；TargetedDelete 默认 has_explicit_scope=true）。
    const auto plainDelete = [](std::string_view target) {
        VoiceTargetedCommand cmd;
        cmd.action = VoiceTargetedAction{VoiceTargetedActionKind::kDelete, {}};
        cmd.target = std::string(target);
        cmd.has_explicit_scope = false;
        return cmd;
    };
    // Tier 1 命中。
    {
        const auto domain = recent("今天去了北京一趟", 6);
        auto out = ResolveVoiceTargetedDomain(plainDelete("北京"), &domain, field);
        assert(out.kind == VoiceTargetedDomainOutcome::Kind::kExecute &&
               out.domain == VoiceTargetedDomainKind::kLastInjection &&
               out.selected.utf16_start == 4);
    }
    // Tier 1 不唯一 → 整框追问。
    {
        const auto domain = recent("北京和北京", 4);
        auto out = ResolveVoiceTargetedDomain(plainDelete("北京"), &domain, field);
        assert(out.kind == VoiceTargetedDomainOutcome::Kind::kClarify &&
               out.domain == VoiceTargetedDomainKind::kWholeField && out.count == 3);
    }
    // 注入不可定位 → 整框唯一执行。
    {
        auto out = ResolveVoiceTargetedDomain(plainDelete("北京"), nullptr, "开头有北京结尾");
        assert(out.kind == VoiceTargetedDomainOutcome::Kind::kExecute &&
               out.domain == VoiceTargetedDomainKind::kWholeField &&
               out.selected.utf16_start == 3);
    }
    // 显式作用域：recent 可用 → 域内追问；目标不在域内 → not_found；不可用 → 整框。
    {
        const auto domain = recent("北京和北京", 4);
        VoiceTargetedCommand scoped = TargetedDelete("北京");
        scoped.has_explicit_scope = true;
        auto out = ResolveVoiceTargetedDomain(scoped, &domain, field);
        assert(out.kind == VoiceTargetedDomainOutcome::Kind::kClarify &&
               out.domain == VoiceTargetedDomainKind::kLastInjection && out.count == 2);
        const auto miss = recent("今天去了上海一趟", 6);
        auto out2 = ResolveVoiceTargetedDomain(scoped, &miss, "开头有北京结尾");
        assert(out2.kind == VoiceTargetedDomainOutcome::Kind::kFailure &&
               out2.failure == VoiceTargetedFailure::kNotFound);
        auto out3 = ResolveVoiceTargetedDomain(scoped, nullptr, "开头有北京结尾");
        assert(out3.kind == VoiceTargetedDomainOutcome::Kind::kExecute &&
               out3.domain == VoiceTargetedDomainKind::kWholeField);
    }
    // 无作用域 + 位置 → 整框按文档序（recent 可用也不启用 Tier 1）。
    {
        const auto domain = recent("今天去了北京一趟", 6);
        VoiceTargetedCommand ordinal2;
        ordinal2.action = VoiceTargetedAction{VoiceTargetedActionKind::kDelete, {}};
        ordinal2.target = "北京";
        ordinal2.position = VoiceTargetedPosition::kOrdinal;
        ordinal2.position_n = 2;
        ordinal2.has_explicit_scope = false;  // 无作用域 + 位置 → 恒整框
        auto out = ResolveVoiceTargetedDomain(ordinal2, &domain, field);
        assert(out.kind == VoiceTargetedDomainOutcome::Kind::kExecute &&
               out.domain == VoiceTargetedDomainKind::kWholeField &&
               out.selected.utf16_start == 7);
        // 越界。
        VoiceTargetedCommand ordinal5 = ordinal2;
        ordinal5.position_n = 5;
        auto oor = ResolveVoiceTargetedDomain(ordinal5, nullptr, field);
        assert(oor.kind == VoiceTargetedDomainOutcome::Kind::kOutOfRange && oor.count == 3);
    }
    // field_too_long（> 200,000 UTF-16）。
    {
        std::string huge;
        for (int i = 0; i < 200001; ++i) huge += "\xe5\xad\x97";  // UTF-8「字」×200001
        auto out = ResolveVoiceTargetedDomain(plainDelete("北京"), nullptr, huge);
        assert(out.kind == VoiceTargetedDomainOutcome::Kind::kFailure &&
               out.failure == VoiceTargetedFailure::kFieldTooLong);
        // Tier 1 命中不受限。
        const auto domain = recent("今天去了北京一趟", 6);
        auto tier1 = ResolveVoiceTargetedDomain(plainDelete("北京"), &domain, huge);
        assert(tier1.kind == VoiceTargetedDomainOutcome::Kind::kExecute &&
               tier1.domain == VoiceTargetedDomainKind::kLastInjection);
    }
}

void TestTargetedCursorRestore() {
    assert(VoiceTargetedRestoredCaret(2, 5, 3, 4) == 2);   // 区间前不变
    assert(VoiceTargetedRestoredCaret(5, 5, 3, 4) == 5);   // 恰在起点不变
    assert(VoiceTargetedRestoredCaret(8, 5, 3, 4) == 9);   // 区间后扩长
    assert(VoiceTargetedRestoredCaret(10, 5, 3, 0) == 7);  // 区间后收缩
    assert(VoiceTargetedRestoredCaret(8, 5, 3, 3) == 8);   // 等长替换不变
    assert(VoiceTargetedRestoredCaret(6, 5, 3, 4) == 9);   // 区间内→编辑后末尾
    assert(VoiceTargetedRestoredCaret(6, 5, 3, 0) == 5);   // 区间内→折叠点
    assert(VoiceTargetedRestoredCaret(5, 1, 2, 0) == 3);   // emoji 删除平移
    assert(VoiceTargetedRestoredCaret(6, 2, 2, 0) == 4);   // 末尾追加删除=批次 1
    assert(VoiceTargetedRestoredCaret(6, 2, 2, 2) == 6);   // 末尾追加等长=批次 1
    // 整框编辑 → remaining 映射（UTF-16 拼接）。
    assert(MapWholeFieldEditToRemaining("我去北京上班", 2, 2, "") == "我去上班");
    assert(MapWholeFieldEditToRemaining("我去北京上班", 2, 2, "上海") == "我去上海上班");
}

// 整框域终验文本比较：空期望容忍编辑器占位换行（Chromium 空 contenteditable
// 的 GetText 返回 "\n"），非空期望严格逐字节比较。
void TestTargetedWholeFieldMatches() {
    assert(VoiceTargetedWholeFieldMatches("", ""));
    assert(VoiceTargetedWholeFieldMatches("\n", ""));      // 空 contenteditable 占位
    assert(VoiceTargetedWholeFieldMatches("\r\n", ""));
    assert(VoiceTargetedWholeFieldMatches("\n\n", ""));
    assert(!VoiceTargetedWholeFieldMatches(" ", ""));       // 空格是真实内容
    assert(!VoiceTargetedWholeFieldMatches("第一句。", ""));
    assert(!VoiceTargetedWholeFieldMatches("", "第一句。"));
    assert(VoiceTargetedWholeFieldMatches("第一句。", "第一句。"));
    // 非空期望不做尾部换行宽容（真实差异必须报未确认）。
    assert(!VoiceTargetedWholeFieldMatches("第一句。\n", "第一句。"));
    assert(!VoiceTargetedWholeFieldMatches("第一句。", "第一句。\n"));
}

// 整框重写替换构造（全文定位 + 簇边界精确切片；ValuePattern.SetValue 兜底用）。
void TestWholeFieldReplacement() {
    // 中文替换：「我去北京上班」[2,4)→「上海」=「我去上海上班」。
    assert(BuildWholeFieldReplacement("我去北京上班", 2, 4, "上海") == "我去上海上班");
    // 删除（空 replacement）：[2,4) 删「北京」=「我去上班」。
    assert(BuildWholeFieldReplacement("我去北京上班", 2, 4, "") == "我去上班");
    // 开头/末尾区间。
    assert(BuildWholeFieldReplacement("我去北京上班", 0, 2, "你们") == "你们北京上班");
    assert(BuildWholeFieldReplacement("我去北京上班", 4, 6, "干活") == "我去北京干活");
    // emoji 簇（surrogate 对 = 2 码元 1 簇）：「我去🎉上班」的 🎉 = u16 [2,4)，
    // 替换为「北京」=「我去北京上班」。
    assert(BuildWholeFieldReplacement("我去\xF0\x9F\x8E\x89上班", 2, 4, "北京") ==
           "我去北京上班");
    // 非 grapheme 边界：u16=3 落在 🎉 内部 → 拒绝。
    assert(!BuildWholeFieldReplacement("我去\xF0\x9F\x8E\x89上班", 1, 3, "x").has_value());
    assert(!BuildWholeFieldReplacement("我去\xF0\x9F\x8E\x89上班", 3, 4, "x").has_value());
    // 越界 / 倒序 / 空区间 → 拒绝。
    assert(!BuildWholeFieldReplacement("我去上班", 2, 99, "x").has_value());
    assert(!BuildWholeFieldReplacement("我去上班", 4, 2, "x").has_value());
    assert(!BuildWholeFieldReplacement("我去上班", 2, 2, "x").has_value());
    // CRLF 归一后 LF 字段：\n 自成 1 簇。
    assert(BuildWholeFieldReplacement("你好\n世界", 3, 5, "您") == "你好\n您");
}

// 序数应答解析（与 macOS VoiceEditOrdinalReplyTests 同向量）。
void TestVoiceEditOrdinalReply() {
    const auto parse = [](std::string_view text, std::string_view target) {
        return ParseVoiceEditOrdinalReply(text, target);
    };
    auto expect = [](std::string_view text, std::string_view target,
                     VoiceEditOrdinalReply::Kind kind, int n, const char* name) {
        const auto r = ParseVoiceEditOrdinalReply(text, target);
        if (!r || r->kind != kind || r->n != n) {
            std::printf("FAIL ordinal reply: %s\n", name);
            assert(false && "ordinal reply mismatch");
        }
    };
    auto expectNil = [](std::string_view text, std::string_view target, const char* name) {
        if (ParseVoiceEditOrdinalReply(text, target).has_value()) {
            std::printf("FAIL ordinal reply (expected nil): %s\n", name);
            assert(false && "ordinal reply should be nil");
        }
    };
    expect("第二个", "北京", VoiceEditOrdinalReply::Kind::kOrdinal, 2, "第二个");
    expect("第2个", "北京", VoiceEditOrdinalReply::Kind::kOrdinal, 2, "阿拉伯");
    expect("第十一", "北京", VoiceEditOrdinalReply::Kind::kOrdinal, 11, "裸第N");
    expect("第十一处", "北京", VoiceEditOrdinalReply::Kind::kOrdinal, 11, "第N处");
    expect("倒数第二个", "北京", VoiceEditOrdinalReply::Kind::kFromEnd, 2, "倒数第二");
    expect("最后一个", "北京", VoiceEditOrdinalReply::Kind::kFromEnd, 1, "最后一个");
    expect("最后那个", "北京", VoiceEditOrdinalReply::Kind::kFromEnd, 1, "最后那个（尾缀剥那个）");
    expect("第二处", "北京", VoiceEditOrdinalReply::Kind::kOrdinal, 2, "第N处简写");
    expect("第二个北京", "北京", VoiceEditOrdinalReply::Kind::kOrdinal, 2, "第N个+目标");
    expectNil("第二个上海", "北京", "目标不一致");
    expect("就第二个", "", VoiceEditOrdinalReply::Kind::kOrdinal, 2, "前缀就");
    expect("就是第二个", "", VoiceEditOrdinalReply::Kind::kOrdinal, 2, "前缀就是");
    expect("选第三个", "", VoiceEditOrdinalReply::Kind::kOrdinal, 3, "前缀选");
    expect("要2", "", VoiceEditOrdinalReply::Kind::kOrdinal, 2, "前缀要+裸数字");
    expect("第二个吧", "", VoiceEditOrdinalReply::Kind::kOrdinal, 2, "尾缀吧");
    expect("第二个。", "", VoiceEditOrdinalReply::Kind::kOrdinal, 2, "尾部句号");
    expect("第二个就行", "", VoiceEditOrdinalReply::Kind::kOrdinal, 2, "尾缀就行");
    expect("就第二个北京吧", "北京", VoiceEditOrdinalReply::Kind::kOrdinal, 2, "前缀+目标+尾缀");
    expect("第２个", "", VoiceEditOrdinalReply::Kind::kOrdinal, 2, "全角数字");
    expect("五", "", VoiceEditOrdinalReply::Kind::kOrdinal, 5, "裸中文五");
    expect("二十", "", VoiceEditOrdinalReply::Kind::kOrdinal, 20, "裸二十（上限）");
    expect("3", "", VoiceEditOrdinalReply::Kind::kOrdinal, 3, "裸阿拉伯");
    expectNil("二十一", "", "裸二十一超限");
    expectNil("0", "", "裸 0");
    expect("取消", "", VoiceEditOrdinalReply::Kind::kCancel, 0, "取消");
    expect("算了", "", VoiceEditOrdinalReply::Kind::kCancel, 0, "算了");
    expect("算了吧", "", VoiceEditOrdinalReply::Kind::kCancel, 0, "取消+尾缀");
    expect("不改了", "", VoiceEditOrdinalReply::Kind::kCancel, 0, "不改了");
    expect("不用了", "", VoiceEditOrdinalReply::Kind::kCancel, 0, "不用了");
    expect("不要了", "", VoiceEditOrdinalReply::Kind::kCancel, 0, "不要了");
    expectNil("你好", "", "普通文本");
    expectNil("把北京改成上海", "", "完整指令");
    expectNil("", "", "空串");
    (void)parse;
}

// 撤销短语白名单 + 尾删光标降级（与 macOS 同向量）。
void TestVoiceEditUndoPhraseAndFallback() {
    assert(IsVoiceEditUndoPhrase("撤销"));
    assert(IsVoiceEditUndoPhrase("撤回"));
    assert(IsVoiceEditUndoPhrase("撤销刚才的"));
    assert(IsVoiceEditUndoPhrase("撤回刚才的"));
    assert(IsVoiceEditUndoPhrase(" 撤销。"));
    assert(!IsVoiceEditUndoPhrase("删除刚才的"));
    assert(!IsVoiceEditUndoPhrase("清空"));
    assert(!IsVoiceEditUndoPhrase("撤销一下"));

    // 尾删光标降级：remaining「你好世界」在字段「你好世」锚定全 miss。
    VoiceEditCommand chars_cmd;
    chars_cmd.action = VoiceEditAction::kDeleteLastChars;
    chars_cmd.count = 2;
    chars_cmd.source = VoiceEditCommandSource::kExplicitCount;
    VoiceEditFieldState field;
    field.readable = true;
    field.selection_collapsed = true;
    field.tail_text = "你好世";
    field.tail_utf16_length = 3;
    field.caret_tail_utf16 = 3;
    auto fallback = PlanVoiceEdit("你好世界", false, chars_cmd, field,
                                  VoiceEditVerifyMode::kAuto, false, /*field_scope=*/true);
    assert(fallback.ok && fallback.caret_fallback && fallback.backspace_count == 2 &&
           fallback.anchor_end_utf16 == 3 && !fallback.needs_caret_move &&
           fallback.new_remaining_text == "你好世界" && fallback.new_pressed_enter == false);
    // clamp：N 超过光标前字数（光标 2、删 5）→ 只删 2。
    field.caret_tail_utf16 = 2;
    chars_cmd.count = 5;
    auto clamped = PlanVoiceEdit("你好世界", false, chars_cmd, field,
                                 VoiceEditVerifyMode::kAuto, false, true);
    assert(clamped.ok && clamped.backspace_count == 2);
    // deleteAll 不降级。
    VoiceEditCommand all_cmd;
    all_cmd.action = VoiceEditAction::kDeleteAll;
    auto all = PlanVoiceEdit("你好世界", false, all_cmd, field, VoiceEditVerifyMode::kAuto,
                             false, true);
    assert(!all.ok && all.reject_reason == VoiceEditRejectReason::kTextMismatch);
    // field_scope=false 不降级（批次 1 行为）。
    chars_cmd.count = 2;
    field.caret_tail_utf16 = 3;
    auto off = PlanVoiceEdit("你好世界", false, chars_cmd, field, VoiceEditVerifyMode::kAuto,
                             false, false);
    assert(!off.ok && off.reject_reason == VoiceEditRejectReason::kTextMismatch);
    // 选区非空不降级（selectionPresent 先拒绝）。
    field.selection_collapsed = false;
    auto selection = PlanVoiceEdit("你好世界", false, chars_cmd, field,
                                   VoiceEditVerifyMode::kAuto, false, true);
    assert(!selection.ok && selection.reject_reason == VoiceEditRejectReason::kSelectionActive);
}

#ifdef _WIN32
// 语音唤醒反馈：整段口述去唤醒词后交给外壳（FakeUi 捕获），不粘贴、不受 voice_edit 开关影响。
void TestFeedbackWakeCoordinatorRequestsDraft() {
    AppConfig config = AppConfig::Defaults();
    config.refine_enabled = false;
    config.voice_edit.enabled = false;
    config.auto_enter = false;
    VoiceEditHarness harness(config);
    harness.focus().state = VerifiedField("");

    harness.RecordAndStop(301);
    harness.asr().on_final("我要反馈：设备连不上蓝牙。");
    assert(harness.PumpUntil([&] { return !harness.ui().feedback_drafts.empty(); }));
    assert(harness.ui().feedback_drafts.back().first == "设备连不上蓝牙");
    assert(harness.ui().feedback_drafts.back().second == "5A74");
    assert(harness.input().pasted_text.empty());
    assert(harness.ui().statuses.back() == "Ready");

    // 近形普通口述不误触发，仍按正常文本粘贴。
    harness.focus().state = VerifiedField("");
    assert(harness.PasteText("我要求反馈一下这个问题", 302));
    assert(harness.input().pasted_text == "我要求反馈一下这个问题");
}

// 2026-12-24：Wi-Fi 配网 + Wi-Fi OTA 的 Windows 协调器接线（方法/默认 manifest URL）。
void TestWifiProvisionAndOtaCoordinator() {
    VoiceEditHarness harness(AppConfig::Defaults());
    harness.coordinator().ProvisionWifi("5A74", "newhome_iot", "s3cret\"\\pw");
    assert(harness.ble().sent_wifi_provisions.size() == 1);
    assert(std::get<0>(harness.ble().sent_wifi_provisions[0]) == "newhome_iot");
    assert(std::get<1>(harness.ble().sent_wifi_provisions[0]) == "s3cret\"\\pw");
    assert(std::get<2>(harness.ble().sent_wifi_provisions[0]).value() == "5A74");
    // 凭据控制帧必须能经 cJSON 解析回来（含引号/反斜杠也不破帧）。
    const auto provision_json = BleProtocol::WifiProvisionPayload(
        std::get<0>(harness.ble().sent_wifi_provisions[0]),
        std::get<1>(harness.ble().sent_wifi_provisions[0]));
    assert(std::string(provision_json.begin(), provision_json.end()).find("s3cret") !=
           std::string::npos);

    harness.coordinator().UpdateFirmwareViaWifi("5A74");
    assert(harness.ble().sent_wifi_otas.size() == 1);
    assert(harness.ble().sent_wifi_otas[0].first ==
           std::string(BleProtocol::kDefaultWifiManifestUrl));
    assert(harness.ble().sent_wifi_otas[0].second.value() == "5A74");
    harness.coordinator().UpdateFirmwareViaWifi("5A74", "https://example.test/m.json");
    assert(harness.ble().sent_wifi_otas.size() == 2);
    assert(harness.ble().sent_wifi_otas[1].first == "https://example.test/m.json");
}

// 2026-12-24：ToDesk 远控窗口字段探针（Windows 对齐 macOS 2026-12-23）。
// UIA 读不到被控端字段 → 仅语音编辑指令轮走剪贴板探针（先选区、再全文）。
void TestRemoteDesktopProbeCoordinator() {
    AppConfig config = AppConfig::Defaults();
    config.refine_enabled = false;
    config.auto_enter = false;

    // 1) 全字段 probe → 「删除」照常 verified 退格一次（不再 verify_unavailable）。
    {
        VoiceEditHarness harness(config);
        harness.probe().process = "ToDesk.exe";
        harness.focus().state = VerifiedField("你好世界");
        assert(harness.PasteText("你好世界", 601));
        harness.focus().state = VoiceEditFieldState{};  // UIA 读不到被控端字段
        auto probe = std::make_unique<FakeRemoteDesktopFieldProbe>();
        auto* fake = probe.get();
        fake->probe = [] { return RemoteDesktopProbedFieldState("你好世界"); };
        harness.coordinator().SetRemoteDesktopFieldProbe(std::move(probe));
        harness.input().sent_key_combos.clear();
        harness.ui().timed_messages.clear();
        assert(harness.RunCommand("删除", 602));
        assert(fake->probe_calls == 1);
        assert(harness.input().sent_key_combos.size() == 1);
        assert(harness.input().sent_key_combos[0] == "Backspace");
        std::string expected = Tr(StringId::kVoiceEditDeletedChars, harness.language());
        const auto marker = expected.find("%d");
        assert(marker != std::string::npos);
        expected.replace(marker, 2, "1");
        assert(harness.ui().timed_messages.back() == WithToastDuration(expected));
    }

    // 2) 先 Ctrl+C 探到选区 → 说「删除」走删选区（一次 Backspace，不 Ctrl+A）。
    {
        VoiceEditHarness harness(config);
        harness.probe().process = "ToDesk.exe";
        harness.focus().state = VoiceEditFieldState{};
        auto probe = std::make_unique<FakeRemoteDesktopFieldProbe>();
        auto* fake = probe.get();
        fake->probe = [] { return RemoteDesktopSelectedFieldState("世界"); };
        harness.coordinator().SetRemoteDesktopFieldProbe(std::move(probe));
        harness.input().sent_key_combos.clear();
        harness.ui().timed_messages.clear();
        assert(harness.RunCommand("删除", 603));
        assert(fake->probe_calls == 1);
        assert(harness.input().sent_key_combos.size() == 1);
        assert(harness.input().sent_key_combos[0] == "Backspace");
        assert(harness.ui().timed_messages.back() ==
               WithToastDuration(Tr(StringId::kVoiceEditDeletedSelection,
                                    harness.language())));
    }

    // 3) 普通正文不走探针：用户选区留给 Ctrl+V 自然覆盖。
    {
        VoiceEditHarness harness(config);
        harness.probe().process = "ToDesk.exe";
        harness.focus().state = VoiceEditFieldState{};
        auto probe = std::make_unique<FakeRemoteDesktopFieldProbe>();
        auto* fake = probe.get();
        fake->probe = [] { return RemoteDesktopSelectedFieldState("世界"); };
        harness.coordinator().SetRemoteDesktopFieldProbe(std::move(probe));
        assert(harness.PasteText("新的内容", 604));
        assert(fake->probe_calls == 0);
        assert(harness.input().pasted_text == "新的内容");
    }
}

void TestRemoteDesktopProbeTargetedReplace() {
    AppConfig config = AppConfig::Defaults();
    config.refine_enabled = false;
    config.auto_enter = false;
    VoiceTargetedHarness harness(config);
    harness.probe().process = "ToDesk.exe";
    assert(harness.PasteText("我去北京上班", 611));
    harness.reader().readable = false;  // ToDesk 主控窗口的 UIA 读不到被控端字段
    auto probe = std::make_unique<FakeRemoteDesktopFieldProbe>();
    auto* fake = probe.get();
    fake->probe = [&harness] {
        harness.field().sel_start = harness.field().doc.size();
        harness.field().sel_len = 0;
        return RemoteDesktopProbedFieldState(
            Utf8FromUtf16ForTest(harness.field().doc));
    };
    harness.coordinator().SetRemoteDesktopFieldProbe(std::move(probe));
    harness.ops().clear();
    harness.ui().timed_messages.clear();
    assert(harness.RunCommand("把刚才的北京改成上海", 612, 5000));
    assert(Utf8FromUtf16ForTest(harness.field().doc) == "我去上海上班");
    assert(fake->probe_calls >= 1);
    bool saw_paste_all = false;
    bool saw_uia_select = false;
    for (const auto& op : harness.ops()) {
        if (op == "paste_all") saw_paste_all = true;
        if (op == "select") saw_uia_select = true;
    }
    assert(saw_paste_all);
    assert(!saw_uia_select);  // 远控 targeted 不走 UIA 选区写，改整字段重写。
    assert(!harness.ui().timed_messages.empty());
}

void TestRemoteDesktopClipboardLogic() {
    assert(IsRemoteDesktopViewerProcess("ToDesk.exe"));
    assert(IsRemoteDesktopViewerProcess("C:\\Program Files\\ToDesk\\ToDesk.exe"));
    assert(IsRemoteDesktopViewerProcess("AnyDesk.EXE"));
    assert(!IsRemoteDesktopViewerProcess("notepad.exe"));
    assert(RemoteDesktopSettleDelayMs("ToDesk.exe") == 500);
    assert(RemoteDesktopSettleDelayMs("notepad.exe") == 0);
    assert(RemoteDesktopRestoreDelayMs("ToDesk.exe") == 1000);
    assert(RemoteDesktopPairSymbolCaretDelayMs("ToDesk.exe") == 650);
    assert(RemoteDesktopPairSymbolCaretDelayMs("notepad.exe") == 150);
    const VoiceEditFieldState probed = RemoteDesktopProbedFieldState("你好\r\n世界");
    assert(probed.readable && probed.selection_collapsed);
    assert(probed.full_text == "你好\n世界");
    assert(probed.full_utf16_length == probed.caret_abs_utf16);
    assert(probed.tail_utf16_length == probed.caret_tail_utf16);
    const VoiceEditFieldState selected = RemoteDesktopSelectedFieldState("世界");
    assert(selected.readable && !selected.selection_collapsed);
    assert(VoiceEditSelectionDeleteEligible(selected));
}

void TestVoiceEditSelectionDeleteForms() {
    const char* forms[] = {"删除选中内容", "删掉选中的文字", "选中删除", "删除选区",
                           "把选中的内容删掉", "把选中内容删除掉"};
    for (const char* form : forms) {
        const auto command = ParseVoiceEditCommand(form, 1, 30);
        assert(command.has_value());
        assert(command->action == VoiceEditAction::kDeleteLastChars);
        assert(command->count == 1);
        assert(command->source == VoiceEditCommandSource::kDefaultCount);
    }
    assert(!ParseVoiceEditCommand("删除选区里面的东西", 1, 30).has_value());
}

#endif

}  // namespace

void RunVoiceEditTests() {
    TestVoiceEditParserPositive();
    TestCaretDeleteLocators();
    TestCaretMeasurementVectors();
    TestCaretDeleteParser();
    TestTargetedBatchParser();
    TestVoiceEditParserDeleteAllForms();
    TestVoiceEditParserNegative();
    TestVoiceEditGraphemes();
    TestVoiceEditPlannerVerified();
    TestVoiceEditPlannerUnverified();
    TestVoiceEditVerifyModeNames();
    TestWinCommandParser();
    TestEnterCommandParser();
    TestFeedbackWakeMatcher();
    TestFeedbackDraftChoiceAndClamp();
    TestShortUtterancePunctuation();
    TestVoiceEditFieldScopeKeyboardLogic();
    TestVoiceEditSelectionDeleteAndWindow();
    TestVoiceEditAnchorLocator();
    TestVoiceEditAnchorPlanner();
    TestTargetedAnchorPlanner();
    TestTargetedParserPositive();
    TestTargetedParserNegative();
    TestTargetedMatcher();
    TestTargetedPlanner();
    TestTargetedPositionParse();
    TestTargetedDomainResolve();
    TestTargetedCursorRestore();
    TestTargetedWholeFieldMatches();
    TestWholeFieldReplacement();
    TestVoiceEditOrdinalReply();
    TestVoiceEditUndoPhraseAndFallback();
#ifdef _WIN32
    TestVoiceEditConfigDefaultsAndPersistence();
    TestVoiceEditCoordinatorDeletesWithBackspace();
    TestVoiceEditCoordinatorRejectsWithoutRecord();
    TestVoiceEditCoordinatorRejectsChangedWindow();
    TestVoiceEditCoordinatorRejectsElevatedForeground();
    TestVoiceEditCoordinatorUnverifiedWindowExecutes();
    TestVoiceEditCoordinatorSelectionDeleteWithoutRecord();
    TestVoiceEditCoordinatorSelectionDeleteRecordLifecycle();
    TestVoiceEditCoordinatorUnreadableRejectsByDefault();
    TestWinCommandCoordinatorInjectsShortcut();
    TestEnterCommandCoordinatorInjectsReturn();
    TestFeedbackWakeCoordinatorRequestsDraft();
    TestWifiProvisionAndOtaCoordinator();
    TestVoiceEditCoordinatorStrictRejectsUnreadable();
    TestVoiceEditCoordinatorDisabledPastesNormally();
    TestVoiceEditCoordinatorElevatedForegroundSkipsPaste();
    TestTargetedCoordinatorDelete();
    TestTargetedCoordinatorReplace();
    TestTargetedCoordinatorKeepsAutoEnterNewline();
    TestTargetedCoordinatorReadbackPollConverges();
    TestTargetedCoordinatorReadbackPollExhausts();
    TestTargetedCoordinatorAllFallbacksFailRejects();
    TestTargetedCoordinatorWholeFieldRewriteSucceeds();
    TestTargetedCoordinatorCaretMissingWholeFieldRewrite();
    TestTargetedCoordinatorFieldRereadRecovers();
    TestTargetedCoordinatorFieldRereadExhaustedRejects();
    TestTargetedCoordinatorFieldTruncatedNoReread();
    TestTargetedCoordinatorClipboardFallbackRewriteSucceeds();
    TestTargetedCoordinatorClipboardFallbackUnavailableRejects();
    TestTargetedCoordinatorClipboardFallbackMismatchRejects();
    TestTargetedCoordinatorClipboardFinalVerifyMismatch();
    TestTargetedWholeFieldScopeIgnoresRecent();
    TestTargetedBatchReplaceAll();
    TestTargetedBatchReplaceRange();
    TestTargetedBatchTooManyRejects();
    TestTargetedBatchDeleteAllRejects();
    TestCaretDeleteSentence();
    TestCaretDeleteNoCaretRejects();
    TestCaretDeleteAllAllowed();
    TestWholeFieldSkipsUiaCaretRestore();
    TestCaretDeleteAllPlaceholderNewlineVerifies();
    TestTargetedCoordinatorFinalVerifyFailsInvalidates();
    TestTargetedCoordinatorOffModeUnreadableRejects();
    TestTargetedCoordinatorStaleGeneration();
    TestTargetedCoordinatorOldParserPriority();
    TestVoiceEditCoordinatorCaretMove();
    TestTargetedCoordinatorScopeAndInvalid();
    TestTargetedCoordinatorUnscopedReplace();
    TestTargetedCoordinatorLongDocLengtheningReplace();
    TestRemoteDesktopProbeCoordinator();
    TestRemoteDesktopClipboardLogic();
    TestRemoteDesktopProbeTargetedReplace();
    TestVoiceEditSelectionDeleteForms();
    std::printf(">> voice edit + targeted coordinator integration tests done\n");
#endif
    std::printf(">> voice edit pure logic tests done\n");
}
