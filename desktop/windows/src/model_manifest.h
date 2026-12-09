// Copyright (c) 2026 Voice Stick contributors. All rights reserved.
//
// 本地模型分发清单（Doc/Plan/local-model-distribution.md §4）：编译期内置
// 常量表，描述本地识别模型（两个模型族二选一）与 Qwen3 GGUF 条目的文件构成、
// 期望体积/哈希与多源下载 URL。模型源变动频率远低于应用发版，不做远端清单。

#ifndef VOICESTICK_MODEL_MANIFEST_H_
#define VOICESTICK_MODEL_MANIFEST_H_

#include <cstdint>
#include <string>
#include <vector>

namespace voicestick {

// 条目种类：kAsr = 本地识别模型（必需，模型族另由 asr_model 指定）；
// kRefine = Qwen3 GGUF（可选，缺失时精修降级纯规则层，向导允许跳过）。
enum class ModelKind { kAsr, kRefine };

// 本地离线 ASR 模型族（[local_asr].model）。
//
// - kSenseVoice：SenseVoice-Small int8（多语种自动识别，语言参数忽略）。
// - kCohereTranscribe：Cohere Transcribe 14-lang int8（sherpa-onnx 官方导出，
//   cohere-transcribe-03-2026）；解码必须显式指定一种语言（14 选一，无 auto），
//   否则上游解码恒为空。
//
// 模型族 ↔ 安装目录名 ↔ 清单条目三处同源（本枚举 + 条目 + macOS
// ModelManifest.swift / scripts/pack_local_models.py）。
enum class LocalAsrModel { kSenseVoice, kCohereTranscribe };

// 安装目录名（models/<dir>；与 macOS/清单同源）。
std::string LocalAsrModelDirName(LocalAsrModel model);
// 配置字符串名（[local_asr].model 的取值："sense-voice" / "cohere-transcribe"）。
std::string LocalAsrModelConfigName(LocalAsrModel model);
// 解析配置字符串；未知/空回退默认（旧配置无 model 键时向 SenseVoice 兼容）。
LocalAsrModel LocalAsrModelFromConfig(const std::string& raw);
// 是否必须显式指定识别语言（Cohere 14 选一、无 auto；SenseVoice 恒 auto）。
bool LocalAsrModelRequiresLanguage(LocalAsrModel model);
// Cohere Transcribe 支持的 14 种语言（上游 sherpa-onnx 权威列表，顺序一致）。
const std::vector<std::string>& CohereTranscribeLanguages();

// 单个模型文件的分发描述。
struct ModelFileSpec {
    // 相对 models_dir 的路径（POSIX 分隔符），如
    // "Qwen3-1.7B-Q4_K_M/Qwen3-1.7B-Q4_K_M.gguf"。
    std::string rel_path;
    // 期望字节数：磁盘预检与响应体超长/截断判定的依据。
    std::uint64_t bytes = 0;
    // 期望 SHA-256（小写 hex）：下载完整性的最终底线，源顺序不影响安全性。
    std::string sha256;
    // 下载源 URL，按优先级排列（OSS → ModelScope → GitHub Release）。
    std::vector<std::string> urls;
};

// 一组共同构成某功能的模型文件。
struct ModelEntrySpec {
    ModelKind kind = ModelKind::kAsr;
    // kAsr 条目的模型族（kRefine 条目忽略此字段）。
    LocalAsrModel asr_model = LocalAsrModel::kSenseVoice;
    // false = 缺失时功能降级可用（精修退规则层），下载向导允许不勾选。
    bool required = true;
    std::vector<ModelFileSpec> files;
};

// 内置模型清单。哈希取自本仓 m0/models 权威副本实测；OSS URL 为占位，
// 迭代三托管落地后回填；ModelScope 直链发布前须核实远端文件与本仓副本
// 逐字节一致（哈希校验兜底，不一致仅表现为该源失败回退）。
const std::vector<ModelEntrySpec>& BundledModelEntries();

// Cohere Transcribe ASR 条目（encoder + external-data 权重 .data + decoder +
// tokens 四件；与 SenseVoice 条目二选一）。内置清单不含此条目（BundledModelEntries
// 恒为 SenseVoice + 精修两个），下载向导按所选模型族经 ModelEntriesForLocalAsr 取用。
const ModelEntrySpec& CohereTranscribeModelEntry();

// 按所选模型族组装的清单条目：该模型族的 ASR 条目 + 精修条目，顺序即展示序。
std::vector<ModelEntrySpec> ModelEntriesForLocalAsr(LocalAsrModel model);

// 清单自洽校验：rel_path 非空、bytes > 0、sha256 为 64 位小写 hex、urls
// 非空且均为 http(s) 绝对地址。向导启动前与单测共用。
bool ModelEntriesWellFormed(const std::vector<ModelEntrySpec>& entries);

}  // namespace voicestick

#endif  // VOICESTICK_MODEL_MANIFEST_H_
