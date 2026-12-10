// Copyright (c) 2026 Voice Stick contributors. All rights reserved.
//
// model_manifest.h 的实现：内置常量表 + 自洽校验。

#include "model_manifest.h"

#include <cctype>

namespace voicestick {

namespace {

bool IsLowerHex(std::string_view text) {
    if (text.size() != 64) return false;
    for (const char ch : text) {
        if (!std::isdigit(static_cast<unsigned char>(ch)) &&
            (ch < 'a' || ch > 'f')) {
            return false;
        }
    }
    return true;
}

bool IsHttpUrl(const std::string& url) {
    return url.rfind("http://", 0) == 0 || url.rfind("https://", 0) == 0;
}

std::string Trim(const std::string& text) {
    std::size_t begin = 0;
    std::size_t end = text.size();
    while (begin < end && std::isspace(static_cast<unsigned char>(text[begin]))) {
        ++begin;
    }
    while (end > begin && std::isspace(static_cast<unsigned char>(text[end - 1]))) {
        --end;
    }
    return text.substr(begin, end - begin);
}

// 分发源与桶布局见 Doc/Ref/cos-distribution.md（权威事实参考）。
// 回退顺序：正式域名直出（DNS 未配时快速失败自动回退，就绪后无需改清单）
// → myqcloud 直出 → ModelScope 免费分流 → GitHub Release 海外回退。
const char* kCosPrimaryBase = "https://dl.davenger.cloud/models";
const char* kCosDirectBase =
    "https://voicestick-dl-1259040144.cos.ap-shanghai.myqcloud.com/models";
const char* kCosModelsPrefix = "/sense-voice-int8-2024-07-17";

ModelEntrySpec MakeAsrEntry() {
    const char* kModelScopeAsr =
        "https://modelscope.cn/models/pengzhendong/"
        "sherpa-onnx-sense-voice-zh-en-ja-ko-yue/resolve/master";
    const char* kGitHubBase =
        "https://github.com/Haobot/VoiceStickPlus/releases/download/model-pack-v1";

    ModelFileSpec onnx;
    onnx.rel_path = "model.int8.onnx";
    onnx.bytes = 239233841;
    onnx.sha256 =
        "c71f0ce00bec95b07744e116345e33d8cbbe08cef896382cf907bf4b51a2cd51";
    onnx.urls = {
        std::string(kCosPrimaryBase) + kCosModelsPrefix + "/model.int8.onnx",
        std::string(kCosDirectBase) + kCosModelsPrefix + "/model.int8.onnx",
        std::string(kModelScopeAsr) + "/model.int8.onnx",
        std::string(kGitHubBase) + "/sense-voice-int8-2024-07-17/model.int8.onnx",
    };

    ModelFileSpec tokens;
    tokens.rel_path = "tokens.txt";
    tokens.bytes = 315894;
    tokens.sha256 =
        "f449eb28dc567533d7fa59be34e2abca8784f771850c78a47fb731a31429a1dc";
    tokens.urls = {
        std::string(kCosPrimaryBase) + kCosModelsPrefix + "/tokens.txt",
        std::string(kCosDirectBase) + kCosModelsPrefix + "/tokens.txt",
        std::string(kModelScopeAsr) + "/tokens.txt",
        std::string(kGitHubBase) + "/sense-voice-int8-2024-07-17/tokens.txt",
    };

    ModelEntrySpec entry;
    entry.kind = ModelKind::kAsr;
    entry.asr_model = LocalAsrModel::kSenseVoice;
    entry.required = true;
    entry.files = {std::move(onnx), std::move(tokens)};
    return entry;
}

// Cohere Transcribe 2.0 Nano int4（社区 sherpa 导出
// choppli/choppli-cohere-transcribe-2-nano-sherpa；encoder + external 权重 .data +
// decoder + external 权重 .data + tokens 五件，合计 ~0.69GB）。多语种自动，无需语言参数。
// 单文件四源：COS 正式域名 / COS 直连 / HuggingFace 导出仓 / GitHub。
ModelEntrySpec MakeCohereAsrEntry() {
    const std::string dir = LocalAsrModelDirName(LocalAsrModel::kCohereTranscribe);
    const char* kHfCohere =
        "https://huggingface.co/choppli/"
        "choppli-cohere-transcribe-2-nano-sherpa/resolve/main";
    const char* kGitHubBase =
        "https://github.com/Haobot/VoiceStickPlus/releases/download/model-pack-v1";
    const auto urls = [&](const char* rel) {
        return std::vector<std::string>{
            std::string(kCosPrimaryBase) + "/" + dir + "/" + rel,
            std::string(kCosDirectBase) + "/" + dir + "/" + rel,
            std::string(kHfCohere) + "/" + rel,
            std::string(kGitHubBase) + "/" + dir + "/" + rel,
        };
    };

    ModelFileSpec encoder;
    encoder.rel_path = "encoder.onnx";
    encoder.bytes = 378953;
    encoder.sha256 =
        "fe9533c8ca1751a387f953dee23630b93af3a4200753e8c9adc024fb8d13f8c2";
    encoder.urls = urls("encoder.onnx");

    ModelFileSpec encoder_data;
    encoder_data.rel_path = "encoder.onnx.data";
    encoder_data.bytes = 375134208;
    encoder_data.sha256 =
        "11578f6b291907a062353bdd0fdfb96d68bf12283b007d9638e5fbd0ae24d984";
    encoder_data.urls = urls("encoder.onnx.data");

    ModelFileSpec decoder;
    decoder.rel_path = "decoder.onnx";
    decoder.bytes = 362820;
    decoder.sha256 =
        "51c9adbf4d6a2524d2024a2ca445152e171dd735c7637c75f229f608a1cb2e19";
    decoder.urls = urls("decoder.onnx");

    ModelFileSpec decoder_data;
    decoder_data.rel_path = "decoder.onnx.data";
    decoder_data.bytes = 311586816;
    decoder_data.sha256 =
        "6c0ca42832d509d6700af31141d2f7d3c6f643c294b4b7532f7a949722d60a70";
    decoder_data.urls = urls("decoder.onnx.data");

    ModelFileSpec tokens;
    tokens.rel_path = "tokens.txt";
    tokens.bytes = 207432;
    tokens.sha256 =
        "21ab6cd6f8e45f78021764f2e904e66434ff3a82508463a7f0a218eada320899";
    tokens.urls = urls("tokens.txt");

    ModelEntrySpec entry;
    entry.kind = ModelKind::kAsr;
    entry.asr_model = LocalAsrModel::kCohereTranscribe;
    entry.required = true;
    entry.files = {std::move(encoder), std::move(encoder_data),
                   std::move(decoder), std::move(decoder_data),
                   std::move(tokens)};
    return entry;
}

ModelEntrySpec MakeRefineEntry() {
    const char* kModelScopeGguf =
        "https://modelscope.cn/models/unsloth/Qwen3-1.7B-GGUF/resolve/master";
    const char* kGitHubBase =
        "https://github.com/Haobot/VoiceStickPlus/releases/download/model-pack-v1";

    ModelFileSpec gguf;
    gguf.rel_path = "Qwen3-1.7B-Q4_K_M/Qwen3-1.7B-Q4_K_M.gguf";
    gguf.bytes = 1107409472;
    gguf.sha256 =
        "b139949c5bd74937ad8ed8c8cf3d9ffb1e99c866c823204dc42c0d91fa181897";
    gguf.urls = {
        std::string(kCosPrimaryBase) + kCosModelsPrefix +
            "/Qwen3-1.7B-Q4_K_M/Qwen3-1.7B-Q4_K_M.gguf",
        std::string(kCosDirectBase) + kCosModelsPrefix +
            "/Qwen3-1.7B-Q4_K_M/Qwen3-1.7B-Q4_K_M.gguf",
        std::string(kModelScopeGguf) + "/Qwen3-1.7B-Q4_K_M.gguf",
        std::string(kGitHubBase) + "/Qwen3-1.7B-Q4_K_M/Qwen3-1.7B-Q4_K_M.gguf",
    };

    ModelEntrySpec entry;
    entry.kind = ModelKind::kRefine;
    entry.required = false;
    entry.files = {std::move(gguf)};
    return entry;
}

}  // namespace

// 平台过滤：Cohere Transcribe 2.0 Nano 的 **MLX 权重**条目（HF 布局五件，
// Apple Silicon GPU 经 mlx-audio-swift 推理）**仅 macOS** 消费——Windows 端不
// 编译 MLX，故本清单不提供该条目（`LocalAsrModel` 亦无对应枚举值）。三端同源
// 见 macOS ModelManifest.swift 的 cohereMlxAsrEntry 与 scripts/pack_local_models.py
// 的 COHERE_MLX_MODEL_FILES（后者经 --with-cohere-mlx 显式开启）。
const std::vector<ModelEntrySpec>& BundledModelEntries() {
    static const std::vector<ModelEntrySpec> kEntries = {
        MakeAsrEntry(),
        MakeRefineEntry(),
    };
    return kEntries;
}

std::string LocalAsrModelDirName(LocalAsrModel model) {
    switch (model) {
        case LocalAsrModel::kCohereTranscribe:
            return "cohere-transcribe-2.0-nano-int4";
        case LocalAsrModel::kSenseVoice:
        default:
            return "sense-voice-int8-2024-07-17";
    }
}

std::string LocalAsrModelConfigName(LocalAsrModel model) {
    return model == LocalAsrModel::kCohereTranscribe ? "cohere-transcribe"
                                                     : "sense-voice";
}

LocalAsrModel LocalAsrModelFromConfig(const std::string& raw) {
    const std::string trimmed = Trim(raw);
    if (trimmed == "cohere-transcribe") return LocalAsrModel::kCohereTranscribe;
    return LocalAsrModel::kSenseVoice;
}

const ModelEntrySpec& CohereTranscribeModelEntry() {
    static const ModelEntrySpec kEntry = MakeCohereAsrEntry();
    return kEntry;
}

std::vector<ModelEntrySpec> ModelEntriesForLocalAsr(LocalAsrModel model) {
    std::vector<ModelEntrySpec> entries;
    entries.push_back(model == LocalAsrModel::kCohereTranscribe
                          ? CohereTranscribeModelEntry()
                          : MakeAsrEntry());
    entries.push_back(MakeRefineEntry());
    return entries;
}

bool ModelEntriesWellFormed(const std::vector<ModelEntrySpec>& entries) {
    if (entries.empty()) return false;
    for (const auto& entry : entries) {
        if (entry.files.empty()) return false;
        for (const auto& file : entry.files) {
            if (file.rel_path.empty() ||
                file.rel_path.find('\\') != std::string::npos) {
                return false;
            }
            if (file.bytes == 0) return false;
            if (!IsLowerHex(file.sha256)) return false;
            if (file.urls.empty()) return false;
            for (const auto& url : file.urls) {
                if (!IsHttpUrl(url)) return false;
            }
        }
    }
    return true;
}

}  // namespace voicestick
