// Copyright (c) 2026 Voice Stick contributors. All rights reserved.
//
// 本地离线 ASR 客户端：sherpa-onnx 离线识别（SenseVoice-Small 或 Cohere
// Transcribe 2.0 Nano，模型族由 [local_asr].model 选择）。两者均自动识别语言。
// 实现标准 AsrClient 接口——协调器经 asr_factory 切换本地/云端，音频管线零改动。
//
// 数据流：SendOggOpusChunk 攒 Ogg 字节流（与 BLE 路径同格式），worker 线程按
// partial_interval_ms 节流周期（默认 300ms，见 LocalAsrClient 构造参数；周期基准=
// 本轮解码起点，实际周期 = max(interval, 单次推理耗时)，长句推理超 interval 时
// 立即追赶、不被二次放大）对"当前全量音频"增量 Opus 解码 + 滚动重解码，录音
// 期间持续触发 on_partial（空文本不上报）；is_last 时最终推理触发 on_final——
// 无新增样本则复用上次推理结果。回调在 worker 线程触发（与 AsrClientWin 的
// 网络线程语义一致，协调器侧回调已按异步设计）。

#ifndef VOICESTICK_LOCAL_ASR_CLIENT_WIN_H_
#define VOICESTICK_LOCAL_ASR_CLIENT_WIN_H_

#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "model_manifest.h"
#include "voice_stick_coordinator.h"

namespace voicestick {

// 校验本地识别模型目录是否含所选模型族所需文件：有效返回 nullopt，无效返回
// 中文错误描述（与 LocalAsrClient::Start 同口径，设置界面即时反馈与启动校验
// 共用，避免两处判定漂移）。SenseVoice 需 model.int8.onnx + tokens.txt；
// Cohere 需 encoder.onnx + encoder.onnx.data + decoder.onnx + decoder.onnx.data +
// tokens.txt。
std::optional<std::string> ValidateLocalAsrModelsDir(
    const std::string& models_dir, LocalAsrModel model = LocalAsrModel::kSenseVoice);

// 解析 [local_asr] models_dir 配置值为实际目录：空 = exe_dir/models；相对
// 路径以 exe 目录为基准锚定；绝对路径原样返回。启动接线与设置界面状态检查
// 共用同一解析口径。
std::string ResolveLocalMicModelsDir(const std::string& configured,
                                     const std::string& exe_dir);

// 解析 [local_asr] refine_model 为实际 GGUF 路径（本地文本精修）：env
// VOICESTICK_REFINE_MODEL 最高优先（真机 smoke 注入用）；refine_model 非空时
// 绝对路径直用/相对路径锚 models_dir（用户显式配置，含 cross_turn 开时
// 尊重自管）；空时探测默认档位——cross_turn 优先 Qwen3-4B-Q4_K_M（跨轮
// 纠错 GO 口径，M0 spike；1.7B 三形态 NO-GO），缺失回退 1.7B（纠正能力
// 降级为安全弱档）；单句档维持 Qwen3-1.7B-Q4_K_M（spike 定案）。任何一步
// 不存在返回空串（调用方注入 nullptr 引擎退化为纯规则精修）。外壳装配与
// 设置界面状态检查共用同一口径。
std::string ResolveLocalRefineModelPath(const std::string& models_dir,
                                        const std::string& refine_model,
                                        bool cross_turn = false);

// 本地推理引擎抽象：生产实现包 sherpa-onnx C API；测试注入假引擎，
// 在无模型环境下驱动流式调度逻辑（TDD）。
class SenseVoiceEngine {
 public:
  virtual ~SenseVoiceEngine() = default;
  // 对整段 16kHz 单声道 PCM16 做一次离线推理，返回 UTF-8 文本。
  // 仅在 LocalAsrClient 的 worker 线程调用，实现无需自身加锁。
  virtual std::string Decode(std::span<const std::int16_t> samples) = 0;
};

class LocalAsrClient : public AsrClient {
 public:
  // models_dir: 本地识别模型目录（SenseVoice 含 model.int8.onnx + tokens.txt；
  // Cohere 含 encoder.onnx + encoder.onnx.data + decoder.onnx + decoder.onnx.data +
  // tokens.txt）。
  // Start 时校验文件存在，缺失则失败并在 LastStartError 如实说明（不静默降级）。
  // num_threads: 推理线程数（int8 短句 2 线程足够）。
  // engine_override: 测试注入假引擎；非空时跳过模型目录校验与生产引擎创建。
  // model: 模型族（决定 ONNX 布局与 config 通道）。
  // partial_interval_ms: partial 推理节流周期（ms），来自
  //   [local_asr].partial_interval_ms；<=0 时用默认值 300
  //   （与 local_asr_client_win.cc 的 kDefaultPartialIntervalMs 同值）。
  explicit LocalAsrClient(std::string models_dir, int num_threads = 2,
                          std::unique_ptr<SenseVoiceEngine> engine_override = nullptr,
                          LocalAsrModel model = LocalAsrModel::kSenseVoice,
                          int partial_interval_ms = 300);
  ~LocalAsrClient() override;

  LocalAsrClient(const LocalAsrClient&) = delete;
  LocalAsrClient& operator=(const LocalAsrClient&) = delete;

  bool Start(AsrSessionOptions options = {}) override;
  void SendOggOpusChunk(std::span<const std::uint8_t> data, bool is_last) override;
  void Cancel() override;
  std::string LastStartError() const override;

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace voicestick

#endif  // VOICESTICK_LOCAL_ASR_CLIENT_WIN_H_
