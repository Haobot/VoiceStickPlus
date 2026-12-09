#!/bin/bash
# macOS 本地 ASR 运行时安装：sherpa-onnx dylib + SenseVoice int8 模型
# +（可选）Cohere Transcribe 14-lang int8 模型。
# 安装位（与 SherpaOfflineAsrEngine.librarySearchPaths 对应）：
#   ~/Library/Application Support/VoiceStick/models/sherpa-onnx/lib/libsherpa-onnx-c-api.dylib
#   ~/Library/Application Support/VoiceStick/models/sense-voice-int8-2024-07-17/{model.int8.onnx,tokens.txt}
#   ~/Library/Application Support/VoiceStick/models/cohere-transcribe-14-lang-int8-2026-04-01/
#     {encoder.int8.onnx,encoder.int8.onnx.data,decoder.int8.onnx,tokens.txt}
# 幂等：文件已存在且 SHA-256 校验通过则跳过下载。
# 仅 arm64（x86_64 dylib 需换 osx-x64 资产，见 SHERPA_ASSET 变量）。
# 网络注意：GitHub 走代理（外网直连不通时 export https_proxy=...）；
#           ModelScope 国内直连。SHA-256 与 scripts/pack_local_models.py（Windows
#           分发清单）及 desktop/windows/CMakeLists sherpa-onnx 段同源锁定。
# Cohere 体积约 2.9 GB，仅当 --with-cohere 时下载（对齐 pack_local_models.py）。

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
# Cohere Transcribe 14-lang int8（可选第二识别模型；sherpa-onnx 官方导出 cohere-transcribe-03-2026）
COHERE_URL_BASE="https://modelscope.cn/models/csukuangfj/sherpa-onnx-cohere-transcribe-14-lang-int8-2026-04-01/resolve/master"
COHERE_DIR="cohere-transcribe-14-lang-int8-2026-04-01"
COHERE_ENCODER_SHA256="cf704f8cfa90e3f0a76f9ffc05998bdf00ba9ae983192c14a85a3a5eb008b367"
COHERE_ENCODER_DATA_SHA256="bcf1b7148c8518ae52df1ad2d2fc2b4e89261ea23e6c874eef1d9f55bcbaa4a3"
COHERE_DECODER_SHA256="8372ca6c8ff4db8b916ca3592f5c757a715e691b9edec751ba19b29fc854baf9"
COHERE_TOKENS_SHA256="013ede043ae2480e3a9205cc34550d9686100cc682bacc90f702facdfbb93035"

WITH_COHERE=0
for arg in "$@"; do
    [[ "${arg}" == "--with-cohere" ]] && WITH_COHERE=1
done

sha256_of() { shasum -a 256 "$1" | cut -d' ' -f1; }

mkdir -p "${DEST_ROOT}/sherpa-onnx/lib" "${DEST_ROOT}/sense-voice-int8-2024-07-17"
[[ "${WITH_COHERE}" == "1" ]] && mkdir -p "${DEST_ROOT}/${COHERE_DIR}"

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

## ---- Cohere Transcribe 14-lang int8（可选，--with-cohere）----
if [[ "${WITH_COHERE}" == "1" ]]; then
    COHERE_ENCODER="${DEST_ROOT}/${COHERE_DIR}/encoder.int8.onnx"
    COHERE_DECODER="${DEST_ROOT}/${COHERE_DIR}/decoder.int8.onnx"
    COHERE_TOKENS="${DEST_ROOT}/${COHERE_DIR}/tokens.txt"
    if [[ -f "${COHERE_ENCODER}" && -f "${COHERE_DECODER}" && -f "${COHERE_TOKENS}" ]] \
        && [[ "$(sha256_of "${COHERE_ENCODER}")" == "${COHERE_ENCODER_SHA256}" ]] \
        && [[ "$(sha256_of "${COHERE_DECODER}")" == "${COHERE_DECODER_SHA256}" ]] \
        && [[ "$(sha256_of "${COHERE_TOKENS}")" == "${COHERE_TOKENS_SHA256}" ]]; then
        echo "Cohere Transcribe 模型已就位且校验通过，跳过"
    else
        TMP=$(mktemp -d)
        trap 'rm -rf "${TMP}"' EXIT
        echo "下载 Cohere Transcribe 14-lang int8（ModelScope 直连，约 2.9 GB）..."
        for f in encoder.int8.onnx encoder.int8.onnx.data decoder.int8.onnx tokens.txt; do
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
        check_sha encoder.int8.onnx "${COHERE_ENCODER_SHA256}"
        check_sha encoder.int8.onnx.data "${COHERE_ENCODER_DATA_SHA256}"
        check_sha decoder.int8.onnx "${COHERE_DECODER_SHA256}"
        check_sha tokens.txt "${COHERE_TOKENS_SHA256}"
        cp "${TMP}/encoder.int8.onnx" "${TMP}/encoder.int8.onnx.data" "${TMP}/decoder.int8.onnx" "${TMP}/tokens.txt" "${DEST_ROOT}/${COHERE_DIR}/"
        echo "已安装 Cohere Transcribe 模型到 ${DEST_ROOT}/${COHERE_DIR}/"
    fi
fi

echo ""
echo "完成。在 config.toml 中启用："
echo "  [local_asr]"
echo "  enabled = true"
echo "  model = \"sense-voice\"   # 或 \"cohere-transcribe\""
echo "  language = \"zh\"         # cohere 必填，14 选一；sense-voice 忽略"
echo "（models_dir 留空即默认路径）"
