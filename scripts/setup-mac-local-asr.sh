#!/bin/bash
# macOS 本地 ASR 运行时安装：sherpa-onnx dylib + SenseVoice int8 模型
# +（可选）Cohere Transcribe 2.0 Nano int4 模型。
# 安装位（与 SherpaOfflineAsrEngine.librarySearchPaths 对应）：
#   ~/Library/Application Support/VoiceStick/models/sherpa-onnx/lib/libsherpa-onnx-c-api.dylib
#   ~/Library/Application Support/VoiceStick/models/sense-voice-int8-2024-07-17/{model.int8.onnx,tokens.txt}
#   ~/Library/Application Support/VoiceStick/models/cohere-transcribe-2.0-nano-int4/
#     {encoder.onnx,encoder.onnx.data,decoder.onnx,decoder.onnx.data,tokens.txt}
# 幂等：文件已存在且 SHA-256 校验通过则跳过下载。
# 仅 arm64（x86_64 dylib 需换 osx-x64 资产，见 SHERPA_ASSET 变量）。
# 网络注意：GitHub 与 HuggingFace 走代理（外网直连不通时 export https_proxy=...）；
#           ModelScope 国内直连。SHA-256 与 scripts/pack_local_models.py（Windows
#           分发清单）及 desktop/windows/CMakeLists sherpa-onnx 段同源锁定。
# Cohere 体积约 0.69 GB，仅当 --with-cohere 时下载（对齐 pack_local_models.py）。
# Cohere MLX 权重体积约 0.53 GB，仅当 --with-cohere-mlx 时下载（仅 arm64；对齐
# pack_local_models.py 的 --with-cohere-mlx）。

set -euo pipefail

DEST_ROOT="${HOME}/Library/Application Support/VoiceStick/models"
SHERPA_VER="v2.0.4"
SHERPA_ASSET="sherpa-onnx-${SHERPA_VER}-osx-arm64-shared-lib.tar.bz2"
SHERPA_URL="https://github.com/k2-fsa/sherpa-onnx/releases/download/${SHERPA_VER}/${SHERPA_ASSET}"
# dylib 成员 SHA（与 ModelManifest.swift runtimeCapiSHA256/runtimeOrtSHA256 同源）。
# 升级 sherpa 版本时旧 dylib 仍在位会与新头文件结构体布局不符，故按 SHA 比对而非仅存在性。
SHERPA_CAPI_SHA256="5668326ab575752b9a3414ac1b7a5c5be482a4ac9dc83a94d7a9badeb56e82e2"
SHERPA_ORT_SHA256="3567d114f7299d559993e536d605a6f46d7bc9d2542004accc80ee9bf5457f0b"
# SenseVoice int8（与 Windows 在发同款；pack_local_models.py 权威清单）
MODEL_URL_BASE="https://modelscope.cn/models/pengzhendong/sherpa-onnx-sense-voice-zh-en-ja-ko-yue/resolve/master"
MODEL_SHA256="c71f0ce00bec95b07744e116345e33d8cbbe08cef896382cf907bf4b51a2cd51"
TOKENS_SHA256="f449eb28dc567533d7fa59be34e2abca8784f771850c78a47fb731a31429a1dc"
# Cohere Transcribe 2.0 Nano int4（可选第二识别模型；社区 sherpa 导出
# choppli/choppli-cohere-transcribe-2-nano-sherpa，上游 CohereLabs/cohere-transcribe-2.0-nano）
COHERE_URL_BASE="https://huggingface.co/choppli/choppli-cohere-transcribe-2-nano-sherpa/resolve/main"
COHERE_DIR="cohere-transcribe-2.0-nano-int4"
COHERE_ENCODER_SHA256="fe9533c8ca1751a387f953dee23630b93af3a4200753e8c9adc024fb8d13f8c2"
COHERE_ENCODER_DATA_SHA256="11578f6b291907a062353bdd0fdfb96d68bf12283b007d9638e5fbd0ae24d984"
COHERE_DECODER_SHA256="51c9adbf4d6a2524d2024a2ca445152e171dd735c7637c75f229f608a1cb2e19"
COHERE_DECODER_DATA_SHA256="6c0ca42832d509d6700af31141d2f7d3c6f643c294b4b7532f7a949722d60a70"
COHERE_TOKENS_SHA256="21ab6cd6f8e45f78021764f2e904e66434ff3a82508463a7f0a218eada320899"
# Cohere Transcribe 2.0 Nano 的 MLX 权重（8bit，Apple Silicon GPU，仅供 macOS；
# 上游 nativ-community/cohere-transcribe-2.0-nano-8bit，P2 评测原件）。
# 文件集为 HF 布局五件（权重单文件 model.safetensors，无 external-data）。
# 体积约 0.53 GB，仅当 --with-cohere-mlx 时下载（对齐 pack_local_models.py）。
MLX_URL_BASE="https://huggingface.co/nativ-community/cohere-transcribe-2.0-nano-8bit/resolve/main"
MLX_DIR="cohere-transcribe-2.0-nano-mlx"
MLX_CONFIG_SHA256="1d19bb6e8606415cc7471971fc8dd9fb06793167c2205a926584f1e98a73bc59"
MLX_WEIGHTS_SHA256="1fc1671edf42ba9214326b5509d7dffe309c0c64c4bbb91e697e612e0bd91ae8"
MLX_TOKENIZER_SHA256="e1d0e811976d86979b8d4320d26b52c626b45588b1d9bb39846613bdb054fee5"
MLX_TOKENIZER_CONFIG_SHA256="9acb489676f6933e83f121cb0974d1f055b283dca5b7bf7c99cc647c7942abc3"
MLX_PROCESSOR_CONFIG_SHA256="c6b8badb39b4621af0348edf9c2fca088ff178d8b6e664933c5023ced493b773"

WITH_COHERE=0
WITH_COHERE_MLX=0
for arg in "$@"; do
    [[ "${arg}" == "--with-cohere" ]] && WITH_COHERE=1
    [[ "${arg}" == "--with-cohere-mlx" ]] && WITH_COHERE_MLX=1
done

sha256_of() { shasum -a 256 "$1" | cut -d' ' -f1; }

mkdir -p "${DEST_ROOT}/sherpa-onnx/lib" "${DEST_ROOT}/sense-voice-int8-2024-07-17"
[[ "${WITH_COHERE}" == "1" ]] && mkdir -p "${DEST_ROOT}/${COHERE_DIR}"
[[ "${WITH_COHERE_MLX}" == "1" ]] && mkdir -p "${DEST_ROOT}/${MLX_DIR}"

# ---- sherpa-onnx dylib（c-api + onnxruntime 两个 dylib）----
DYLIB_CAPI="${DEST_ROOT}/sherpa-onnx/lib/libsherpa-onnx-c-api.dylib"
DYLIB_ORT="${DEST_ROOT}/sherpa-onnx/lib/libonnxruntime.dylib"
if [[ -f "${DYLIB_CAPI}" && -f "${DYLIB_ORT}" ]] \
   && [[ "$(sha256_of "${DYLIB_CAPI}")" == "${SHERPA_CAPI_SHA256}" ]] \
   && [[ "$(sha256_of "${DYLIB_ORT}")" == "${SHERPA_ORT_SHA256}" ]]; then
    echo "sherpa-onnx dylib 已就位且校验通过，跳过"
else
    TMP=$(mktemp -d)
    trap 'rm -rf "${TMP}"' EXIT
    echo "下载 ${SHERPA_ASSET}（GitHub，必要时请先 export https_proxy）..."
    curl -fL --retry 3 -o "${TMP}/${SHERPA_ASSET}" "${SHERPA_URL}"
    tar xjf "${TMP}/${SHERPA_ASSET}" -C "${TMP}"
    cp "${TMP}"/sherpa-onnx-*/lib/libsherpa-onnx-c-api.dylib "${DYLIB_CAPI}"
    cp "${TMP}"/sherpa-onnx-*/lib/libonnxruntime.dylib "${DYLIB_ORT}"
    echo "已安装 ${DYLIB_CAPI}"
fi

# ---- SenseVoice int8 模型 ----
MODEL_FILE="${DEST_ROOT}/sense-voice-int8-2024-07-17/model.int8.onnx"
TOKENS_FILE="${DEST_ROOT}/sense-voice-int8-2024-07-17/tokens.txt"
if [[ -f "${MODEL_FILE}" ]] && [[ "$(sha256_of "${MODEL_FILE}")" == "${MODEL_SHA256}" ]]; then
    echo "SenseVoice 模型已就位且校验通过，跳过"
else
    TMP=$(mktemp -d)
    trap 'rm -rf "${TMP}"' EXIT
    echo "下载 SenseVoice int8（ModelScope 直连）..."
    curl -fL --retry 3 -o "${TMP}/model.int8.onnx" "${MODEL_URL_BASE}/model.int8.onnx"
    curl -fL --retry 3 -o "${TMP}/tokens.txt" "${MODEL_URL_BASE}/tokens.txt"
    ACTUAL=$(sha256_of "${TMP}/model.int8.onnx")
    if [[ "${ACTUAL}" != "${MODEL_SHA256}" ]]; then
        echo "SHA-256 校验失败: model.int8.onnx" >&2
        echo "  期望 ${MODEL_SHA256}" >&2
        echo "  实际 ${ACTUAL}" >&2
        exit 1
    fi
    ACTUAL_TOKENS=$(sha256_of "${TMP}/tokens.txt")
    if [[ "${ACTUAL_TOKENS}" != "${TOKENS_SHA256}" ]]; then
        echo "SHA-256 校验失败: tokens.txt" >&2
        exit 1
    fi
    mv "${TMP}/model.int8.onnx" "${MODEL_FILE}"
    mv "${TMP}/tokens.txt" "${TOKENS_FILE}"
    echo "已安装 ${MODEL_FILE}"
fi

## ---- Cohere Transcribe 2.0 Nano int4（可选，--with-cohere）----
if [[ "${WITH_COHERE}" == "1" ]]; then
    COHERE_ENCODER="${DEST_ROOT}/${COHERE_DIR}/encoder.onnx"
    COHERE_DECODER="${DEST_ROOT}/${COHERE_DIR}/decoder.onnx"
    COHERE_TOKENS="${DEST_ROOT}/${COHERE_DIR}/tokens.txt"
    if [[ -f "${COHERE_ENCODER}" && -f "${COHERE_DECODER}" && -f "${COHERE_TOKENS}" ]] \
        && [[ "$(sha256_of "${COHERE_ENCODER}")" == "${COHERE_ENCODER_SHA256}" ]] \
        && [[ "$(sha256_of "${COHERE_DECODER}")" == "${COHERE_DECODER_SHA256}" ]] \
        && [[ "$(sha256_of "${COHERE_TOKENS}")" == "${COHERE_TOKENS_SHA256}" ]]; then
        echo "Cohere Transcribe 2.0 Nano 模型已就位且校验通过，跳过"
    else
        TMP=$(mktemp -d)
        trap 'rm -rf "${TMP}"' EXIT
        echo "下载 Cohere Transcribe 2.0 Nano int4（HuggingFace，必要时请先 export https_proxy，约 0.69 GB）..."
        for f in encoder.onnx encoder.onnx.data decoder.onnx decoder.onnx.data tokens.txt; do
            curl -fL --retry 3 -o "${TMP}/${f}" "${COHERE_URL_BASE}/${f}"
        done
        check_sha() {
            local actual
            actual=$(sha256_of "${TMP}/$1")
            if [[ "${actual}" != "$2" ]]; then
                echo "SHA-256 校验失败: $1" >&2
                echo "  期望 $2" >&2
                echo "  实际 ${actual}" >&2
                exit 1
            fi
        }
        check_sha encoder.onnx "${COHERE_ENCODER_SHA256}"
        check_sha encoder.onnx.data "${COHERE_ENCODER_DATA_SHA256}"
        check_sha decoder.onnx "${COHERE_DECODER_SHA256}"
        check_sha decoder.onnx.data "${COHERE_DECODER_DATA_SHA256}"
        check_sha tokens.txt "${COHERE_TOKENS_SHA256}"
        cp "${TMP}/encoder.onnx" "${TMP}/encoder.onnx.data" "${TMP}/decoder.onnx" "${TMP}/decoder.onnx.data" "${TMP}/tokens.txt" "${DEST_ROOT}/${COHERE_DIR}/"
        echo "已安装 Cohere Transcribe 模型到 ${DEST_ROOT}/${COHERE_DIR}/"
    fi
fi

## ---- Cohere Transcribe 2.0 Nano MLX 权重（可选，--with-cohere-mlx，仅 arm64）----
if [[ "${WITH_COHERE_MLX}" == "1" ]]; then
    MLX_WEIGHTS="${DEST_ROOT}/${MLX_DIR}/model.safetensors"
    MLX_CONFIG="${DEST_ROOT}/${MLX_DIR}/config.json"
    if [[ -f "${MLX_WEIGHTS}" && -f "${MLX_CONFIG}" ]] \
        && [[ "$(sha256_of "${MLX_WEIGHTS}")" == "${MLX_WEIGHTS_SHA256}" ]] \
        && [[ "$(sha256_of "${MLX_CONFIG}")" == "${MLX_CONFIG_SHA256}" ]]; then
        echo "Cohere Transcribe 2.0 Nano MLX 权重已就位且校验通过，跳过"
    else
        TMP=$(mktemp -d)
        trap 'rm -rf "${TMP}"' EXIT
        echo "下载 Cohere Transcribe 2.0 Nano MLX 权重（HuggingFace，必要时请先 export https_proxy，约 0.53 GB）..."
        for f in config.json model.safetensors tokenizer.json tokenizer_config.json processor_config.json; do
            curl -fL --retry 3 -o "${TMP}/${f}" "${MLX_URL_BASE}/${f}"
        done
        check_sha() {
            local actual
            actual=$(sha256_of "${TMP}/$1")
            if [[ "${actual}" != "$2" ]]; then
                echo "SHA-256 校验失败: $1" >&2
                echo "  期望 $2" >&2
                echo "  实际 ${actual}" >&2
                exit 1
            fi
        }
        check_sha config.json "${MLX_CONFIG_SHA256}"
        check_sha model.safetensors "${MLX_WEIGHTS_SHA256}"
        check_sha tokenizer.json "${MLX_TOKENIZER_SHA256}"
        check_sha tokenizer_config.json "${MLX_TOKENIZER_CONFIG_SHA256}"
        check_sha processor_config.json "${MLX_PROCESSOR_CONFIG_SHA256}"
        cp "${TMP}/config.json" "${TMP}/model.safetensors" "${TMP}/tokenizer.json" "${TMP}/tokenizer_config.json" "${TMP}/processor_config.json" "${DEST_ROOT}/${MLX_DIR}/"
        echo "已安装 Cohere Transcribe MLX 权重到 ${DEST_ROOT}/${MLX_DIR}/"
    fi
fi

echo ""
echo "完成。在 config.toml 中启用："
echo "  [local_asr]"
echo "  enabled = true"
echo "  model = \"sense-voice\"   # 或 \"cohere-transcribe\" / \"cohere-transcribe-mlx\"（仅 arm64）"
echo "（各模型均自动识别语言；models_dir 留空即默认路径）"
