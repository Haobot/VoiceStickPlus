#pragma once

#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace voicestick {

// 标点独词判定（纯函数）：整段文本（剥掉首尾空白/标点后）恰好是一个
// 标点名（如“逗号”“左引号”）时返回对应符号，否则返回 std::nullopt。
// 已是纯符号的文本同样返回 nullopt（剥完为空，按原文直通——ASR 直接
// 上符号时不需要也不应再转换）。与 macOS VoiceStickCore/SpokenPunctuation.swift
// 同表同语义，判定向量双端 1:1 钉死（core_tests_spoken_punctuation.cc）。
std::optional<std::string> SpokenPunctuationOnlySymbol(std::string_view text);

// 注入文本是否为成对符号（裸词映射的产物，如“书名号”→“《》”）：粘贴后
// 需把光标回移一格落到对中间。与 macOS SpokenPunctuation.isPairSymbol 同集合。
bool IsSpokenPunctuationPairSymbol(std::string_view text);

// 全量标点名（映射表 key 的原序导出，供热词注入等消费方取单一事实源；
// 需要确定性排序的调用方自行 sort）。与 macOS SpokenPunctuation.allNames 同集合。
const std::vector<std::string>& SpokenPunctuationAllNames();

} // namespace voicestick
