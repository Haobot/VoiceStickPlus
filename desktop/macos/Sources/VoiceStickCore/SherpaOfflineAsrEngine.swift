import CSherpaOnnx
import Foundation

/// 离线 ASR 推理引擎抽象：生产实现包 sherpa-onnx C API；测试注入假引擎，
/// 在无模型环境下驱动 LocalAsrClient 的流式调度逻辑（与 Windows 同构）。
public protocol OfflineAsrEngine: AnyObject {
    /// 对整段 16kHz 单声道 PCM16 做一次离线推理，返回文本。
    /// 仅在 LocalAsrClient 的 worker 线程调用，实现无需自身加锁。
    func decode(_ samples: [Int16]) -> String
}

/// 生产引擎：运行时 dlopen libsherpa-onnx-c-api.dylib 并绑定 C API。
///
/// 不在链接期绑定（仓库无 dylib 也能构建，见 Sources/CSherpaOnnx/README.md）。
/// dylib 搜索顺序（取第一个存在者）：
/// 1. env `VOICESTICK_SHERPA_ONNX_DIR` 指向目录下的 `lib/libsherpa-onnx-c-api.dylib`
///    （真机 smoke/开发机覆盖用）；
/// 2. app bundle `Contents/Frameworks/libsherpa-onnx-c-api.dylib`（打包形态）；
/// 3. `~/Library/Application Support/VoiceStick/models/sherpa-onnx/lib/`
///    （开发形态，scripts/setup-mac-local-asr.sh 的安装位）。
/// dylib 对 libonnxruntime.dylib 的 @rpath 依赖由其自带 LC_RPATH=@loader_path
/// 解析——两个 dylib 同目录放置即可。
///
/// 支持两种模型族（`LocalAsrModel`，与 Windows `local_asr_client_win.cc`
/// SherpaOfflineAsrEngine 同构）：
/// - `senseVoice`：`model.int8.onnx` + `tokens.txt`；language 恒 auto（忽略入参）、
///   use_itn=1、feat 16kHz/80 维。
/// - `cohereTranscribe`：`encoder.onnx`(+`.data`) + `decoder.onnx`(+`.data`) +
///   `tokens.txt`；多语种自动识别，但上游实现仍要求传一个合法 language 占位符
///   （空/非法会拒绝建识别器或解码恒空），故引擎内部固定为 `coherePlaceholderLanguage`；
///   use_punct/use_itn=1；feat 16kHz/128 维（上游引擎内部亦强制覆盖，见下）。
///
/// 共同点：decoding_method=greedy_search（cohere 上游只支持 greedy，否则退出进程）。
public final class SherpaOfflineAsrEngine: OfflineAsrEngine {

    public enum EngineError: Error {
        case dylibNotFound(searched: [String])
        case symbolMissing(String)
        case recognizerCreateFailed
    }

    /// Cohere 识别语言占位符：Nano 导出会自行识别语言（实测 en/zh 对同段音频
    /// 输出一致），但上游 sherpa 实现仍强制要求一个合法 language 值（空字符串
    /// 会拒绝解码、非法值会拒绝建识别器），故此占位值固定、不再由配置暴露。
    static let coherePlaceholderLanguage = "zh"

    /// dylib 文件名（sherpa-onnx v2.0.4 官方 release 布局）。
    static let libraryName = "libsherpa-onnx-c-api.dylib"

    private var handle: UnsafeMutableRawPointer?
    private var recognizer: OpaquePointer?

    // dlsym 绑定的 C API（类型来自 vendored 头，@convention(c) 精确对齐）。
    private var createRecognizer: (@convention(c) (
        UnsafePointer<SherpaOnnxOfflineRecognizerConfig>?) -> OpaquePointer?)!
    private var destroyRecognizer: (@convention(c) (OpaquePointer?) -> Void)!
    private var createStream: (@convention(c) (OpaquePointer?) -> OpaquePointer?)!
    private var acceptWaveform: (@convention(c) (
        OpaquePointer?, Int32, UnsafePointer<Float>?, Int32) -> Void)!
    private var decodeStream: (@convention(c) (OpaquePointer?, OpaquePointer?) -> Void)!
    private var getResult: (@convention(c) (
        OpaquePointer?) -> UnsafePointer<SherpaOnnxOfflineRecognizerResult>?)!
    private var destroyResult: (@convention(c) (
        UnsafePointer<SherpaOnnxOfflineRecognizerResult>?) -> Void)!
    private var destroyStream: (@convention(c) (OpaquePointer?) -> Void)!

    /// 运行时 dylib 是否已就位（搜索序任一命中即真；设置状态行用，存在性检查）。
    public static func runtimeDylibAvailable() -> Bool {
        librarySearchPaths().contains { FileManager.default.fileExists(atPath: $0) }
    }

    /// dylib 搜索路径列表（出错时供诊断输出）。
    public static func librarySearchPaths() -> [String] {
        var paths: [String] = []
        if let env = ProcessInfo.processInfo.environment["VOICESTICK_SHERPA_ONNX_DIR"],
           !env.isEmpty {
            paths.append(env + "/lib/" + libraryName)
        }
        paths.append(Bundle.main.bundleURL.path + "/Contents/Frameworks/" + libraryName)
        if let appSupport = FileManager.default.urls(
            for: .applicationSupportDirectory, in: .userDomainMask).first {
            paths.append(appSupport.appendingPathComponent(
                "VoiceStick/models/sherpa-onnx/lib/" + libraryName).path)
        }
        return paths
    }

    /// - Parameters:
    ///   - model: 模型族（决定 ONNX 布局与 config 通道）。
    ///   - modelsDir: 模型目录（SenseVoice 含 model.int8.onnx + tokens.txt；
    ///     Cohere 含 encoder/decoder（各带 .data）+ tokens.txt）。
    ///   - numThreads: 推理线程数（Windows 同参默认 2）。
    ///   - libraryDir: 显式 dylib 所在目录（含 lib/ 子目录的根）；nil = 按搜索序。
    public init(model: LocalAsrModel, modelsDir: String,
                numThreads: Int32 = 2, libraryDir: String? = nil) throws {
        // 1) dlopen（RTLD_LOCAL|GLOBAL 均可； sherpa 头无回调注册，LOCAL 即可）。
        let dylibPath: String
        if let libraryDir {
            dylibPath = libraryDir + "/lib/" + Self.libraryName
        } else {
            dylibPath = Self.librarySearchPaths().first { FileManager.default.fileExists(atPath: $0) }
                ?? (Self.librarySearchPaths().first ?? "")
        }
        guard let handle = dlopen(dylibPath, RTLD_NOW | RTLD_LOCAL) else {
            throw EngineError.dylibNotFound(searched: Self.librarySearchPaths())
        }
        self.handle = handle

        // 2) dlsym 绑定（逐个检查，任一缺失即失败——半绑定引擎不可用）。
        var missing: String?
        func bind(_ name: String) -> UnsafeMutableRawPointer? {
            if let p = dlsym(handle, name) { return p }
            if missing == nil { missing = name }
            return nil
        }

        if let p = bind("SherpaOnnxCreateOfflineRecognizer") {
            createRecognizer = unsafeBitCast(p, to: (@convention(c) (
                UnsafePointer<SherpaOnnxOfflineRecognizerConfig>?) -> OpaquePointer?).self)
        }
        if let p = bind("SherpaOnnxDestroyOfflineRecognizer") {
            destroyRecognizer = unsafeBitCast(p, to: (@convention(c) (OpaquePointer?) -> Void).self)
        }
        if let p = bind("SherpaOnnxCreateOfflineStream") {
            createStream = unsafeBitCast(p, to: (@convention(c) (OpaquePointer?) -> OpaquePointer?).self)
        }
        if let p = bind("SherpaOnnxAcceptWaveformOffline") {
            acceptWaveform = unsafeBitCast(p, to: (@convention(c) (
                OpaquePointer?, Int32, UnsafePointer<Float>?, Int32) -> Void).self)
        }
        if let p = bind("SherpaOnnxDecodeOfflineStream") {
            decodeStream = unsafeBitCast(p, to: (@convention(c) (
                OpaquePointer?, OpaquePointer?) -> Void).self)
        }
        if let p = bind("SherpaOnnxGetOfflineStreamResult") {
            getResult = unsafeBitCast(p, to: (@convention(c) (
                OpaquePointer?) -> UnsafePointer<SherpaOnnxOfflineRecognizerResult>?).self)
        }
        if let p = bind("SherpaOnnxDestroyOfflineRecognizerResult") {
            destroyResult = unsafeBitCast(p, to: (@convention(c) (
                UnsafePointer<SherpaOnnxOfflineRecognizerResult>?) -> Void).self)
        }
        if let p = bind("SherpaOnnxDestroyOfflineStream") {
            destroyStream = unsafeBitCast(p, to: (@convention(c) (OpaquePointer?) -> Void).self)
        }
        if let missing {
            throw EngineError.symbolMissing(missing)
        }

        // 3) 创建 recognizer。config 里的 const char* 必须指向稳定内存且存活到
        //    create 调用结束（C API 在创建期拷贝）——withUnsafeBufferPointer
        //    嵌套保证各 cString 缓冲的生命周期覆盖 createRecognizer。
        let tokensPath = (modelsDir as NSString).appendingPathComponent("tokens.txt")
        var tokensC = Array(tokensPath.utf8CString)
        var providerC = Array("cpu".utf8CString)
        var decodeC = Array("greedy_search".utf8CString)

        switch model {
        case .senseVoice:
            let modelPath = (modelsDir as NSString).appendingPathComponent("model.int8.onnx")
            var modelC = Array(modelPath.utf8CString)
            var langC = Array("auto".utf8CString)
            modelC.withUnsafeBufferPointer { modelBuf in
            tokensC.withUnsafeBufferPointer { tokensBuf in
            langC.withUnsafeBufferPointer { langBuf in
            providerC.withUnsafeBufferPointer { providerBuf in
            decodeC.withUnsafeBufferPointer { decodeBuf in
                var config = SherpaOnnxOfflineRecognizerConfig()
                config.model_config.sense_voice.model = modelBuf.baseAddress
                config.model_config.sense_voice.language = langBuf.baseAddress
                config.model_config.sense_voice.use_itn = 1
                config.model_config.tokens = tokensBuf.baseAddress
                config.model_config.num_threads = numThreads
                config.model_config.provider = providerBuf.baseAddress
                config.feat_config.sample_rate = 16000
                config.feat_config.feature_dim = 80
                config.decoding_method = decodeBuf.baseAddress
                recognizer = createRecognizer(&config)
            }}}}}
        case .cohereTranscribe:
            let encoderPath = (modelsDir as NSString).appendingPathComponent("encoder.onnx")
            let decoderPath = (modelsDir as NSString).appendingPathComponent("decoder.onnx")
            var encoderC = Array(encoderPath.utf8CString)
            var decoderC = Array(decoderPath.utf8CString)
            var languageC = Array(Self.coherePlaceholderLanguage.utf8CString)
            encoderC.withUnsafeBufferPointer { encoderBuf in
            decoderC.withUnsafeBufferPointer { decoderBuf in
            tokensC.withUnsafeBufferPointer { tokensBuf in
            languageC.withUnsafeBufferPointer { languageBuf in
            providerC.withUnsafeBufferPointer { providerBuf in
            decodeC.withUnsafeBufferPointer { decodeBuf in
                var config = SherpaOnnxOfflineRecognizerConfig()
                config.model_config.cohere_transcribe.encoder = encoderBuf.baseAddress
                config.model_config.cohere_transcribe.decoder = decoderBuf.baseAddress
                config.model_config.cohere_transcribe.language = languageBuf.baseAddress
                config.model_config.cohere_transcribe.use_punct = 1
                config.model_config.cohere_transcribe.use_itn = 1
                config.model_config.tokens = tokensBuf.baseAddress
                config.model_config.num_threads = numThreads
                config.model_config.provider = providerBuf.baseAddress
                config.feat_config.sample_rate = 16000
                config.feat_config.feature_dim = 128
                config.decoding_method = decodeBuf.baseAddress
                recognizer = createRecognizer(&config)
            }}}}}}
        case .cohereTranscribeMLX:
            // MLX 权重不经 sherpa-onnx；由 `LocalAsrClient` 路由到 MLXOfflineAsrEngine，
            // 不会构造本引擎。防御性拒绝（而非静默建错识别器）。
            throw EngineError.recognizerCreateFailed
        }
        guard recognizer != nil else {
            throw EngineError.recognizerCreateFailed
        }
    }

    deinit {
        if let recognizer {
            destroyRecognizer(recognizer)
        }
        if let handle {
            dlclose(handle)
        }
    }

    public func decode(_ samples: [Int16]) -> String {
        guard let recognizer else { return "" }
        guard let stream = createStream(recognizer) else { return "" }
        defer { destroyStream(stream) }
        var floats = [Float](repeating: 0, count: samples.count)
        for (i, s) in samples.enumerated() {
            floats[i] = Float(s) / 32768.0
        }
        floats.withUnsafeBufferPointer { buf in
            acceptWaveform(stream, 16000, buf.baseAddress, Int32(floats.count))
        }
        decodeStream(recognizer, stream)
        guard let result = getResult(stream) else { return "" }
        defer { destroyResult(result) }
        guard let text = result.pointee.text else { return "" }
        return String(cString: text)
    }
}
