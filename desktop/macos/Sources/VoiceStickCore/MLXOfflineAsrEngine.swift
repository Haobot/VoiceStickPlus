#if arch(arm64)
import Foundation
import MLX
import MLXAudioSTT

/// MLX（Apple Silicon GPU）离线 ASR 引擎：Cohere Transcribe 2.0 Nano 的 MLX 权重
/// （`mlx-audio-swift`），实现与 `SherpaOfflineAsrEngine` 同构的 `OfflineAsrEngine`
/// （整段 16kHz 单声道 PCM16 → 文本），供 `LocalAsrClient` 在同一流式调度下替换使用。
///
/// 平台门控：整个文件以 `#if arch(arm64)` 编译——Intel Mac 不引入 MLX 引擎，由
/// `LocalAsrClient` 回退 sherpa-onnx。运行时以 MLX Metal 后端推理，故要求 macOS 14+
/// （与 app 部署目标一致，见 Package.swift）。
///
/// 加载时机：模型加载为**懒加载**（首次 `decode` 时、在 worker 线程）——MLX 权重约
/// 0.6GB，绝不可在 `start`（主线程）同步加载；引擎跨会话复用（`LocalAsrClient` 缓存），
/// 仅首个会话付一次加载代价。加载失败经 `decode` 返回空文本如实降级（与 sherpa
/// 解码失败同口径；不静默切云端）。
///
/// 精度口径：MLX Metal kernel 的默认编译（SwiftPM 无 xcconfig）与上游参考（Python MLX，
/// `MTL_FAST_MATH=NO`）存在数值差异；P2 评测（xcodebuild + `Config/MLX.xcconfig`）
/// 的 CER 达标，SwiftPM 构建的误差需在 P3 真机复测。见方案 §9.3。
public final class MLXOfflineAsrEngine: OfflineAsrEngine {

    /// 转写模式：clean（去口语、加标点与 ITN，对齐 sherpa 的 use_punct/use_itn=1）。
    /// P2 实测 clean 与 verbatim 在本项目语料上等价（§9.3）。
    private static let transcriptMode: CohereTranscribe2Options.TranscriptMode = .clean

    private let modelDir: String
    /// 已加载模型（懒加载后缓存；仅 worker 线程读写，无需加锁）。
    private var model: (any STTGenerationModel)?

    /// MLX 权重目录显式指定（`VOICESTICK_MLX_MODEL_DIR`）时创建。
    /// 不做磁盘校验（`validateModelDir` 由调用方在 start 前置调用）；加载在首次 decode。
    public init(modelDir: String) {
        self.modelDir = modelDir
    }

    /// 目录存在性校验（仅供 start 快速报错；不做哈希，UI 线程可调用）。
    /// 需 `config.json` 与至少一个 `*.safetensors` 权重。
    public static func validateModelDir(_ dir: String) -> String? {
        let fm = FileManager.default
        guard fm.fileExists(atPath: (dir as NSString).appendingPathComponent("config.json")) else {
            return "MLX 识别模型未就位: \(dir)（需 config.json）"
        }
        let hasWeights = (try? fm.contentsOfDirectory(atPath: dir))?.contains {
            $0.hasSuffix(".safetensors")
        } ?? false
        guard hasWeights else {
            return "MLX 识别模型未就位: \(dir)（需 *.safetensors 权重）"
        }
        return nil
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
                    generationParameters: model.defaultGenerationParameters,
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
