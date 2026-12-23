#pragma once

#include <cstddef>
#include <string>
#include <string_view>

namespace voicestick {

struct FeedbackWakeMatch {
    bool matched = false;
    // 已去掉唤醒词的整段口述（仅裁掉首尾空白/标点）；只说唤醒词时为空。
    std::string content;
};

// 语音反馈唤醒（Windows 托盘「我要反馈」的语音入口）：
// 转写里按顺序出现「我→要→反→馈」四个字即命中；字间允许空白、标点与少量语气词，
// 命中后把这些唤醒词从原文中移除，保留同一轮里其余全部口述作为反馈内容。
FeedbackWakeMatch MatchFeedbackWake(std::string_view transcript);

// 反馈草稿选择：LLM 梳理成功且非空时用摘要，否则回退到清洗后的原话（绝不丢内容）。
// 结果按 UTF-16 码元上限裁剪（反馈输入框上限 4000），不拆 UTF-8 码点。
std::string ChooseFeedbackDraft(bool summary_ok,
                                std::string_view summary,
                                std::string_view raw_content,
                                std::size_t max_utf16_units = 4000);

} // namespace voicestick
