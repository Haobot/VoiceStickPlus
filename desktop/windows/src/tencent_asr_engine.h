// Copyright (c) 2026 Voice Stick contributors. All rights reserved.
//
// 腾讯实时 ASR 的引擎能力表与选择逻辑（纯逻辑，零 Win32；与 macOS
// VoiceStickCore.TencentAsrEngine 同口径，单测见 tests/core_tests_tencent.cc）。
//
// 背景（2026-12-15 评估，数据见 scripts/e2e_test/hy_asr_eval/）：
// - 旧默认 16k_zh 是通用引擎；腾讯最新实时引擎是 Hy-ASR（控制台标「大模型 2.0」，
//   即 Hy ASR 3.0 的流式接口），识别率显著更好，但**只收 16k 单声道 PCM**。
//   2026-12-17 用户自测确认后把默认引擎改为 Hy-ASR（旧配置迁移见 IsLegacyTencentAsrDefault）。
// - 把配置直接改成 Hy-ASR 而不改代码 = 空结果且无报错（服务端收 Opus 不报错也不出字），
//   所以引擎与上行格式必须由这里成对决定，不能各改各的。
// - Hy-ASR 单会话音频 ≤5 分钟，长按/字幕没有上限，客户端必须滚动会话。
// - 握手：连接建立后服务端立刻回确认帧；引擎不可用时回错误 JSON 并断开（实测
//   4001 参数不合法、4002 签名错误）。客户端在确认帧之前被拒可以无损回退——音频
//   一个字节都还没发出去。

#ifndef VOICESTICK_TENCENT_ASR_ENGINE_H_
#define VOICESTICK_TENCENT_ASR_ENGINE_H_

#include <chrono>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "byte_utils.h"

namespace voicestick {

// 大模型 2.0 实时引擎的规范名。
inline constexpr std::string_view kTencentHyAsrEngine = "Hy-ASR";
// Hy-ASR 不可用（握手被拒）时的回退引擎：通用引擎收 Opus，现网同款链路；
// 也是 2026-12-17 之前的默认引擎（旧配置迁移见 IsLegacyTencentAsrDefault）。
inline constexpr std::string_view kTencentAsrFallbackEngine = "16k_zh";
// 配置文件的迁移版本（config_version 键：app 保存配置时写入，用户不用管）。
// 1 = 默认引擎从 16k_zh 改为 Hy-ASR 的那一版；没有这个键的文件都由更早的版本写出。
inline constexpr int kConfigVersion = 1;
// Opus 直传（voice_format=10）与裸 PCM（voice_format=1，16k/单声道/16bit 小端）。
inline constexpr std::string_view kTencentAsrOpusVoiceFormat = "10";
inline constexpr std::string_view kTencentAsrPcmVoiceFormat = "1";

// Hy-ASR 单会话音频上限是 300 秒。音频发到 kTencentHyMaxSessionAudioSeconds 后挑一个句间
// 停顿再滚动，句子不被拦腰截断；一直等不到停顿（连续不停口）就到
// kTencentHyForcedRolloverSeconds 强制滚动，给「发 end → 收 final → 重连」留余量
//（实测 Hy-ASR 尾延迟最长 600ms）。
inline constexpr double kTencentHyMaxSessionAudioSeconds = 270;
inline constexpr double kTencentHyForcedRolloverSeconds = 290;
// 滚动切分点的本地判据：末尾连续低于门控门限的音频达到这么长就算句间停顿
//（SpeechEnergyGate::TrailingQuietMilliseconds）。取 400ms 是为了跳过句内的换气/逗号
// 停顿；环境噪声高于门限（-50 dBFS）时判不出停顿，退回「服务端稳态句结果到达」或强制滚动。
inline constexpr double kTencentAsrRolloverQuietMilliseconds = 400;
// 等握手确认帧的时限：超时就不再等，按「连上即发」放行（服务端行为变化时不至于卡死）。
inline constexpr int kTencentAsrHandshakeTimeoutMilliseconds = 3000;
// 滚动会话时等旧连接收尾（已发 end，等 final=1）的时限；超时丢掉旧连接最后一句未稳态的尾巴。
inline constexpr int kTencentAsrRolloverRetireGraceMilliseconds = 1500;
// Hy-ASR 上行每片 PCM 的字节数：40ms @16kHz/16bit 单声道（官方建议 40ms 或 200ms 一片）。
inline constexpr int kTencentAsrPcmSliceBytes = 16000 * 2 * 40 / 1000;
// Hy-ASR 被服务端明确拒绝后，多久之内不再尝试（期间直接用回退引擎）。
inline constexpr int kTencentAsrHySuppressCooldownSeconds = 600;

// 归一化用户配置的引擎名：只把 Hy-ASR 的别名（大小写变体、旧预览名
// Hy-ASR-3.0-preview）收敛到规范名——服务端对小写 hy-asr 直接拒绝，而旧预览名
// 当前仍被接受但随时可能下线。其余引擎名原样透传（未知名字交给服务端报错）。
std::string NormalizeTencentAsrEngine(std::string_view raw);

// 设置界面「腾讯引擎模型」下拉可选的引擎（顺序即下拉顺序；默认项恒为第一位，
// 与 AppConfig 默认值一致）。与 macOS VoiceStickCore.TencentAsrEngine.selectable
// 的 id 顺序同口径；显示文案由各端本地化层决定（Windows: kSettingsTencentEngine*）。
std::vector<std::string_view> SelectableTencentAsrEngines();

// 旧配置迁移：config_version 引入之前，app 每次保存配置（以及安装模板预置）都会把当时的
// 默认引擎 16k_zh 原样写进文件——那是「没选过」，不是用户的选择。所以没有版本号的老文件里
// 写着 16k_zh 时换用新默认值（加载后回写 config_version）；带版本号的文件里 16k_zh 一律
// 视为用户明确选择，原样保留。更高版本号（更新的 app 写的）同样不迁移。
bool IsLegacyTencentAsrDefault(std::string_view configured, int file_config_version);

// 该引擎是否只收 PCM（Hy-ASR）。
bool TencentAsrRequiresPcm(std::string_view engine);

// 该引擎对应的 voice_format 查询参数。
std::string_view TencentAsrVoiceFormat(std::string_view engine);

// 一次识别会话要依次尝试的引擎：Hy-ASR 握手失败时回退通用引擎；其余引擎不回退
//（保持现网行为不变）。不考虑冷却期（见 EffectiveTencentAsrEnginePlan）。
std::vector<std::string> TencentAsrEnginePlan(std::string_view configured);

// ---- 回退冷却（进程级，内部加锁）----

// Hy-ASR 当前是否处于「被拒后的冷却期」。
bool IsTencentHyAsrSuppressed(
    std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now());

// 记一次「Hy-ASR 被服务端拒绝」，进入冷却期。
void SuppressTencentHyAsr(
    std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now(),
    int cooldown_seconds = kTencentAsrHySuppressCooldownSeconds);

// 清除冷却（单测用）。
void ClearTencentHyAsrSuppression();

// 实际使用的引擎计划：Hy-ASR 处于冷却期时直接跳过它。
std::vector<std::string> EffectiveTencentAsrEnginePlan(
    std::string_view configured,
    std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now());

// 已发送音频时长是否到了滚动线（只有有时长上限的引擎才需要）：到了就等句间停顿滚动。
bool TencentAsrShouldRollOver(double sent_audio_seconds, std::string_view engine,
                              double limit = kTencentHyMaxSessionAudioSeconds);

// 已发送音频时长是否必须立刻滚动（不再等停顿）。
bool TencentAsrMustRollOver(double sent_audio_seconds, std::string_view engine,
                            double limit = kTencentHyForcedRolloverSeconds);

// 16bit 采样转小端字节流（腾讯云 voice_format=1 的载荷）。
ByteVector Pcm16LittleEndianBytes(std::span<const std::int16_t> samples);

// 把解码得到的 PCM 采样按固定字节数切片（Hy-ASR 每片 40ms）。设备每 40ms 出两帧
// Opus（各 20ms），解码后恰好一片；片长不足时攒到下一帧，结尾的零头由 Flush()
// 交给调用方在发 end 之前补发。
class TencentPcmSlicer {
 public:
  explicit TencentPcmSlicer(int slice_bytes = kTencentAsrPcmSliceBytes);

  // 喂入采样，返回已经凑满的整片（可能为空）。
  std::vector<ByteVector> Push(std::span<const std::int16_t> samples);

  // 结尾零头（不足一片）；没有零头返回空 vector。调用后切片器回到初始状态。
  ByteVector Flush();

  int slice_bytes() const { return slice_bytes_; }

 private:
  int slice_bytes_;
  ByteVector pending_;
};

}  // namespace voicestick

#endif  // VOICESTICK_TENCENT_ASR_ENGINE_H_
