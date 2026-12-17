// Copyright (c) 2026 Voice Stick contributors. All rights reserved.
//
// 腾讯实时 ASR 引擎能力表与选择逻辑（纯逻辑，见 tencent_asr_engine.h）。

#include "tencent_asr_engine.h"

#include <algorithm>
#include <cctype>
#include <mutex>

namespace voicestick {

namespace {

std::string Trimmed(std::string_view text) {
    const auto is_space = [](unsigned char ch) { return std::isspace(ch) != 0; };
    auto begin = std::find_if_not(text.begin(), text.end(), is_space);
    auto end = std::find_if_not(text.rbegin(), text.rend(), is_space).base();
    if (begin >= end) return {};
    return std::string(begin, end);
}

bool EqualsIgnoreCase(std::string_view lhs, std::string_view rhs) {
    if (lhs.size() != rhs.size()) return false;
    for (std::size_t i = 0; i < lhs.size(); ++i) {
        if (std::tolower(static_cast<unsigned char>(lhs[i])) !=
            std::tolower(static_cast<unsigned char>(rhs[i]))) {
            return false;
        }
    }
    return true;
}

constexpr std::string_view kLegacyPreviewName = "Hy-ASR-3.0-preview";

// 回退冷却的进程级状态。monotonic 时钟：不受系统改时间影响。
struct SuppressState {
    std::mutex mu;
    bool suppressed = false;
    std::chrono::steady_clock::time_point until{};
};

SuppressState& SuppressStateInstance() {
    static SuppressState state;
    return state;
}

}  // namespace

std::string NormalizeTencentAsrEngine(std::string_view raw) {
    const std::string trimmed = Trimmed(raw);
    if (EqualsIgnoreCase(trimmed, kTencentHyAsrEngine) ||
        EqualsIgnoreCase(trimmed, kLegacyPreviewName)) {
        return std::string(kTencentHyAsrEngine);
    }
    return trimmed;
}

std::vector<std::string_view> SelectableTencentAsrEngines() {
    return {kTencentHyAsrEngine, kTencentAsrFallbackEngine, "16k_zh_en"};
}

bool IsLegacyTencentAsrDefault(std::string_view configured, int file_config_version) {
    return file_config_version < kConfigVersion &&
           NormalizeTencentAsrEngine(configured) == kTencentAsrFallbackEngine;
}

bool TencentAsrRequiresPcm(std::string_view engine) {
    return NormalizeTencentAsrEngine(engine) == kTencentHyAsrEngine;
}

std::string_view TencentAsrVoiceFormat(std::string_view engine) {
    return TencentAsrRequiresPcm(engine) ? kTencentAsrPcmVoiceFormat
                                         : kTencentAsrOpusVoiceFormat;
}

std::vector<std::string> TencentAsrEnginePlan(std::string_view configured) {
    const std::string engine = NormalizeTencentAsrEngine(configured);
    if (engine == kTencentHyAsrEngine) {
        return {std::string(kTencentHyAsrEngine), std::string(kTencentAsrFallbackEngine)};
    }
    return {engine};
}

bool IsTencentHyAsrSuppressed(std::chrono::steady_clock::time_point now) {
    auto& state = SuppressStateInstance();
    std::lock_guard lock(state.mu);
    return state.suppressed && now < state.until;
}

void SuppressTencentHyAsr(std::chrono::steady_clock::time_point now, int cooldown_seconds) {
    auto& state = SuppressStateInstance();
    std::lock_guard lock(state.mu);
    state.suppressed = true;
    state.until = now + std::chrono::seconds(cooldown_seconds);
}

void ClearTencentHyAsrSuppression() {
    auto& state = SuppressStateInstance();
    std::lock_guard lock(state.mu);
    state.suppressed = false;
}

std::vector<std::string> EffectiveTencentAsrEnginePlan(
    std::string_view configured, std::chrono::steady_clock::time_point now) {
    std::vector<std::string> engines = TencentAsrEnginePlan(configured);
    if (!engines.empty() && engines.front() == kTencentHyAsrEngine &&
        IsTencentHyAsrSuppressed(now)) {
        return {std::string(kTencentAsrFallbackEngine)};
    }
    return engines;
}

bool TencentAsrShouldRollOver(double sent_audio_seconds, std::string_view engine,
                              double limit) {
    return TencentAsrRequiresPcm(engine) && sent_audio_seconds >= limit;
}

bool TencentAsrMustRollOver(double sent_audio_seconds, std::string_view engine,
                            double limit) {
    return TencentAsrRequiresPcm(engine) && sent_audio_seconds >= limit;
}

ByteVector Pcm16LittleEndianBytes(std::span<const std::int16_t> samples) {
    ByteVector out;
    out.reserve(samples.size() * 2);
    for (std::int16_t sample : samples) {
        const auto value = static_cast<std::uint16_t>(sample);
        out.push_back(static_cast<std::uint8_t>(value & 0xFF));
        out.push_back(static_cast<std::uint8_t>((value >> 8) & 0xFF));
    }
    return out;
}

TencentPcmSlicer::TencentPcmSlicer(int slice_bytes)
    // 采样是 2 字节，片长必须为偶数且至少放得下一个采样。
    : slice_bytes_(std::max(2, slice_bytes - slice_bytes % 2)) {}

std::vector<ByteVector> TencentPcmSlicer::Push(std::span<const std::int16_t> samples) {
    std::vector<ByteVector> slices;
    if (samples.empty()) return slices;
    ByteVector bytes = Pcm16LittleEndianBytes(samples);
    pending_.insert(pending_.end(), bytes.begin(), bytes.end());
    while (pending_.size() >= static_cast<std::size_t>(slice_bytes_)) {
        slices.emplace_back(pending_.begin(), pending_.begin() + slice_bytes_);
        pending_.erase(pending_.begin(), pending_.begin() + slice_bytes_);
    }
    return slices;
}

ByteVector TencentPcmSlicer::Flush() {
    ByteVector tail;
    tail.swap(pending_);
    return tail;
}

}  // namespace voicestick
