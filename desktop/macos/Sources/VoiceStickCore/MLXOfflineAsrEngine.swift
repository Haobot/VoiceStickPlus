#if arch(arm64)
import Foundation
import MLX
import MLXAudioSTT

/// MLX（Apple Silicon GPU）离线 ASR 引擎：Cohere Transcribe 2.0 Nano 的 MLX 权重
/// （`mlx-audio-swift`），实现与 `SherpaOfflineAsrEngine` 同构的 `OfflineAsrEngine`
/// （整段 16kHz 单声道 PCM16 → 文本），供 `LocalAsrClient` 在同一流式调度下替换使用。
///
/// 平台门控：整个文件以 `#if arch(arm64)` 编译——Intel Mac 不引入 MLX 引擎，其
/// `LocalAsrModel.cohereTranscribeMLX` 在配置解析阶段即回退 sherpa-onnx。运行时以
/// MLX Metal 后端推理，故要求 macOS 14+（与 app 部署目标一致，见 Package.swift）。
///
/// 加载时机：模型加载为**懒加载**（首次 `decode` 时、在 worker 线程）——MLX 权重约
/// 0.6GB，绝不可在 `start`（主线程）同步加载；引擎跨会话复用（`LocalAsrClient` 缓存），
/// 仅首个会话付一次加载代价。加载失败经 `decode` 返回空文本如实降级（与 sherpa
/// 解码失败同口径；不静默切云端）。
///
/// 目录校验在 `LocalAsrClient.validateModelsDir(_:model:)`（start 前置快速报错）；
/// 此处只负责加载与推理。
///
/// 精度口径：MLX Metal kernel 的默认编译（SwiftPM 无 xcconfig）与上游参考（Python MLX，
/// `MTL_FAST_MATH=NO`）存在数值差异；P2 评测（xcodebuild + `Config/MLX.xcconfig`）
/// 的 CER 达标，SwiftPM 构建下 §9.4 回放与 P2 口径一致（真机复测为准）。见方案 §9.3/§9.4。
public final class MLXOfflineAsrEngine: OfflineAsrEngine {

    /// 转写模式：clean（去口语、加标点与 ITN，对齐 sherpa 的 use_punct/use_itn=1）。
    /// P2 实测 clean 与 verbatim 在本项目语料上等价（§9.3）。
    private static let transcriptMode: CohereTranscribe2Options.TranscriptMode = .clean

    /// 显式语言提示。Cohere Transcribe 2 在默认 `auto` 下会**逐次解码自行判定语言**：
    /// 流式 partial 的头几轮窗口极短（首轮仅几十~几百 ms），判定极不稳定，会先吐
    /// 英文/日语/西语等乱词（实测英文 “Yeah/What/Okay”、西语 “Fantástico/Bueno”、
    /// 日语 “これは/私の名前”）再随音频增长收敛到中文——即用户反馈的「先出英文/
    /// 日语词后改中文」。固定为 `zh` 与 sherpa Cohere 路径的占位语言同口径（见
    /// `SherpaOfflineAsrEngine.coherePlaceholderLanguage`），消除 partial 语言漂移。
    private static let languageHint = "zh"

    private let modelDir: String
    /// 已加载模型（懒加载后缓存；仅 worker 线程读写，无需加锁）。
    private var model: (any STTGenerationModel)?

    /// MLX 权重目录（`LocalAsrClient` 已按 `validateModelsDir` 校验存在性；加载在首次 decode）。
    public init(modelDir: String) {
        self.modelDir = modelDir
    }

    // MARK: - OfflineAsrEngine

    public func decode(_ samples: [Int16]) -> String {
        guard !samples.isEmpty else { return "" }
        guard let model = ensureModelLoaded() else { return "" }

        var floats = [Float](repeating: 0, count: samples.count)
        for (i, s) in samples.enumerated() { floats[i] = Float(s) / 32768.0 }
        let audio = MLXArray(floats)

        do {
            if let cohere = model as? CohereTranscribe2Model {
                var options = CohereTranscribe2Options(
                    transcriptMode: Self.transcriptMode, wordTimestamps: false)
                options.inputSampleRate = 16000
                let output = try cohere.generate(
                    audio: audio,
                    generationParameters: Self.generationParameters(
                        model, language: Self.languageHint),
                    options: options)
                return output.text
            }
            // 兜底：非 Cohere 权重走协议默认 generate（verbatim）。
            return model.generate(
                audio: audio,
                generationParameters: model.defaultGenerationParameters).text
        } catch {
            NSLog("MLX ASR decode failed: %@", String(describing: error))
            return ""
        }
    }

    /// 把模型默认生成参数复制一份、仅覆盖语言：`STTGenerateParameters` 字段为 `let`，
    /// 无法就地改，故显式重建（其余默认值原样保留）。
    private static func generationParameters(
        _ model: any STTGenerationModel, language: String
    ) -> STTGenerateParameters {
        let d = model.defaultGenerationParameters
        return STTGenerateParameters(
            maxTokens: d.maxTokens, temperature: d.temperature, topP: d.topP, topK: d.topK,
            verbose: d.verbose, language: language,
            chunkDuration: d.chunkDuration, minChunkDuration: d.minChunkDuration,
            repetitionPenalty: d.repetitionPenalty, repetitionContextSize: d.repetitionContextSize,
            kvBits: d.kvBits, kvGroupSize: d.kvGroupSize, quantizedKVStart: d.quantizedKVStart,
            task: d.task)
    }

    // MARK: - 懒加载（worker 线程）

    /// 首次调用时同步等待异步 `STT.loadModel` 完成；此后命中缓存。
    private func ensureModelLoaded() -> (any STTGenerationModel)? {
        if let model { return model }
        let box = LoadResult()
        let semaphore = DispatchSemaphore(value: 0)
        let dir = modelDir
        Task.detached {
            do {
                box.model = try await STT.loadModel(modelRepo: dir)
            } catch {
                box.error = error
            }
            semaphore.signal()
        }
        semaphore.wait()
        if let model = box.model {
            self.model = model
            NSLog("MLX ASR model loaded: %@", dir)
            return model
        }
        NSLog("MLX ASR model load failed: %@", String(describing: box.error))
        return nil
    }

    /// 加载结果跨线程传递用的可变盒（`Task.detached` 与阻塞线程间以信号量同步）。
    private final class LoadResult: @unchecked Sendable {
        var model: (any STTGenerationModel)?
        var error: Error?
    }
}
#endif
