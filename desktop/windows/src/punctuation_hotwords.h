#pragma once

#include <string>
#include <vector>

namespace voicestick {

// 标点名热词注入（分层；2026-12-18 用户拍板，F1/F12）：ASR 会话热词 =
// 用户热词在前（原序）+ 标点名去重垫底——装不下时先丢标点、用户热词永不
// 因此被挤出（corpus 80-token 预算由 AsrProtocol::FitHotwordsToCorpusBudget
// 裁剪）。开关 config.punctuation_hotwords_enabled（默认开）关闭时不追加。
//
// 动机（2026-12-18 双 Provider 基线采样，scripts/e2e_test/
// probe_spoken_punctuation.py）：标点名进热词后火山「破折号→或者好」
// 「左引号→锁影号」「右双引号→双叒叕」、腾讯「逗点→豆点」「句点→据点」
// 全部纠正——热词是治 ASR 语言模型漂移的主杠杆（同音归一只兜首字精确
// 同音，多字漂移枚举不了）。与 macOS PunctuationHotwords.swift 同口径。
//
// 纯逻辑零依赖；判定向量见 core_tests_spoken_punctuation.cc。

// 全量标点名（取自 kSpokenPunctuationTable，确定性字典序——与 macOS
// PunctuationHotwords.names 同排序口径：纯 CJK 名按码点序 = UTF-8 字节序）。
const std::vector<std::string>& PunctuationHotwordNames();

// 分层合并：用户热词在前（原序保留），标点名去重垫底。
std::vector<std::string> LayeredPunctuationHotwords(
    const std::vector<std::string>& user_hotwords, bool enabled);

} // namespace voicestick
