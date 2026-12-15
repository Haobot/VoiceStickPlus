import Foundation

/// 本地离线 ASR 客户端：sherpa-onnx（SenseVoice-Small int8 / Cohere Transcribe 2.0
/// Nano int4）或 MLX（Cohere Transcribe 2.0 Nano MLX 权重，Apple Silicon）。
/// 实现标准 `ASRClient` 接口——协调器经工厂切换本地/云端，音频管线零改动。
/// 与 Windows `local_asr_client_win.cc` 同构（含调度语义），双端行为对拍口径：
///
/// 数据流：`sendOggOpusChunk` 攒 Ogg 字节流（与 BLE 路径同格式），worker 线程
/// 按节流周期（默认 300ms，见 `defaultPartialIntervalMs`；周期基准=本轮解码起点，
/// 实际周期 = max(interval, 单次推理)）对「当前全量音频」增量
/// Opus 解码 + 离线模型滚动重解码，
/// 录音期间持续触发 onPartial（空文本不上报，录音起始静音阶段保持 Listening
/// 显示）；isLast 时最终推理触发 onFinal——无新增样本则复用上次推理结果
/// （松键即出，省一次推理）。回调在 worker 线程触发（与云端客户端的网络线程
/// 语义一致，协调器侧回调已按异步设计）。
///
/// 失败语义：模型缺失/引擎初始化失败在 `start` 如实返回 false（`lastStartError`
/// 供 UI 展示），**绝不静默降级云端**（选本地的用户目的就是不出网）；
/// 音频解析错误仅 final 阶段上报（partial 阶段静默跳过——与云端网络抖动
/// 不杀会话同口径）。
///
/// 线程模型：worker 通过 `WorkerContext` 锚定（线程闭包强捕获 ctx、ctx 弱引用
/// owner）——deinit 置 shuttingDown 后无需等待线程退出，也不存在 worker 访问
/// 已释放 self 的窗口（Swift 无 Thread.join，此为无 UAF 的等价形态）。
public final class LocalAsrClient: ASRClient {

    /// partial 推理节流周期默认值（ms）：**相邻两轮解码起点**的最小间隔——首块立即
    /// 解码尽快出首个 partial，其后每轮以此为基准；单次推理耗时超过该值时下一轮立即
    /// 追赶（背压退避），故实际周期 = max(该值, 单次推理耗时)，长句不会被推理二次放大。
    /// 2026-12-10 由 600 下调为 300（缩短文字流动间隔，见
    /// Doc/Plan/local-asr-streaming-latency-optimization.md §6 P0）；可经
    /// `[local_asr].partial_interval_ms` 覆盖（与 Windows 同名键）。
    public static let defaultPartialIntervalMs = 300

    public var onPartial: ((String) -> Void)?
    public var onSegment: ((ASRSegment) -> Void)?
    public var onFinal: ((String) -> Void)?
    public var onError: ((String) -> Void)?
    public var onUpgradeURL: ((URL, String) -> Void)?

    /// start 失败原因（与 Windows LastStartError 同口径，设置界面共用）。
    public private(set) var lastStartError = ""

    private let model: LocalAsrModel
    private let modelsDir: String
    private let numThreads: Int32
    /// partial 推理节流周期（秒）：来自 `partialIntervalMs`（默认 300ms）。
    private let partialInterval: TimeInterval
    /// 实际使用的推理引擎：生产 = SherpaOfflineAsrEngine，测试 = 构造注入的假引擎
    ///（跳过模型校验与创建）。**跨会话复用**：首个 start 创建后缓存于此，后续 start
    /// 直接复用（与 Windows `impl_->engine` 同构）——否则每会话都会重建识别器、
    /// 重载整份模型（实测每次 +~1.4s，直接拖长首字延迟）。仅 start 调用线程读写。
    private var engine: OfflineAsrEngine?

    /// worker 锚定上下文（线程闭包强持有；生命周期覆盖 owner）。
    private let ctx = WorkerContext()

    // MARK: - 生命周期

    /// - Parameters:
    ///   - model: 模型族（决定目录布局/校验文件/解码参数）。
    ///   - modelsDir: 模型目录（SenseVoice 含 model.int8.onnx + tokens.txt；
    ///     Cohere 含 encoder/decoder（各带 .data）+ tokens.txt）。
    ///   - numThreads: 推理线程数（与 Windows 同默认 2：离线模型短句足够）。
    ///   - partialIntervalMs: partial 节流周期（ms），来自 `[local_asr].partial_interval_ms`
    ///     （默认 300，与 Windows 同名键）。
    ///   - engineOverride: 测试注入假引擎；非空时跳过模型目录校验与生产引擎创建。
    public init(model: LocalAsrModel = .default, modelsDir: String,
                numThreads: Int32 = 2,
                partialIntervalMs: Int = LocalAsrClient.defaultPartialIntervalMs,
                engineOverride: OfflineAsrEngine? = nil) {
        self.model = model
        self.modelsDir = modelsDir
        self.numThreads = numThreads
        self.partialInterval = TimeInterval(max(1, partialIntervalMs)) / 1000
        self.engine = engineOverride
    }

    deinit {
        ctx.lock()
        ctx.shuttingDown = true
        ctx.unlock()
        ctx.wake()
    }

    // MARK: - ASRClient

    public func start(options: ASRSessionOptions) -> Bool {
        lastStartError = ""

        var engine = self.engine
        if engine == nil {
            // P3b：模型族即引擎选择——`.cohereTranscribeMLX`（仅 arm64 可解析到）走 MLX
            // 引擎（Apple Silicon GPU），其余走 sherpa-onnx（CPU）。Intel 上 MLX 项在
            // `LocalAsrModel.fromConfig` 已回退，不会到达这里。
            // 见 Doc/Plan/macos-local-asr-mlx-evaluation-and-plan-2026-12-10.md §6。
            #if arch(arm64)
            if model == .cohereTranscribeMLX {
                if let error = LocalAsrClient.validateModelsDir(modelsDir, model: model) {
                    lastStartError = error
                    return false
                }
                engine = MLXOfflineAsrEngine(modelDir: modelsDir)
                self.engine = engine
            }
            #endif
        }
        if engine == nil {
            if let error = LocalAsrClient.validateModelsDir(modelsDir, model: model) {
                lastStartError = error
                return false
            }
            do {
                engine = try SherpaOfflineAsrEngine(
                    model: model, modelsDir: modelsDir, numThreads: numThreads)
                // 跨会话复用：缓存回属性，后续 start 直接命中，避免每会话重建识别器、
                // 重载整份模型（与 Windows `impl_->engine` 同构）。
                self.engine = engine
            } catch {
                lastStartError = Self.describeEngineError(error)
                return false
            }
        }
        guard let engine else { return false }

        // 引擎跨会话复用；会话输入状态整体重置（丢弃上一会话/取消后的残留数据）。
        ctx.lock()
        let engineNew = ctx.engine == nil
        ctx.cancelled = false
        ctx.engine = engine
        ctx.owner = self   // 回调出口桥（emit* 经 weak owner 派发）
        ctx.partialInterval = partialInterval
        ctx.resetSessionLocked()
        let needWorker = !ctx.workerStarted
        ctx.workerStarted = true
        ctx.unlock()
        ctx.wake()
        if needWorker {
            let thread = Thread { [ctx] in LocalAsrClient.runWorker(ctx) }
            thread.name = "LocalAsrClient.worker"
            thread.start()
        }
        if engineNew {
            // kind 区分实际引擎（P3a MLX / 默认 sherpa）——否则 MLX 路径会误报 model=sense-voice。
            #if arch(arm64)
            let engineKind = (engine is MLXOfflineAsrEngine) ? "mlx" : "sherpa"
            #else
            let engineKind = "sherpa"
            #endif
            NSLog("LocalAsr engine ready kind=%@ model=%@ models=%@ threads=%d",
                  engineKind, model.rawValue, modelsDir, numThreads)
        }
        return true
    }

    public func sendOggOpusChunk(_ data: Data, isLast: Bool) {
        guard engine != nil || ctx.engine != nil else { return }
        let arrival = LatencyTrace.now()
        ctx.lock()
        if ctx.oggBuffer.isEmpty { ctx.firstChunkUptime = arrival }
        ctx.oggBuffer.append(data)
        ctx.oggVersion += 1
        ctx.chunkCount += 1
        ctx.lastChunkUptime = arrival
        if isLast { ctx.isLastReceived = true }
        ctx.unlock()
        // 逐块唤醒 worker：录音期间即按节流周期滚动推理产出 partial。
        ctx.wake()
    }

    /// 协议兜底：云端客户端用 finish 结束会话；本地路径的结束信号走
    /// isLast chunk，这里幂等补位（已 isLast 时无操作）。
    public func finish() {
        ctx.lock()
        let alreadyLast = ctx.isLastReceived
        if !alreadyLast { ctx.isLastReceived = true }
        ctx.unlock()
        if !alreadyLast { ctx.wake() }
    }

    public func cancel() {
        ctx.lock()
        ctx.cancelled = true
        ctx.resetSessionLocked()   // 清积压并递增 sessionId，worker 丢弃增量态
        ctx.unlock()
        ctx.wake()
        // 引擎跨会话复用不销毁；下次 start 重置取消态即可。
    }

    // MARK: - 校验（与 Windows Validate*ModelsDir 同口径文案）

    /// 校验模型目录是否含所选模型族所需文件：有效返回 nil，无效返回中文错误描述
    /// （只查存在性，不哈希——UI 线程也调用，不能冻结）。
    /// - SenseVoice：model.int8.onnx + tokens.txt。
    /// - Cohere Transcribe Nano：encoder.onnx(+.data) + decoder.onnx(+.data) + tokens.txt。
    /// - Cohere Transcribe Nano（MLX）：config.json + 至少一个 *.safetensors 权重。
    public static func validateModelsDir(_ modelsDir: String, model: LocalAsrModel = .default) -> String? {
        let fm = FileManager.default
        func path(_ name: String) -> String {
            (modelsDir as NSString).appendingPathComponent(name)
        }
        switch model {
        case .senseVoice:
            guard fm.fileExists(atPath: path("model.int8.onnx")),
                  fm.fileExists(atPath: path("tokens.txt")) else {
                return "本地识别模型未就位: \(modelsDir)（需 SenseVoice model.int8.onnx 与 tokens.txt）"
            }
            return nil
        case .cohereTranscribe:
            for name in ["encoder.onnx", "encoder.onnx.data",
                         "decoder.onnx", "decoder.onnx.data", "tokens.txt"]
            where !fm.fileExists(atPath: path(name)) {
                return "本地识别模型未就位: \(modelsDir)（需 Cohere Transcribe encoder.onnx、"
                    + "encoder.onnx.data、decoder.onnx、decoder.onnx.data 与 tokens.txt）"
            }
            return nil
        case .cohereTranscribeMLX:
            guard fm.fileExists(atPath: path("config.json")) else {
                return "本地识别模型未就位: \(modelsDir)（需 MLX 权重 config.json）"
            }
            let hasWeights = (try? fm.contentsOfDirectory(atPath: modelsDir))?.contains {
                $0.hasSuffix(".safetensors")
            } ?? false
            guard hasWeights else {
                return "本地识别模型未就位: \(modelsDir)（需 MLX 权重 *.safetensors）"
            }
            return nil
        }
    }

    private static func describeEngineError(_ error: Error) -> String {
        if case SherpaOfflineAsrEngine.EngineError.dylibNotFound(let searched) = error {
            return "本地识别运行时未就位（libsherpa-onnx-c-api.dylib），搜索过: "
                + searched.joined(separator: "; ")
                + "。可用 scripts/setup-mac-local-asr.sh 安装。"
        }
        return "本地识别引擎初始化失败（模型损坏或不受支持）"
    }

    // MARK: - worker 状态锚（线程闭包强捕获；owner 弱引用）

    final class WorkerContext {
        let cond = NSCondition()
        var shuttingDown = false
        var cancelled = false
        var workerStarted = false
        var sessionId: UInt64 = 0     // start/cancel 递增：worker 据此丢弃增量状态
        var oggVersion: UInt64 = 0    // 每次追加递增：worker 据此判断有新数据
        var isLastReceived = false
        var oggBuffer = Data()
        /// partial 节流周期（秒）：start 时由实例写入，worker 读出（恒定值）。
        var partialInterval = TimeInterval(LocalAsrClient.defaultPartialIntervalMs) / 1000
        // 延迟埋点（VOICESTICK_LATENCY_TRACE=1 时有意义）：chunk 计数与首/末到达时刻，
        // 供 worker 计算「新音频等了多少毫秒才被解码」（wait_ms / lag_ms）。
        var chunkCount = 0
        var firstChunkUptime: UInt64 = 0
        var lastChunkUptime: UInt64 = 0
        // 强引用：引擎生命周期 = ctx = client（Windows「引擎跨会话复用」语义）。
        // 曾为 weak 且 start 局部变量是唯一强引用——start 返回即释放引擎，
        // sendOggOpusChunk 守卫两引用皆空静默丢音频、worker 永睡（真机 stuck
        // listening 根因，2026-10-29；单测走 engineOverride 路径未覆盖）。
        var engine: OfflineAsrEngine?
        weak var owner: LocalAsrClient?

        func lock() { cond.lock() }
        func unlock() { cond.unlock() }
        func wake() {
            cond.lock()
            cond.broadcast()
            cond.unlock()
        }

        func resetSessionLocked() {
            sessionId += 1
            oggVersion += 1
            oggBuffer.removeAll(keepingCapacity: true)
            isLastReceived = false
            chunkCount = 0
            firstChunkUptime = 0
            lastChunkUptime = 0
        }

        func isCancelledLocked() -> Bool { cancelled }

        /// worker 侧回调出口：owner 释放后自动失效（weak），线程零 self 访问。
        var emitPartial: ((String) -> Void)? { owner?.onPartial }
        var emitFinal: ((String) -> Void)? { owner?.onFinal }
        var emitError: ((String) -> Void)? { owner?.onError }

        /// 无锁快照取消位（Windows atomic 语义的等价读）。
        func snapshotCancelled() -> Bool {
            lock()
            defer { unlock() }
            return cancelled
        }
    }

    // MARK: - worker 主循环（Windows WorkerMain 的 1:1 移植）

    private static func runWorker(_ ctx: WorkerContext) {
        // worker 私有增量状态（锁外独占），随 sessionId 变化整体重置。
        var mySession: UInt64 = 0
        var myVersion: UInt64 = 0
        var sessionFinalDone = false
        var throttleArmed = false
        var nextDecodeTime = Date.distantPast
        var decoder: AudioOpusDecoder?
        var pcm = [Int16]()
        var packetsDecoded = 0
        var lastText = ""                  // 上次推理文本（final 无新样本时复用）
        var lastDecodedSamples = 0
        // 延迟埋点：本会话解码次数 / 推理耗时累计与峰值 / 上次上屏时刻（算 gap_ms）。
        var decodeCount = 0
        var inferSumMs = 0.0
        var inferMaxMs = 0.0
        var lastEmitUptime: UInt64 = 0

        while true {
            var ogg = Data()
            var session: UInt64 = 0
            var finalJob = false
            var cancelledNow = false
            var engine: OfflineAsrEngine?
            ctx.lock()
            while true {
                if ctx.shuttingDown {
                    ctx.unlock()
                    return
                }
                finalJob = ctx.isLastReceived && !sessionFinalDone
                // 空 buffer 的版本变化是 start/cancel 的重置产物，不算新数据
                //（否则首个真音频块会被误武装的节流挡住 600ms）。
                let hasNew = ctx.oggVersion > myVersion && !ctx.oggBuffer.isEmpty
                // 会话首块立即解码（尽快出首个 partial），其后按节流周期。
                if finalJob || (hasNew && !throttleArmed) { break }
                if hasNew, Date() >= nextDecodeTime { break }
                // 无新数据睡到事件；有新数据睡到节流点（虚假唤醒由谓词兜底）。
                _ = ctx.cond.wait(until: hasNew ? nextDecodeTime : .distantFuture)
            }
            session = ctx.sessionId
            finalJob = ctx.isLastReceived && !sessionFinalDone
            cancelledNow = ctx.isCancelledLocked()
            engine = ctx.engine
            ogg.append(ctx.oggBuffer)
            myVersion = ctx.oggVersion
            // 埋点快照：本会话 chunk 数 / 首末块时刻（算 wait_ms / lag_ms / span）。
            let chunkCount = ctx.chunkCount
            let firstChunk = ctx.firstChunkUptime
            let arrival = ctx.lastChunkUptime
            let partialInterval = ctx.partialInterval
            ctx.unlock()
            // 出锁即「解码开始」：与 arrival 的差 = 新音频被节流压了多久（wait_ms）。
            let jobStart = LatencyTrace.now()
            // 本轮解码起点（Date 版）：下轮节流以此为基准（P1c）——使周期
            // = max(interval, 本轮推理耗时)，而非「推理耗时 + interval」。
            // 长句推理 > interval 时下轮立即追赶（背压退避），gap 不被二次放大。
            let roundStartDate = Date()

            if session != mySession {   // 新会话：丢弃上轮增量状态
                mySession = session
                sessionFinalDone = false
                throttleArmed = false
                decoder = try? AudioOpusDecoder()
                pcm.removeAll(keepingCapacity: true)
                packetsDecoded = 0
                lastText = ""
                lastDecodedSamples = 0
                decodeCount = 0
                inferSumMs = 0
                inferMaxMs = 0
                lastEmitUptime = 0
                LatencyTrace.currentSession = session
            }
            if cancelledNow { continue }   // 已取消：丢弃积压，挂起等新会话

            // 引擎由 start 保证就位；解码器创建失败按 final 错误上报防忙转。
            guard let engine else {
                if finalJob {
                    ctx.emitError?("本地识别失败：引擎不可用")
                    sessionFinalDone = true
                }
                continue
            }
            guard let decoder else {
                if finalJob {
                    ctx.emitError?("本地识别失败：Opus 解码器创建失败")
                    sessionFinalDone = true
                }
                continue
            }

            // 增量解析+解码 ogg 快照中尚未解码的 Opus packet，追加 pcm。
            var errorText: String?
            let demuxStart = LatencyTrace.now()
            let appendOK = Self.appendNewPackets(ogg, &packetsDecoded, decoder, &pcm, &errorText)
            let opusMs = LatencyTrace.ms(LatencyTrace.now() - demuxStart)
            if !appendOK {
                if finalJob {
                    ctx.emitError?("本地识别失败：" + (errorText ?? "音频数据无法解析"))
                    sessionFinalDone = true
                } else if !throttleArmed {   // 首块即失败：武装节流防高频重试
                    throttleArmed = true
                    nextDecodeTime = roundStartDate.addingTimeInterval(partialInterval)
                }
                continue
            }
            if pcm.isEmpty {
                if finalJob {
                    ctx.emitError?("本地识别失败：无有效音频样本")
                    sessionFinalDone = true
                }
                continue
            }
            if pcm.count == lastDecodedSamples {
                // 无新音频样本：final 直接复用上次推理结果（松键即出，省一次推理）。
                if finalJob, !ctx.snapshotCancelled() {
                    let emitT = LatencyTrace.now()
                    LatencyTrace.emit("decode",
                                      "kind=final sid=\(session) reused=1 "
                                      + "lag_ms=\(LatencyTrace.f(LatencyTrace.delta(from: arrival, to: emitT))) "
                                      + "gap_ms=\(LatencyTrace.f(LatencyTrace.delta(from: lastEmitUptime, to: emitT))) "
                                      + "chars=\((lastText as NSString).length)")
                    ctx.emitFinal?(lastText)
                    sessionFinalDone = true
                    Self.emitSessionSummary(session: session, chunkCount: chunkCount,
                                            firstChunk: firstChunk, arrival: arrival,
                                            decodeCount: decodeCount, inferSumMs: inferSumMs,
                                            inferMaxMs: inferMaxMs)
                }
                continue
            }
            let inferStart = LatencyTrace.now()
            let text = engine.decode(pcm)
            let inferMs = LatencyTrace.ms(LatencyTrace.now() - inferStart)
            if ctx.snapshotCancelled() { continue }
            lastText = text
            lastDecodedSamples = pcm.count
            // P1c：下一轮节流基准 = 本轮解码起点（而非推理结束）——周期
            // = max(interval, 本轮推理)，长句推理超 interval 时立即追赶（见上）。
            nextDecodeTime = roundStartDate.addingTimeInterval(partialInterval)
            throttleArmed = true
            decodeCount += 1
            inferSumMs += inferMs
            inferMaxMs = max(inferMaxMs, inferMs)

            let emitT = LatencyTrace.now()
            let pcmSeconds = Double(pcm.count) / 16000.0
            LatencyTrace.emit("decode",
                              "kind=\(finalJob ? "final" : "partial") sid=\(session) "
                              + "wait_ms=\(LatencyTrace.f(LatencyTrace.delta(from: arrival, to: jobStart))) "
                              + "opus_ms=\(LatencyTrace.f(opusMs)) "
                              + "infer_ms=\(LatencyTrace.f(inferMs)) "
                              + "pcm_s=\(LatencyTrace.f(pcmSeconds)) "
                              + "since_start_ms=\(LatencyTrace.f(LatencyTrace.delta(from: firstChunk, to: emitT))) "
                              + "lag_ms=\(LatencyTrace.f(LatencyTrace.delta(from: arrival, to: emitT))) "
                              + "gap_ms=\(LatencyTrace.f(LatencyTrace.delta(from: lastEmitUptime, to: emitT))) "
                              + "chars=\((text as NSString).length)")

            if finalJob {
                NSLog("LocalAsr final chars=%d pcm=%.2fs", (text as NSString).length, pcmSeconds)
                lastEmitUptime = emitT
                ctx.emitFinal?(text)
                sessionFinalDone = true
                Self.emitSessionSummary(session: session, chunkCount: chunkCount,
                                        firstChunk: firstChunk, arrival: arrival,
                                        decodeCount: decodeCount, inferSumMs: inferSumMs,
                                        inferMaxMs: inferMaxMs)
            } else if !text.isEmpty {
                // 空文本 partial 不上报：录音起始静音阶段保持 Listening 显示。
                lastEmitUptime = emitT
                ctx.emitPartial?(text)
            }
        }
    }

    /// 会话收尾摘要：chunk 数 / 音频到达跨度 / 解码次数 / 单次推理耗时统计——
    /// 用于核对「录音时长 vs 解码次数 vs 单次推理耗时」的关系（推理随音频增长）。
    private static func emitSessionSummary(
        session: UInt64, chunkCount: Int, firstChunk: UInt64, arrival: UInt64,
        decodeCount: Int, inferSumMs: Double, inferMaxMs: Double
    ) {
        guard LatencyTrace.enabled else { return }
        let avgMs = decodeCount > 0 ? inferSumMs / Double(decodeCount) : 0
        LatencyTrace.emit("session",
                          "sid=\(session) chunks=\(chunkCount) "
                          + "span_ms=\(LatencyTrace.f(LatencyTrace.delta(from: firstChunk, to: arrival))) "
                          + "decodes=\(decodeCount) infer_avg_ms=\(LatencyTrace.f(avgMs)) "
                          + "infer_max_ms=\(LatencyTrace.f(inferMaxMs))")
    }

    /// 增量解析+解码。返回 false = 解析/解码出错（partial 阶段调用方静默跳过；
    /// final 阶段由调用方统一报错）。
    private static func appendNewPackets(
        _ ogg: Data, _ packetsDecoded: inout Int,
        _ decoder: AudioOpusDecoder, _ pcm: inout [Int16],
        _ errorText: inout String?
    ) -> Bool {
        var stream = OggOpusStream()
        if !OggOpusDemuxer.parse(ogg, into: &stream), stream.packets.isEmpty {
            errorText = "音频数据无法解析"
            return false
        }
        if stream.packets.count <= packetsDecoded { return true }   // 无新包
        for packet in stream.packets[packetsDecoded...] {
            guard let frame = decoder.decode(packet) else {
                errorText = "Opus 解码出错"
                return false
            }
            pcm.append(contentsOf: frame)
        }
        packetsDecoded = stream.packets.count
        return true
    }
}
