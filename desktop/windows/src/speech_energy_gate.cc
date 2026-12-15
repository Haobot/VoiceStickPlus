// Copyright (c) 2026 Voice Stick contributors. All rights reserved.
//
// 语音能量门控（纯逻辑，见 speech_energy_gate.h）。

#include "speech_energy_gate.h"

#include <algorithm>
#include <cmath>

namespace voicestick {

SpeechEnergyGate::SpeechEnergyGate() = default;

SpeechEnergyGate::SpeechEnergyGate(Thresholds thresholds) : thresholds_(thresholds) {}

void SpeechEnergyGate::Feed(std::span<const std::int16_t> samples) {
    if (samples.empty()) return;
    carry_.insert(carry_.end(), samples.begin(), samples.end());
    const int frame_count = static_cast<int>(carry_.size()) / kFrameSamples;
    if (frame_count <= 0) return;

    for (int frame = 0; frame < frame_count; ++frame) {
        const std::span<const std::int16_t> window(carry_.data() + frame * kFrameSamples,
                                                   kFrameSamples);
        const double level = RmsDbfs(window);
        ++total_frame_count_;
        max_frame_dbfs_ = std::max(max_frame_dbfs_, level);
        if (level > thresholds_.threshold_dbfs) {
            ++active_frame_count_;
            trailing_quiet_frame_count_ = 0;
        } else {
            ++trailing_quiet_frame_count_;
        }
    }

    // 整帧消费掉，尾巴留下次拼接。
    carry_.erase(carry_.begin(), carry_.begin() + frame_count * kFrameSamples);
}

void SpeechEnergyGate::Reset() {
    carry_.clear();
    active_frame_count_ = 0;
    trailing_quiet_frame_count_ = 0;
    max_frame_dbfs_ = -100;
    total_frame_count_ = 0;
}

double SpeechEnergyGate::RmsDbfs(std::span<const std::int16_t> samples) {
    if (samples.empty()) return -100;
    std::int64_t sum = 0;
    for (std::int16_t sample : samples) {
        const std::int64_t value = sample;
        sum += value * value;
    }
    const double rms = std::sqrt(static_cast<double>(sum) / static_cast<double>(samples.size()));
    if (rms <= 0) return -100;
    return 20 * std::log10(rms / 32768.0);
}

}  // namespace voicestick
