import Foundation

/// 本地离线 ASR 模型族（[local_asr].model）。
///
/// - `senseVoice`：SenseVoice-Small int8（多语种自动识别，语言参数忽略）。
/// - `cohereTranscribe`：Cohere Transcribe 14-lang int8（sherpa-onnx 官方导出，
///   `cohere-transcribe-03-2026`）；解码必须显式指定一种语言（14 选一，无 auto），
///   否则上游解码恒为空。
///
/// 模型族 ↔ 安装目录名 ↔ 清单条目三处同源（本枚举 + ModelManifest 条目 +
/// Windows model_manifest.cc / scripts/pack_local_models.py）。
public enum LocalAsrModel: String, CaseIterable, Equatable {
    case senseVoice = "sense-voice"
    case cohereTranscribe = "cohere-transcribe"

    public static let `default` = LocalAsrModel.senseVoice

    /// 安装目录名（`models/<installDirName>`；与 Windows/清单同源）。
    public var installDirName: String {
        switch self {
        case .senseVoice: return "sense-voice-int8-2024-07-17"
        case .cohereTranscribe: return "cohere-transcribe-14-lang-int8-2026-04-01"
        }
    }

    /// 是否必须显式指定识别语言（Cohere 14 选一、无 auto；SenseVoice 恒 auto）。
    public var requiresLanguage: Bool {
        switch self {
        case .senseVoice: return false
        case .cohereTranscribe: return true
        }
    }

    /// Cohere Transcribe 支持的 14 种语言（上游 sherpa-onnx 权威列表，顺序一致）。
    public static let cohereLanguages = [
        "ar", "de", "el", "en", "es", "fr", "it",
        "ja", "ko", "nl", "pl", "pt", "vi", "zh",
    ]

    /// 解析配置字符串；未知/空回退默认（旧配置无 model 键时向 SenseVoice 兼容）。
    public static func fromConfig(_ raw: String?) -> LocalAsrModel {
        guard let trimmed = raw?.trimmingCharacters(in: .whitespacesAndNewlines),
              !trimmed.isEmpty else { return .default }
        return LocalAsrModel(rawValue: trimmed) ?? .default
    }
}

/// 本地模型分发清单（**编译期内置常量，不做远端清单**——对齐 Windows
/// `model_manifest.cc` 的决策：条目稳定、可离线校验，发新模型走发版）。
///
/// 常量同源锁定（改动须四处同步）：
/// 1. 本文件；2. `desktop/windows/src/model_manifest.cc`；
/// 3. `scripts/pack_local_models.py`；4. `scripts/setup-mac-local-asr.sh`。
/// VoiceStickTests 的清单对拍测试直接解析 pack_local_models.py 常量与本文件比对。
///
/// 分发源与桶布局见 `Doc/Ref/cos-distribution.md`：回退顺序 = 正式域名直出 →
/// myqcloud 直出（**新桶 1329978361**；Windows manifest 里的 1259040144 旧桶
/// 已停用，Swift 版不沿用）→ ModelScope 免费分流 → GitHub Release 海外回退。
public enum ModelManifest {

    // MARK: - 数据模型

    /// 一个下载物（普通文件或 tar.bz2 归档）。
    public struct ArtifactSpec: Equatable {
        /// 下载源（按序回退）。
        public let urls: [String]
        /// 落地文件（direct = 下载物本身；tarball = 解包成员）。
        public let files: [FileSpec]
        /// true = urls 指向 tar.bz2，files 按归档内相对路径（后缀匹配）解出安装。
        public let isArchive: Bool
        /// 归档体积估计（字节；仅用于磁盘预检与 UI 体积文案，进度以 HTTP
        /// Content-Length 为准）。direct 下载物此字段忽略（用 files[0].bytes）。
        public let approxArchiveBytes: Int64

        public init(
            urls: [String], files: [FileSpec], isArchive: Bool, approxArchiveBytes: Int64
        ) {
            self.urls = urls
            self.files = files
            self.isArchive = isArchive
            self.approxArchiveBytes = approxArchiveBytes
        }
    }

    /// 单个落地文件。
    public struct FileSpec: Equatable {
        /// 相对条目安装根目录的目标路径（"/" 分隔）。
        public let relPath: String
        /// 期望字节数（安装后校验）。
        public let bytes: Int64
        /// 期望 SHA-256（小写 hex；安装后校验）。
        public let sha256: String
        /// isArchive 条目：归档内成员路径（后缀匹配定位）；direct 条目忽略。
        public let archiveMember: String

        public init(relPath: String, bytes: Int64, sha256: String, archiveMember: String = "") {
            self.relPath = relPath
            self.bytes = bytes
            self.sha256 = sha256
            self.archiveMember = archiveMember
        }
    }

    /// 一个功能位（下载向导中的一个勾选项）。
    public struct EntrySpec: Equatable {
        public enum Kind: Hashable {
            /// 离线 ASR 识别模型（必选；关联值为模型族——下载向导只装当前所选模型）。
            case asr(LocalAsrModel)
            /// sherpa-onnx dylib 运行时（必选，macOS 专属——Windows 静态链入无此条目）。
            case runtime
            /// 本地 LLM GGUF（可选；id 如 "qwen2.5-1.5b"，Phase B 填充）。
            case llm(String)

            /// ASR 条目判定（忽略模型族时用）。
            public var isAsr: Bool { if case .asr = self { return true }; return false }
            public var isRuntime: Bool { self == .runtime }
        }

        public let kind: Kind
        /// 必选项（下载向导锁定勾选，不可取消）。
        public let required: Bool
        /// 安装根目录：相对模型根（`~/Library/Application Support/VoiceStick/models`）；
        /// runtime 条目固定，asr 条目实际落在设置里解析出的模型目录（默认即此根下）。
        public let installRoot: String
        public let artifacts: [ArtifactSpec]

        public init(kind: Kind, required: Bool, installRoot: String, artifacts: [ArtifactSpec]) {
            self.kind = kind
            self.required = required
            self.installRoot = installRoot
            self.artifacts = artifacts
        }

        public var totalBytes: Int64 {
            artifacts.reduce(0) { sum, artifact in
                sum + (artifact.isArchive ? artifact.approxArchiveBytes
                                          : artifact.files.reduce(0) { $0 + $1.bytes })
            }
        }
    }

    // MARK: - 分发源

    static let cosPrimaryBase = "https://dl.davenger.cloud/models"
    /// 新桶直连（2026-09-26 起现行；旧桶 1259040144 已停用）。
    static let cosDirectBase =
        "https://voicestick-dl-1329978361.cos.ap-shanghai.myqcloud.com/models"
    static let modelScopeAsrBase =
        "https://modelscope.cn/models/pengzhendong/"
        + "sherpa-onnx-sense-voice-zh-en-ja-ko-yue/resolve/master"
    /// Cohere Transcribe 14-lang int8 的 HuggingFace 官方导出仓（sherpa-onnx 作者，
    /// 与 COS/GitHub 同源；`resolve/main` 直链支持 Range 断点续传）。
    static let hfCohereBase =
        "https://huggingface.co/csukuangfj2/"
        + "sherpa-onnx-cohere-transcribe-14-lang-int8-2026-04-01/resolve/main"
    /// 同一模型的魔搭镜像（sherpa 作者 csukuangfj 官方仓；字节/SHA 与 HF 完全一致，
    /// 已核）。国内直连 HF 实测极慢（参考 voicestick-local-asr：hf-mirror 55 分钟仅
    /// 12 MB，魔搭同量 5 分钟），故排在 HF 之前作国内分流。
    static let modelScopeCohereBase =
        "https://modelscope.cn/models/csukuangfj/"
        + "sherpa-onnx-cohere-transcribe-14-lang-int8-2026-04-01/resolve/master"
    static let githubModelPackBase =
        "https://github.com/Haobot/VoiceStickPlus/releases/download/model-pack-v1"
    /// sherpa-onnx 官方 release（运行时 tarball 的权威源；COS 镜像待发布侧上传，
    /// 未上传期间 404 快速失败自动回退 GitHub，国内用户需代理——见 D2 发布配套）。
    static let sherpaTarballURL =
        "https://github.com/k2-fsa/sherpa-onnx/releases/download/v1.13.7/"
        + "sherpa-onnx-v1.13.7-osx-arm64-shared-lib.tar.bz2"
    static let sherpaTarballPath = "models/sherpa-onnx/sherpa-onnx-v1.13.7-osx-arm64-shared-lib.tar.bz2"

    // MARK: - 条目

    /// SenseVoice int8 识别模型（与 Windows 在发同款；字节数/SHA 权威源 =
    /// scripts/pack_local_models.py）。
    static let asrModelBytes: Int64 = 239_233_841
    static let asrModelSHA256 =
        "c71f0ce00bec95b07744e116345e33d8cbbe08cef896382cf907bf4b51a2cd51"
    static let asrTokensBytes: Int64 = 315_894
    static let asrTokensSHA256 =
        "f449eb28dc567533d7fa59be34e2abca8784f771850c78a47fb731a31429a1dc"

    /// sherpa-onnx v1.13.7 osx-arm64 dylib（tarball 内两个成员；SHA 取自本机
    /// setup-mac-local-asr.sh 安装产物的实测哈希，与 GitHub release 资产同源）。
    static let runtimeCapiBytes: Int64 = 4_153_504
    static let runtimeCapiSHA256 =
        "29f43b6d737f75a19c153e94aa16451404a3e29d20c07f462dbbbc8888fcf5bd"
    static let runtimeOrtBytes: Int64 = 28_661_744
    static let runtimeOrtSHA256 =
        "59665a56e6a95118606bebe583efa8a3528362fc1078f69fc27f36def905bb2c"

    /// Cohere Transcribe 14-lang int8（`cohere-transcribe-03-2026`；与 Windows 在发
    /// 同款；字节数/SHA 权威源 = HuggingFace `csukuangfj2/...-int8-2026-04-01` 仓，
    /// 亦见 scripts/pack_local_models.py COHERE_MODEL_FILES）。encoder + decoder + tokens
    /// 三件必装，encoder 的 2.6GB 外部权重 `.data` 与 `.onnx` 同目录（ONNX external data）。
    static let cohereEncoderBytes: Int64 = 3_090_822
    static let cohereEncoderSHA256 =
        "cf704f8cfa90e3f0a76f9ffc05998bdf00ba9ae983192c14a85a3a5eb008b367"
    static let cohereEncoderDataBytes: Int64 = 2_731_503_072
    static let cohereEncoderDataSHA256 =
        "bcf1b7148c8518ae52df1ad2d2fc2b4e89261ea23e6c874eef1d9f55bcbaa4a3"
    static let cohereDecoderBytes: Int64 = 153_250_705
    static let cohereDecoderSHA256 =
        "8372ca6c8ff4db8b916ca3592f5c757a715e691b9edec751ba19b29fc854baf9"
    static let cohereTokensBytes: Int64 = 207_437
    static let cohereTokensSHA256 =
        "013ede043ae2480e3a9205cc34550d9686100cc682bacc90f702facdfbb93035"

    /// 本地 LLM GGUF：**Ollama registry 的 qwen2.5 Q4_K_M blob（评测验证过的
    /// 原件——2026-10-29 复测：Qwen 官方 ModelScope Q4_K_M 在对齐任务上
    /// accuracy 69% vs blob 76%、在 editform 精修上 damage=1 越线（blob damage=0），
    /// 同名量化不同量化器产物行为有实质差异，故 pin 到评测原件）**。
    /// SHA 即 registry blob 名（ollama blob 名 = 内容 sha256）。
    static let llm15bBytes: Int64 = 986_048_512
    static let llm15bSHA256 =
        "183715c435899236895da3869489cc30ac241476b4971a20285b1a462818a5b4"
    static let llm3bBytes: Int64 = 1_929_903_008
    static let llm3bSHA256 =
        "5ee4f07cdb9beadbbb293e85803c569b01bd37ed059d2715faa7bb405f31caa6"

    /// 全部条目（下载向导按此渲染勾选列表；顺序即展示序）。
    ///
    /// 两个 ASR 模型条目并存，但下载向导按所选模型过滤（`entries(for:)`）——同一时刻
    /// 只装一个识别模型；runtime/LLM 条目恒在。
    public static let entries: [EntrySpec] = [
        asrEntry, cohereAsrEntry, runtimeEntry, llmAlignEntry, llmRefineEntry,
    ]

    /// 按所选模型族过滤的条目集（下载向导用：仅保留当前模型的 ASR 条目，
    /// runtime/LLM 条目不变）。
    public static func entries(for model: LocalAsrModel) -> [EntrySpec] {
        entries.filter { entry in
            if case .asr(let entryModel) = entry.kind { return entryModel == model }
            return true
        }
    }

    static let asrEntry = EntrySpec(
        kind: .asr(.senseVoice),
        required: true,
        installRoot: LocalAsrModel.senseVoice.installDirName,
        artifacts: [
            ArtifactSpec(
                urls: [
                    cosPrimaryBase + "/sense-voice-int8-2024-07-17/model.int8.onnx",
                    cosDirectBase + "/sense-voice-int8-2024-07-17/model.int8.onnx",
                    modelScopeAsrBase + "/model.int8.onnx",
                    githubModelPackBase + "/sense-voice-int8-2024-07-17/model.int8.onnx",
                ],
                files: [
                    FileSpec(
                        relPath: "model.int8.onnx", bytes: asrModelBytes,
                        sha256: asrModelSHA256, archiveMember: ""),
                ],
                isArchive: false, approxArchiveBytes: 0),
            ArtifactSpec(
                urls: [
                    cosPrimaryBase + "/sense-voice-int8-2024-07-17/tokens.txt",
                    cosDirectBase + "/sense-voice-int8-2024-07-17/tokens.txt",
                    modelScopeAsrBase + "/tokens.txt",
                    githubModelPackBase + "/sense-voice-int8-2024-07-17/tokens.txt",
                ],
                files: [
                    FileSpec(
                        relPath: "tokens.txt", bytes: asrTokensBytes,
                        sha256: asrTokensSHA256, archiveMember: ""),
                ],
                isArchive: false, approxArchiveBytes: 0),
        ])

    /// Cohere Transcribe 14-lang int8 识别模型（与 SenseVoice 二选一；含 encoder
    /// external-data 权重 `.data`，四件合计 ~2.9GB）。下载源与 SenseVoice 同回退链。
    static let cohereAsrEntry = EntrySpec(
        kind: .asr(.cohereTranscribe),
        required: true,
        installRoot: LocalAsrModel.cohereTranscribe.installDirName,
        artifacts: [
            ArtifactSpec(
                urls: cohereURLs(rel: "encoder.int8.onnx"),
                files: [
                    FileSpec(
                        relPath: "encoder.int8.onnx", bytes: cohereEncoderBytes,
                        sha256: cohereEncoderSHA256, archiveMember: ""),
                ],
                isArchive: false, approxArchiveBytes: 0),
            ArtifactSpec(
                urls: cohereURLs(rel: "encoder.int8.onnx.data"),
                files: [
                    FileSpec(
                        relPath: "encoder.int8.onnx.data", bytes: cohereEncoderDataBytes,
                        sha256: cohereEncoderDataSHA256, archiveMember: ""),
                ],
                isArchive: false, approxArchiveBytes: 0),
            ArtifactSpec(
                urls: cohereURLs(rel: "decoder.int8.onnx"),
                files: [
                    FileSpec(
                        relPath: "decoder.int8.onnx", bytes: cohereDecoderBytes,
                        sha256: cohereDecoderSHA256, archiveMember: ""),
                ],
                isArchive: false, approxArchiveBytes: 0),
            ArtifactSpec(
                urls: cohereURLs(rel: "tokens.txt"),
                files: [
                    FileSpec(
                        relPath: "tokens.txt", bytes: cohereTokensBytes,
                        sha256: cohereTokensSHA256, archiveMember: ""),
                ],
                isArchive: false, approxArchiveBytes: 0),
        ])

    /// Cohere 单文件五源：COS 正式域名 / COS 新桶直连 / 魔搭镜像（国内分流） /
    /// HuggingFace 官方导出仓 / GitHub model-pack（安装目录名 = LocalAsrModel.cohereTranscribe）。
    static func cohereURLs(rel: String) -> [String] {
        let dir = LocalAsrModel.cohereTranscribe.installDirName
        return [
            cosPrimaryBase + "/" + dir + "/" + rel,
            cosDirectBase + "/" + dir + "/" + rel,
            modelScopeCohereBase + "/" + rel,
            hfCohereBase + "/" + rel,
            githubModelPackBase + "/" + dir + "/" + rel,
        ]
    }

    static let runtimeEntry = EntrySpec(
        kind: .runtime,
        required: true,
        installRoot: "sherpa-onnx",
        artifacts: [
            ArtifactSpec(
                urls: [
                    cosPrimaryBase + "/sherpa-onnx/sherpa-onnx-v1.13.7-osx-arm64-shared-lib.tar.bz2",
                    cosDirectBase + "/sherpa-onnx/sherpa-onnx-v1.13.7-osx-arm64-shared-lib.tar.bz2",
                    sherpaTarballURL,
                ],
                files: [
                    FileSpec(
                        relPath: "lib/libsherpa-onnx-c-api.dylib",
                        bytes: runtimeCapiBytes, sha256: runtimeCapiSHA256,
                        archiveMember: "lib/libsherpa-onnx-c-api.dylib"),
                    FileSpec(
                        relPath: "lib/libonnxruntime.dylib",
                        bytes: runtimeOrtBytes, sha256: runtimeOrtSHA256,
                        archiveMember: "lib/libonnxruntime.dylib"),
                ],
                // 解包后两 dylib 合计 ~31MB；tar.bz2 压缩后以此为体积文案估计。
                isArchive: true, approxArchiveBytes: 31_000_000),
        ])

    /// 对齐档 1.5B（可选项；GGUF 直装模型目录，Windows 同布局）。
    static let llmAlignEntry = EntrySpec(
        kind: .llm("qwen2.5-1.5b"),
        required: false,
        installRoot: "sense-voice-int8-2024-07-17",
        artifacts: [
            ArtifactSpec(
                urls: llmGGUFURLs(rel: LocalLlmRuntime.alignTierRelPath, registryBlobSHA: llm15bSHA256),
                files: [
                    FileSpec(
                        relPath: LocalLlmRuntime.alignTierRelPath,
                        bytes: llm15bBytes, sha256: llm15bSHA256, archiveMember: ""),
                ],
                isArchive: false, approxArchiveBytes: 0),
        ])

    /// 精修档 3B（可选项）。
    static let llmRefineEntry = EntrySpec(
        kind: .llm("qwen2.5-3b"),
        required: false,
        installRoot: "sense-voice-int8-2024-07-17",
        artifacts: [
            ArtifactSpec(
                urls: llmGGUFURLs(rel: LocalLlmRuntime.refineTierRelPath, registryBlobSHA: llm3bSHA256),
                files: [
                    FileSpec(
                        relPath: LocalLlmRuntime.refineTierRelPath,
                        bytes: llm3bBytes, sha256: llm3bSHA256, archiveMember: ""),
                ],
                isArchive: false, approxArchiveBytes: 0),
        ])

    /// GGUF 三源：COS 主源/直连（发布侧上传后生效，此前 404 快速回退）→
    /// Ollama registry blob 直链（权威原件，支持 Range 断点续传）→
    /// GitHub model-pack。sha = blob 名（sha256）。
    static func llmGGUFURLs(rel: String, registryBlobSHA: String) -> [String] {
        [
            cosPrimaryBase + "/sense-voice-int8-2024-07-17/" + rel,
            cosDirectBase + "/sense-voice-int8-2024-07-17/" + rel,
            "https://registry.ollama.ai/v2/library/qwen2.5/blobs/sha256:" + registryBlobSHA,
            githubModelPackBase + "/sense-voice-int8-2024-07-17/" + rel,
        ]
    }

    // MARK: - 自洽校验（对齐 Windows ModelEntriesWellFormed）

    /// 清单结构自检：路径非空且无反斜杠、字节数非零、SHA 为 64 位小写 hex、
    /// 每个下载物至少一源。VoiceStickTests 调用；ture = 通过。
    public static func entriesWellFormed(_ entries: [EntrySpec]) -> Bool {
        if entries.isEmpty { return false }
        for entry in entries {
            if entry.artifacts.isEmpty { return false }
            for artifact in entry.artifacts {
                if artifact.urls.isEmpty { return false }
                for url in artifact.urls
                where !url.hasPrefix("http://") && !url.hasPrefix("https://") {
                    return false
                }
                if artifact.files.isEmpty { return false }
                for file in artifact.files {
                    if file.relPath.isEmpty || file.relPath.contains("\\") { return false }
                    if file.bytes <= 0 { return false }
                    if !isLowerHex64(file.sha256) { return false }
                }
            }
        }
        return true
    }

    static func isLowerHex64(_ text: String) -> Bool {
        guard text.count == 64 else { return false }
        return text.allSatisfy { c in
            (c.isASCII && c.isNumber) || ("a"..."f").contains(c)
        }
    }
}
