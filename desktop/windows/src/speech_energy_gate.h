// Copyright (c) 2026 Voice Stick contributors. All rights reserved.
//
// 语音能量门控：抑制大模型 ASR 在静音/纯噪声上的幻听。与 macOS
// VoiceStickCore.SpeechEnergyGate 同口径（纯逻辑，零 Win32）。
//
// 为什么需要（2026-12-15 评估，数据见
// scripts/e2e_test/hy_asr_eval/results/2026-12-15/SUMMARY.md §4）：
// Hy-ASR 对数字静音稳定出「那我呢？」，对真机 11 条无人声的按键录音 22 轮里 7 轮出单字
// 语气词「嗯。」；桌面端把最终文本直接注入，所以切 Hy-ASR 必须有一道「这段音频到底有没有
// 人说话」的客户端判据。只对 Hy-ASR 启用——现网通用引擎没有这个毛病，不改变既有行为。
//
// 判据按 668 条真机录音（3125 s）标定（scan_debug_energy.py）：20ms 帧 RMS > -50 dBFS 记为
// 有声帧，累计有声 ≥120ms 判为有话。静音的一簇 13 条录音帧峰值全在 -50 dBFS 以下，正常说话
// 几乎都 ≥ -40 dBFS（八成以上 ≥ -20）；门限贴着静音簇上沿，离说话簇约 10 dB。标准门控下
// 668 条里 16 条被判「没人说话」，现网引擎当时出过字的 17 条全部放行。已知取舍：帧峰值
// 低于 -50 dBFS 的轻声人声（离麦克风很远）会被拦掉——宁可不出字，也不把幻听打进文档。
// 120ms 累计要求过滤掉碰撞/按键咔哒这类单帧尖峰。注意这不是 VAD：持续高于门限的环境噪声
//（风扇/空调量级）会放行。

#ifndef VOICESTICK_SPEECH_ENERGY_GATE_H_
#define VOICESTICK_SPEECH_ENERGY_GATE_H_

#include <cstdint>
#include <span>
#include <vector>

namespace voicestick {

class SpeechEnergyGate {
 public:
  struct Thresholds {
    double threshold_dbfs = -50;
    double min_active_milliseconds = 120;
  };

  static constexpr int kSampleRate = 16000;
  static constexpr int kFrameSamples = 320;  // 20ms @ 16kHz
  static constexpr double kFrameMilliseconds = 20;

  // 标定值（见文件头注释）。
  SpeechEnergyGate();
  explicit SpeechEnergyGate(Thresholds thresholds);

  // 喂入 16k 单声道 PCM（任意长度，帧边界跨调用对齐）。
  void Feed(std::span<const std::int16_t> samples);

  // 新会话开始时调用。
  void Reset();

  // 本会话是否判定为「有人说话」。一旦成立保持到 Reset（后半段静音不会撤销）。
  bool HasSpeech() const { return ActiveMilliseconds() >= thresholds_.min_active_milliseconds; }

  double ActiveMilliseconds() const {
    return static_cast<double>(active_frame_count_) * kFrameMilliseconds;
  }

  // 流末尾连续低于门限的时长（毫秒）：句间停顿的本地判据，来一帧有声就归零。
  // Hy-ASR 滚动会话用它挑切分点——比等服务端判出句尾快（服务端有 0.5~1s 延迟，那时
  // 下一句的音频已经发出去了）。
  double TrailingQuietMilliseconds() const {
    return static_cast<double>(trailing_quiet_frame_count_) * kFrameMilliseconds;
  }

  double MaxFrameDbfs() const { return max_frame_dbfs_; }
  int TotalFrameCount() const { return total_frame_count_; }

  // 一段采样的 RMS 电平（dBFS，满幅方波=0）；全零或空返回 -100。
  static double RmsDbfs(std::span<const std::int16_t> samples);

 private:
  Thresholds thresholds_;
  // 不足一帧的尾巴，跨 Feed 调用拼接。
  std::vector<std::int16_t> carry_;
  int active_frame_count_ = 0;
  int trailing_quiet_frame_count_ = 0;
  double max_frame_dbfs_ = -100;
  int total_frame_count_ = 0;
};

}  // namespace voicestick

#endif  // VOICESTICK_SPEECH_ENERGY_GATE_H_
