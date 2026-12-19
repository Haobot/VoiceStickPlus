import CryptoKit
import Foundation
import VoiceStickCore  // N1: OggOpusMuxer 下沉 Core 后需显式导入

/// 腾讯云实时语音识别（WebSocket）客户端（逐行移植 Windows asr_client_tencent.cc）。
///
/// 协议要点（https://cloud.tencent.com/document/product/1093/48982）：
/// - 鉴权：URL 查询参数 HMAC-SHA1 签名（签名原文不含 wss:// 协议头）
/// - 音频数据：二进制帧。通用引擎直传 Opus（voice_format=10），每帧封装为
///   "opus"(4B) + 小端长度(2B) + Opus 一帧压缩数据
///   （Windows 头注释误写"大端"，实现与单测断言均为小端，此处对齐实现）；
///   Hy-ASR 只收裸 PCM（voice_format=1，16k/单声道/16bit 小端），同一份 Opus 帧在本地
///   解码后按 40ms 一片上行（引擎能力表见 VoiceStickCore.TencentAsrEngine）。
/// - 握手：连接建立后服务端立刻回确认帧 {"code":0,"message":"success","voice_id":…}；
///   引擎不可用时回错误 JSON（如 4001 参数不合法）并立即断开（2026-12-15 实测）。
///   通用引擎沿用「不等确认、连上即发」；Hy-ASR 等到确认帧再发——确认之前被拒就
///   整体回退 16k_zh，此时音频一个字节都还没发出去，无损。
/// - 结束识别：文本帧 JSON（{"type":"end"}）
/// - 识别结果：文本帧 JSON（slice_type 0=开始/1=中间/2=单句稳态；顶层 final=1 整段结束）
///
/// Hy-ASR 专有的三件事（其余引擎一概不走）：
/// 1. 握手被拒 → 回退 16k_zh（本次会话）并进入冷却期（进程级，10 分钟内不再试）。
/// 2. 单连接音频满 270s 滚动会话：挑一个句间停顿（本地能量判据）让旧连接发 end 收尾，
///    新连接接着发，文本跨连接拼接；等不到停顿则服务端稳态句结果到达时滚，290s 仍没有就强制滚。
///    带 end 的最后一块不滚（它自己就收尾）；滚动之后新连接才失败时交付已累积的文本，不整段报错。
/// 3. 能量门控（SpeechEnergyGate）：整段还没听到人声时，中间结果不下发、稳态句不累积，
///    压掉 Hy-ASR 在静音上的幻听（之后开口了，之前被拦的句子也不找回）。
///
/// 状态机：idle → starting（缓冲音频）→ streaming → finishing → idle
final class TencentASRClient: ASRClient {
    private enum SessionState {
        case idle
        case starting   // 等连接可用（Hy-ASR 还要等握手确认帧），缓冲音频
        case streaming  // 可发送音频数据
        case finishing  // 已发送 end，等待最终结果
    }

    private struct QueuedAudioChunk {
        let data: Data
        let isLast: Bool
    }

    /// 滚动会话时退役的旧连接：已发 end，等它把最后一句吐完（final=1）再开新连接。
    private struct RetiringSocket {
        let task: URLSessionWebSocketTask
        /// 这条连接的 word_list 时间轴相对整段的偏移（毫秒）。
        let timeOffsetMilliseconds: Int
    }

    private let config: AppConfig
    private let queue = DispatchQueue(label: "VoiceStick.TencentASRClient")
    private var webSocket: URLSessionWebSocketTask?
    private var sessionState: SessionState = .idle
    private var cancelled = false
    private var finalEmitted = false       // 本会话是否已触发 onFinal（防 final=1 与 close 兜底重复）
    private var currentVoiceID = ""
    private var latestTranscript = ""
    private var accumulatedFinalText = ""  // 累积各句 slice_type=2 稳态文本，整段结束(onFinal)时输出
    private var queuedAudioChunks: [QueuedAudioChunk] = []
    private var emittedDefiniteSegmentKeys: Set<String> = []
    private var sessionOptions = ASRSessionOptions()
    private var cachedVocabID = ""         // 本次运行自动创建的热词表 ID（跨会话复用）

    // ---- Hy-ASR（能力表与常量见 TencentAsrEngine）----
    /// 本会话依次尝试的引擎：配置引擎在前，Hy-ASR 被拒后轮到回退引擎。
    private var enginePlan: [String] = []
    private var engineIndex = 0
    private var opusDecoder: AudioOpusDecoder?
    private var pcmSlicer = TencentPcmSlicer()
    private let energyGate = SpeechEnergyGate()
    /// 当前连接已上行的音频时长（滚动判据）。
    private var sentAudioSeconds: Double = 0
    /// 当前连接的 word_list 时间轴相对整段的偏移（毫秒）：每滚动一次累加。
    private var timeOffsetMilliseconds = 0
    private var retiringSocket: RetiringSocket?
    private var handshakeTimer: DispatchWorkItem?
    private var retireTimer: DispatchWorkItem?
    private var decodeFailureLogged = false
    /// 音频已到滚动线，等句间停顿（或稳态句结果）就滚动会话。
    private var rolloverPending = false
    /// 门控未放行期间被拦下的稳态句数（只用于日志）。
    private var gatedSentenceCount = 0

    private var activeEngine: String {
        engineIndex < enginePlan.count ? enginePlan[engineIndex] : TencentAsrEngine.fallback
    }
    private var usesPcmUplink: Bool { TencentAsrEngine.requiresPcm(activeEngine) }
    /// 门控放行：通用引擎恒放行；Hy-ASR 要听到过人声。
    private var gateOpen: Bool { !usesPcmUplink || energyGate.hasSpeech }

    var onPartial: ((String) -> Void)?
    var onSegment: ((ASRSegment) -> Void)?
    var onFinal: ((String) -> Void)?
    var onError: ((String) -> Void)?
    var onUpgradeURL: ((URL, String) -> Void)?

    init(config: AppConfig) {
        self.config = config
    }

    deinit {
        webSocket?.cancel(with: .goingAway, reason: nil)
        retiringSocket?.task.cancel(with: .goingAway, reason: nil)
    }

    // ============================================================
    // ASRClient 接口
    // ============================================================

    @discardableResult
    func start(options: ASRSessionOptions) -> Bool {
        guard !config.activeTencentSecretID.isEmpty, !config.activeTencentSecretKey.isEmpty else {
            NSLog("TencentAsr config error: missing SecretId/SecretKey")
            notifyError("缺少腾讯云 SecretId/SecretKey")
            return false
        }
        guard !config.activeTencentAppid.isEmpty else {
            NSLog("TencentAsr config error: missing AppId")
            notifyError("缺少腾讯云 AppId")
            return false
        }
        var options = options
        if options.hotwords.isEmpty {
            options.hotwords = config.asrHotwords
        }
        sessionOptions = options
        queue.async { [weak self] in
            self?.beginSession()
        }
        return true
    }

    func sendOggOpusChunk(_ data: Data, isLast: Bool) {
        queue.async { [weak self] in
            self?.sendAudio(data, isLast: isLast)
        }
    }

    func finish() {
        queue.async { [weak self] in
            self?.finishSessionIfNeeded()
        }
    }

    func cancel() {
        queue.async { [weak self] in
            self?.cancelSession()
        }
    }

    // ============================================================
    // 会话生命周期（全部在 queue 上执行）
    // ============================================================

    private func beginSession() {
        guard sessionState == .idle else {
            notifyError("ASR session already active")
            return
        }

        currentVoiceID = Self.generateVoiceID()
        queuedAudioChunks.removeAll(keepingCapacity: true)
        latestTranscript = ""
        accumulatedFinalText = ""
        emittedDefiniteSegmentKeys.removeAll(keepingCapacity: true)
        finalEmitted = false
        cancelled = false
        sessionState = .starting

        enginePlan = TencentAsrEngine.effectivePlan(configured: config.tencentEngineModelType)
        engineIndex = 0
        sentAudioSeconds = 0
        timeOffsetMilliseconds = 0
        pcmSlicer = TencentPcmSlicer()
        decodeFailureLogged = false
        rolloverPending = false
        gatedSentenceCount = 0
        energyGate.reset()
        if enginePlan.contains(where: TencentAsrEngine.requiresPcm) {
            prepareOpusDecoder()
        }

        // 热词自动同步：配置未指定 hotword_id 且配置了热词时，创建/更新热词表并引用。
        // 同步 HTTP 在本后台队列上阻塞执行（对齐 Windows 在连接前同步完成的语义），
        // 期间到达的音频块按 starting 状态缓冲，连接成功后统一补发。
        if config.tencentHotwordID.isEmpty && cachedVocabID.isEmpty && !sessionOptions.hotwords.isEmpty {
            let syncedID = TencentASRVocabClient(config: config).syncHotwords(sessionOptions.hotwords)
            if !syncedID.isEmpty {
                cachedVocabID = syncedID
                // 词表同步成败必须可见：失败时热词（用户词 + 标点名）整批失效，
                // 此前成功/失败都无日志、静默失聒没法排障（2026-12-18 乘号漂移排查）。
                NSLog("Tencent vocab synced id=%@ words=%d", syncedID, sessionOptions.hotwords.count)
            } else {
                NSLog("Tencent vocab sync FAILED; hotwords inactive this run words=%d",
                      sessionOptions.hotwords.count)
            }
        }

        connectWebSocket()
    }

    /// Hy-ASR 上行要用的 Opus 解码器；建不出来就当 Hy-ASR 不可用，从计划里摘掉。
    private func prepareOpusDecoder() {
        if opusDecoder == nil {
            do {
                opusDecoder = try AudioOpusDecoder()
            } catch {
                NSLog("TencentAsr opus decoder unavailable: \(error)")
            }
        } else {
            opusDecoder?.reset()
        }
        guard opusDecoder == nil, let index = enginePlan.firstIndex(where: TencentAsrEngine.requiresPcm) else {
            return
        }
        NSLog("TencentAsr engine \(enginePlan[index]) needs the Opus decoder; using \(TencentAsrEngine.fallback)")
        enginePlan.remove(at: index)
        if enginePlan.isEmpty {
            enginePlan.append(TencentAsrEngine.fallback)
        }
    }

    private func connectWebSocket() {
        // 热词表 ID：优先配置值，其次自动同步缓存
        var hotwordID = config.tencentHotwordID
        if hotwordID.isEmpty {
            hotwordID = cachedVocabID
        }
        let engine = activeEngine
        let url = Self.buildSignedURL(config: config, voiceID: currentVoiceID, engine: engine, hotwordID: hotwordID)
        guard let wsURL = URL(string: url) else {
            failSession("无效的腾讯云 ASR URL")
            return
        }

        NSLog("TencentAsr connecting voice_id=\(currentVoiceID) engine=\(engine) voice_format=\(TencentAsrEngine.voiceFormat(for: engine))")
        let task = URLSession.shared.webSocketTask(with: wsURL)
        webSocket = task
        task.resume()
        receiveLoop(for: task)

        if TencentAsrEngine.requiresPcm(engine) {
            // Hy-ASR：等服务端的握手确认帧（handleTextResponse 末尾分支）再发音频，
            // 确认之前被拒可以无损回退。确认迟迟不来（服务端行为变化/网络慢）则超时放行，
            // 退回「连上即发」。
            let work = DispatchWorkItem { [weak self] in self?.handleHandshakeTimeout() }
            handshakeTimer = work
            queue.asyncAfter(deadline: .now() + TencentAsrEngine.handshakeTimeoutSeconds, execute: work)
        } else {
            // 腾讯云实时 ASR 官方文档：握手成功后客户端直接上传音频数据，不等待服务端确认帧。
            // URLSession 会把握手完成前的 send 排队到连接建立后发出，因此直接转 streaming 补发缓冲。
            markConnectionReady()
        }
    }

    /// 当前连接可以发音频了：转 streaming 并补发缓冲。
    private func markConnectionReady() {
        cancelHandshakeTimer()
        guard sessionState == .starting else { return }
        sessionState = .streaming
        flushQueuedAudioChunks()
    }

    private func handleHandshakeTimeout() {
        handshakeTimer = nil
        guard sessionState == .starting, webSocket != nil, !cancelled else { return }
        NSLog("TencentAsr handshake ack timeout voice_id=\(currentVoiceID); sending audio anyway")
        markConnectionReady()
    }

    /// Hy-ASR 在握手确认帧之前失败的回退：音频一个字节都还没发出去，换下一个引擎重来
    ///（音频仍在 queuedAudioChunks 里）。返回 false 表示不符合条件，调用方按普通失败处理。
    private func fallbackBeforeHandshakeConfirmed(reason: String, serverRejection: Bool) -> Bool {
        guard !cancelled, sessionState == .starting, usesPcmUplink,
              engineIndex + 1 < enginePlan.count else {
            return false
        }
        let failedEngine = activeEngine
        engineIndex += 1
        cancelHandshakeTimer()
        webSocket?.cancel(with: .goingAway, reason: nil)
        webSocket = nil
        pcmSlicer = TencentPcmSlicer()
        sentAudioSeconds = 0
        if serverRejection {
            TencentAsrEngine.suppressHy()
            NSLog("TencentAsr engine \(failedEngine) rejected before handshake ack (\(reason)); falling back to \(activeEngine), \(failedEngine) suppressed for \(Int(TencentAsrEngine.hySuppressCooldown / 60)) minutes")
            notifyEngineUnavailable(reason: reason)
        } else {
            NSLog("TencentAsr engine \(failedEngine) connection failed before handshake ack (\(reason)); falling back to \(activeEngine) for this session")
        }
        currentVoiceID = Self.generateVoiceID()
        connectWebSocket()
        return true
    }

    /// 引擎被服务端拒绝且已回退：这次识别仍能出字，但用户得知道实际用的不是默认引擎。
    /// 复用 onUpgradeURL（引导去控制台）；冷却期内不会再试 Hy-ASR，所以至多 10 分钟提示一次。
    private func notifyEngineUnavailable(reason: String) {
        guard let url = URL(string: "https://console.cloud.tencent.com/asr") else { return }
        let message = "腾讯 Hy-ASR 引擎不可用（\(reason)），已自动改用 \(TencentAsrEngine.fallback)，"
            + "\(Int(TencentAsrEngine.hySuppressCooldown / 60)) 分钟内不再尝试。"
            + "请到控制台确认已开通大模型实时识别，或在设置的「腾讯引擎模型」里改回 \(TencentAsrEngine.fallback)。"
        DispatchQueue.main.async { [weak self] in
            self?.onUpgradeURL?(url, message)
        }
    }

    private func cancelSession() {
        if sessionState == .starting || sessionState == .streaming || sessionState == .finishing {
            sendTextFrame(Self.makeEndMessage())
        }
        cancelled = true
        resetSession()
        webSocket?.cancel(with: .goingAway, reason: nil)
        webSocket = nil
    }

    private func failSession(_ message: String) {
        // 滚动会话之后新连接才失败：前一段的文本是好的，交付已有的而不是整段报错。
        if !cancelled, !finalEmitted, timeOffsetMilliseconds > 0, !accumulatedFinalText.isEmpty {
            NSLog("TencentAsr connection after rollover failed (\(message)); emitting accumulated text")
            emitFinalText()
            return
        }
        let wasCancelled = cancelled
        let hadActiveSession = sessionState != .idle
        cancelled = true
        resetSession()
        webSocket?.cancel(with: .goingAway, reason: nil)
        webSocket = nil
        if !wasCancelled && hadActiveSession {
            notifyError(message)
        }
    }

    private func resetSession() {
        cancelHandshakeTimer()
        cancelRetireTimer()
        retiringSocket?.task.cancel(with: .goingAway, reason: nil)
        retiringSocket = nil
        queuedAudioChunks.removeAll(keepingCapacity: true)
        currentVoiceID = ""
        latestTranscript = ""
        accumulatedFinalText = ""
        emittedDefiniteSegmentKeys.removeAll(keepingCapacity: true)
        sessionState = .idle
    }

    // ============================================================
    // 音频发送（queue 上）
    // ============================================================

    private func sendAudio(_ data: Data, isLast: Bool) {
        switch sessionState {
        case .starting:
            queuedAudioChunks.append(QueuedAudioChunk(data: data, isLast: isLast))
            return
        case .idle, .finishing:
            return
        case .streaming:
            break
        }

        transmitChunk(QueuedAudioChunk(data: data, isLast: isLast))
    }

    /// 把缓冲的音频按当前引擎补发出去。滚动会话会把状态打回 starting，循环随之停下，
    /// 剩下的块（连同触发滚动的那一块）留给新连接。
    private func flushQueuedAudioChunks() {
        while sessionState == .streaming, !queuedAudioChunks.isEmpty {
            transmitChunk(queuedAudioChunks.removeFirst())
        }
    }

    /// 按当前引擎发送一个音频块（queue 上，状态须为 streaming）。
    private func transmitChunk(_ chunk: QueuedAudioChunk) {
        if usesPcmUplink {
            if !rolloverPending,
               TencentAsrEngine.shouldRollOver(sentAudioSeconds: sentAudioSeconds, engine: activeEngine) {
                // 到滚动线了：接着在旧连接上发，等句间停顿（下面的 quiet）或下一个稳态句结果
                //（见 slice_type=2 分支）再滚动，句子不被拦腰截断。
                rolloverPending = true
                NSLog("TencentAsr \(activeEngine) connection audio reached \(Int(sentAudioSeconds))s; rolling over at the next pause (forced at \(Int(TencentAsrEngine.hyForcedRolloverSeconds))s)")
            }
            // 滚动切分点：到了硬线，或已到软线且末尾是句间停顿（400ms）。这一块属于新连接——
            // 退回缓冲队首，旧连接手上的音频恰好是整句。最后一块（isLast）不滚：它自己就带着 end，
            // 没必要再开一条连接。
            if rolloverPending, !chunk.isLast {
                let reason: String
                if TencentAsrEngine.mustRollOver(sentAudioSeconds: sentAudioSeconds, engine: activeEngine) {
                    reason = "forced (no pause found since the soft line)"
                } else if energyGate.trailingQuietMilliseconds >= TencentAsrEngine.rolloverQuietMilliseconds {
                    reason = "at a local pause"
                } else {
                    reason = ""
                }
                if !reason.isEmpty {
                    queuedAudioChunks.insert(chunk, at: 0)
                    rollOverSession(reason: reason)
                    return
                }
            }
        }
        if usesPcmUplink {
            for packet in Self.extractTencentOpusPackets(chunk.data) {
                sendDecodedPcm(packet)
            }
        } else {
            let frame = Self.extractTencentOpusFrame(chunk.data)
            if !frame.isEmpty {
                sendBinaryFrame(frame)
            }
        }
        if chunk.isLast {
            finishSessionIfNeeded()
        }
    }

    /// Hy-ASR 上行：Opus 帧解码成 16k PCM，喂门控，按 40ms 一片发裸 PCM。
    private func sendDecodedPcm(_ frame: Data) {
        guard let samples = opusDecoder?.decode(frame) else {
            if !decodeFailureLogged {
                decodeFailureLogged = true
                NSLog("TencentAsr opus decode failed; dropping undecodable frames (engine=\(activeEngine))")
            }
            return
        }
        energyGate.feed(samples)
        sentAudioSeconds += Double(samples.count) / Double(SpeechEnergyGate.sampleRate)
        for slice in pcmSlicer.push(samples) {
            sendBinaryFrame(slice)
        }
    }

    /// Hy-ASR 单连接音频到时（270s）：旧连接发 end 等它收尾，期间音频回缓冲；
    /// 收尾完成（final=1 / 断开 / 超时）后开新连接把缓冲接着发，文本跨连接拼接。
    private func rollOverSession(reason: String) {
        // 已发 end（finishing）的连接不再滚：剩下的稳态句结果到了只累积文本。
        guard let old = webSocket, retiringSocket == nil, sessionState == .streaming else { return }
        // 切片器里不足 40ms 的零头属于旧连接：先补发过去（时长在解码时已计入）。
        if let tail = pcmSlicer.flush(), !tail.isEmpty {
            sendBinaryFrame(tail)
        }
        NSLog("TencentAsr \(activeEngine) connection audio reached \(Int(sentAudioSeconds))s (quiet=\(Int(energyGate.trailingQuietMilliseconds))ms); rolling over \(reason) voice_id=\(currentVoiceID)")
        retiringSocket = RetiringSocket(task: old, timeOffsetMilliseconds: timeOffsetMilliseconds)
        timeOffsetMilliseconds += Int(sentAudioSeconds * 1000)
        webSocket = nil
        sessionState = .starting
        rolloverPending = false
        pcmSlicer = TencentPcmSlicer()
        sentAudioSeconds = 0
        let work = DispatchWorkItem { [weak self] in self?.finishRetiringSession() }
        retireTimer = work
        queue.asyncAfter(deadline: .now() + TencentAsrEngine.rolloverRetireGraceSeconds, execute: work)
        old.send(.string(Self.makeEndMessage())) { [weak self] error in
            guard let failure = error?.localizedDescription else { return }
            self?.queue.async { [weak self] in
                guard let self, self.retiringSocket?.task === old else { return }
                NSLog("TencentAsr rollover: end frame not delivered (\(failure)); tail of the old connection may be lost")
                self.finishRetiringSession()
            }
        }
    }

    /// 旧连接收尾结束（final=1 / 断开 / end 没发出去 / 超时）：开新连接接着发缓冲的音频。
    private func finishRetiringSession() {
        guard let retiring = retiringSocket else { return }
        retiringSocket = nil
        cancelRetireTimer()
        retiring.task.cancel(with: .goingAway, reason: nil)
        guard !cancelled, sessionState == .starting else { return }
        currentVoiceID = Self.generateVoiceID()
        connectWebSocket()
    }

    private func cancelHandshakeTimer() {
        handshakeTimer?.cancel()
        handshakeTimer = nil
    }

    private func cancelRetireTimer() {
        retireTimer?.cancel()
        retireTimer = nil
    }

    private func finishSessionIfNeeded() {
        if sessionState == .starting {
            // 音频已到达但连接尚未就绪，将 end 标记加入缓冲
            if !queuedAudioChunks.contains(where: \.isLast) {
                queuedAudioChunks.append(QueuedAudioChunk(data: Data(), isLast: true))
            }
            return
        }
        guard sessionState == .streaming, !currentVoiceID.isEmpty else { return }
        sessionState = .finishing
        // Hy-ASR：切片器里不足 40ms 的零头先补发出去，再发 end。
        if usesPcmUplink, let tail = pcmSlicer.flush(), !tail.isEmpty {
            sendBinaryFrame(tail)
        }
        NSLog("TencentAsr sending end message voice_id=\(currentVoiceID)")
        sendTextFrame(Self.makeEndMessage())
    }

    // ============================================================
    // WebSocket 收发（queue 上）
    // ============================================================

    private func sendTextFrame(_ text: String) {
        send(.string(text))
    }

    private func sendBinaryFrame(_ data: Data) {
        send(.data(data))
    }

    private func send(_ message: URLSessionWebSocketTask.Message) {
        guard let task = webSocket else { return }
        task.send(message) { [weak self] error in
            guard let self, let error else { return }
            self.queue.async {
                guard self.webSocket === task else { return }
                self.handleTransportFailure("腾讯云 ASR 发送失败: \(error.localizedDescription)")
            }
        }
    }

    /// 单个连接的接收循环：当前连接与退役中的旧连接各转各的，直到该连接被替换或取消。
    private func receiveLoop(for task: URLSessionWebSocketTask) {
        task.receive { [weak self] result in
            guard let self else { return }
            self.queue.async {
                // 既不是当前连接也不在退役中：这条连接已被拆除，迟到的事件一律丢弃。
                let isCurrent = self.webSocket === task
                let isRetiring = self.retiringSocket?.task === task
                guard isCurrent || isRetiring else { return }
                switch result {
                case .success(let message):
                    if case .string(let text) = message {
                        if isCurrent {
                            self.handleTextResponse(text)
                        } else {
                            self.handleRetiringTextResponse(text)
                        }
                    }
                    // 忽略二进制帧（腾讯云不发送二进制帧）
                    if self.webSocket === task || self.retiringSocket?.task === task {
                        self.receiveLoop(for: task)
                    }
                case .failure(let error):
                    if isCurrent {
                        self.handleConnectionClosed(error)
                    } else {
                        self.finishRetiringSession()
                    }
                }
            }
        }
    }

    /// 连接关闭/接收失败兜底：正常流程服务端先发 final=1 再断开（emitFinalText 已触发
    /// onFinal）。若服务端异常只断开未发 final=1，且本会话已发 end（finishing）并有累积
    /// 文本，则补触发一次 onFinal，避免 button_up 后丢文本。主动取消（cancelled）不补。
    private func handleConnectionClosed(_ error: Error) {
        webSocket = nil
        cancelHandshakeTimer()
        if cancelled || sessionState == .idle {
            return
        }
        if !finalEmitted && sessionState == .finishing && !accumulatedFinalText.isEmpty {
            NSLog("TencentAsr connection closed without final=1, emitting accumulated text as fallback")
            emitFinalText()
            return
        }
        handleTransportFailure("腾讯云 ASR WebSocket 接收失败: \(error.localizedDescription)")
    }

    /// 传输层失败（收发出错/连接断开）。Hy-ASR 握手确认之前失败不算识别失败——音频还
    /// 没发出去，换通用引擎重来；其余情况按失败处理。
    private func handleTransportFailure(_ message: String) {
        if fallbackBeforeHandshakeConfirmed(reason: message, serverRejection: false) {
            return
        }
        failSession(message)
    }

    // ============================================================
    // 结果解析（queue 上）
    // ============================================================

    private func handleTextResponse(_ text: String) {
        guard let data = text.data(using: .utf8),
              let root = try? JSONSerialization.jsonObject(with: data) as? [String: Any] else {
            return
        }

        let code = root["code"] as? Int ?? -1
        if code != 0 {
            var message = root["message"] as? String ?? ""
            if message.isEmpty {
                message = "腾讯云 ASR 错误 (code=\(code))"
            }
            // Hy-ASR 在握手确认帧之前被拒：不算识别失败，换通用引擎重来（冷却期内不再试）。
            if fallbackBeforeHandshakeConfirmed(reason: "code=\(code) \(message)", serverRejection: true) {
                return
            }
            // 某些错误码可以恢复（如资源包耗尽），通过 onUpgradeURL 通知
            if code == 4004 || code == 4005, let url = URL(string: "https://console.cloud.tencent.com/asr") {
                let upgradeMessage = message
                DispatchQueue.main.async { [weak self] in
                    self?.onUpgradeURL?(url, upgradeMessage)
                }
            }
            failSession(message)
            return
        }

        // code==0 的任何消息（握手确认帧 / 识别结果）都说明握手成功。通用引擎连上即发，
        // 这里是空操作；Hy-ASR 到此才开始发音频。
        if sessionState == .starting, webSocket != nil {
            NSLog("TencentAsr handshake confirmed voice_id=\(currentVoiceID) engine=\(activeEngine)")
            markConnectionReady()
        }

        // 整段识别结束信号：顶层 final=1（无 result 字段），服务端随后断开连接。
        if (root["final"] as? Int ?? 0) == 1 {
            emitFinalText()
            return
        }

        if let result = root["result"] as? [String: Any] {
            let sliceType = result["slice_type"] as? Int ?? -1
            let voiceText = result["voice_text_str"] as? String

            if sliceType == 0 || sliceType == 1 {
                // 中间结果（非稳态）。Hy-ASR 且整段还没听到人声时不下发：多半是幻听，
                // 真开口后服务端的后续中间结果自带全文，不会丢字。
                if gateOpen, let voiceText, !voiceText.isEmpty {
                    latestTranscript = voiceText
                    DispatchQueue.main.async { [weak self] in
                        self?.onPartial?(voiceText)
                    }
                }
                emitWordListSegments(from: root)
            } else if sliceType == 2 {
                // 单句稳态结果（VAD 切句）：仅累积该句文本，不触发 onFinal、不重置会话，
                // 保持 streaming 以便继续接收后续句子与 button_up 的 end。
                // Hy-ASR 且整段还没听到人声：这句多半是幻听，不累积（之后开口了也不找回）。
                guard gateOpen else {
                    gatedSentenceCount += 1
                    return
                }
                let sentence = (voiceText?.isEmpty == false) ? voiceText! : latestTranscript
                accumulatedFinalText = Self.accumulateSentence(current: accumulatedFinalText, sentence: sentence)
                emitWordListSegments(from: root)
                latestTranscript = ""
                if rolloverPending, sessionState == .streaming {
                    rolloverPending = false
                    rollOverSession(reason: "at a server sentence boundary")
                }
            }
            return
        }
        // 无 result / final 的其余消息即握手确认帧，已在上面统一处理。
    }

    /// 退役连接（滚动会话中已发 end 的旧连接）的尾段消息：只收最后几句稳态文本与词段，
    /// 不下发中间结果；它的 final=1 只表示这条连接结束，不是整段结束。
    private func handleRetiringTextResponse(_ text: String) {
        guard let data = text.data(using: .utf8),
              let root = try? JSONSerialization.jsonObject(with: data) as? [String: Any] else {
            return
        }
        if (root["code"] as? Int ?? -1) != 0 || (root["final"] as? Int ?? 0) == 1 {
            finishRetiringSession()
            return
        }
        guard let result = root["result"] as? [String: Any] else { return }
        if (result["slice_type"] as? Int ?? -1) == 2,
           let sentence = result["voice_text_str"] as? String, !sentence.isEmpty {
            if gateOpen {
                accumulatedFinalText = Self.accumulateSentence(current: accumulatedFinalText, sentence: sentence)
            } else {
                gatedSentenceCount += 1
            }
        }
        emitWordListSegments(from: root, timeOffsetMilliseconds: retiringSocket?.timeOffsetMilliseconds ?? 0)
    }

    private func emitWordListSegments(from root: [String: Any], timeOffsetMilliseconds: Int? = nil) {
        // Hy-ASR 且整段还没听到人声：稳态词段同样不下发。
        guard gateOpen else { return }
        let segments = Self.extractWordListSegments(
            from: root,
            emittedKeys: &emittedDefiniteSegmentKeys,
            timeOffsetMilliseconds: timeOffsetMilliseconds ?? self.timeOffsetMilliseconds)
        guard !segments.isEmpty else { return }
        DispatchQueue.main.async { [weak self] in
            for segment in segments {
                self?.onSegment?(segment)
            }
        }
    }

    /// 整段识别结束（收到 final=1 或连接关闭兜底）时输出累积全文并重置会话。
    /// 受 finalEmitted 守卫保护，本会话只触发一次 onFinal；cancelled 时不触发。
    /// Hy-ASR 且门控判「没人说话」：最终文本置空（压幻听），照常触发 onFinal 让会话收尾。
    private func emitFinalText() {
        guard !cancelled, !finalEmitted else { return }
        finalEmitted = true
        var text = accumulatedFinalText
        if text.isEmpty {
            text = latestTranscript  // 兜底：仅有中间结果未稳态
        }
        if usesPcmUplink, !energyGate.hasSpeech {
            if !text.isEmpty || gatedSentenceCount > 0 {
                NSLog("TencentAsr gate suppressed output: sentences=\(gatedSentenceCount) text_len=\(text.count) max_frame_dbfs=\(String(format: "%.1f", energyGate.maxFrameDbFS)) active_ms=\(Int(energyGate.activeMilliseconds))")
            }
            text = ""
        }
        resetSession()
        DispatchQueue.main.async { [weak self] in
            self?.onFinal?(text)
        }
    }

    private func notifyError(_ message: String) {
        DispatchQueue.main.async { [weak self] in
            self?.onError?(message)
        }
    }

    // ============================================================
    // 静态工具方法（internal 以便日后单测）
    // ============================================================

    /// URL 查询参数签名：HMAC-SHA1 → Base64 → URL Encode。
    /// 签名原文：asr.cloud.tencent.com/asr/v2/<appid>?<按 key 字典序排列的查询参数>（不含协议头）。
    /// engine 决定 engine_model_type 与 voice_format，两者必须成对（见 TencentAsrEngine）。
    static func buildSignedURL(config: AppConfig, voiceID: String, engine: String,
                               hotwordID: String? = nil) -> String {
        let timestamp = Int64(Date().timeIntervalSince1970)
        let expired = timestamp + 86400  // 24 小时后过期
        let nonce = UInt32.random(in: UInt32.min ... UInt32.max)

        var params: [(key: String, value: String)] = [
            ("secretid", config.activeTencentSecretID),
            ("timestamp", "\(timestamp)"),
            ("expired", "\(expired)"),
            ("nonce", "\(nonce)"),
            // 引擎名归一化（服务端拒收小写 hy-asr），与 voice_format 的判定同源。
            ("engine_model_type", TencentAsrEngine.normalize(engine)),
            ("voice_format", TencentAsrEngine.voiceFormat(for: engine)),  // Opus=10 / PCM=1
            ("needvad", "1"),
            ("voice_id", voiceID)
        ]
        let effectiveHotwordID = hotwordID ?? config.tencentHotwordID
        if !effectiveHotwordID.isEmpty {
            params.append(("hotword_id", effectiveHotwordID))
        }

        // 按 key 字典序排序
        params.sort { $0.key < $1.key }
        let query = params.map { "\($0.key)=\($0.value)" }.joined(separator: "&")

        let signString = "asr.cloud.tencent.com/asr/v2/\(config.activeTencentAppid)?\(query)"
        let hmacResult = hmacSHA1(key: config.activeTencentSecretKey, message: signString)
        let signature = urlEncode(base64Encode(hmacResult))

        return "wss://asr.cloud.tencent.com/asr/v2/\(config.activeTencentAppid)?\(query)&signature=\(signature)"
    }

    static func hmacSHA1(key: String, message: String) -> Data {
        Data(HMAC<Insecure.SHA1>.authenticationCode(
            for: Data(message.utf8),
            using: SymmetricKey(data: Data(key.utf8))
        ))
    }

    static func base64Encode(_ data: Data) -> String {
        data.base64EncodedString()
    }

    /// URL 编码：非保留字符（字母数字与 - _ . ~）原样，其余 %XX 大写。
    static func urlEncode(_ value: String) -> String {
        var output = ""
        output.reserveCapacity(value.utf8.count)
        for byte in value.utf8 {
            let isUnreserved = (byte >= UInt8(ascii: "0") && byte <= UInt8(ascii: "9"))
                || (byte >= UInt8(ascii: "a") && byte <= UInt8(ascii: "z"))
                || (byte >= UInt8(ascii: "A") && byte <= UInt8(ascii: "Z"))
                || byte == UInt8(ascii: "-") || byte == UInt8(ascii: "_")
                || byte == UInt8(ascii: ".") || byte == UInt8(ascii: "~")
            if isUnreserved {
                output.append(Character(UnicodeScalar(byte)))
            } else {
                output += String(format: "%%%02X", byte)
            }
        }
        return output
    }

    /// UUID v4 文本形式（小写带连字符，对齐 Windows GenerateVoiceId）。
    static func generateVoiceID() -> String {
        UUID().uuidString.lowercased()
    }

    /// 腾讯云实时 ASR 结束消息固定为 {"type":"end"}（小写，不带 voice_id）。
    static func makeEndMessage() -> String {
        #"{"type":"end"}"#
    }

    /// 将 Ogg Opus 页面中的单个 Opus 包转换为腾讯云实时 ASR 要求的封装格式：
    /// "opus"（4 字节）+ 帧数据长度（2 字节，小端）+ Opus 一帧压缩数据。
    /// 返回空 Data 表示该数据不是可发送的音频帧（如 OpusHead/OpusTags）。
    static func extractTencentOpusFrame(_ data: Data) -> Data {
        guard data.count >= 27,
              data[data.startIndex] == UInt8(ascii: "O"),
              data[data.startIndex + 1] == UInt8(ascii: "g"),
              data[data.startIndex + 2] == UInt8(ascii: "g"),
              data[data.startIndex + 3] == UInt8(ascii: "S") else {
            return Data()
        }
        let pageSegments = Int(data[data.startIndex + 26])
        let headerSize = 27 + pageSegments
        guard headerSize < data.count else { return Data() }
        let raw = data.subdata(in: (data.startIndex + headerSize)..<data.endIndex)
        // OpusHead/OpusTags 头包以 "Opus" 开头（4 字节），但不是音频帧
        if raw.count >= 4,
           raw[raw.startIndex] == UInt8(ascii: "O"),
           raw[raw.startIndex + 1] == UInt8(ascii: "p"),
           raw[raw.startIndex + 2] == UInt8(ascii: "u"),
           raw[raw.startIndex + 3] == UInt8(ascii: "s") {
            return Data()
        }
        // 当前 OggOpusMuxer 每页只放一个 Opus 包（packet <= 255），所以 raw 即为一帧。
        var frame = Data()
        frame.reserveCapacity(4 + 2 + raw.count)
        frame.append(contentsOf: [UInt8(ascii: "o"), UInt8(ascii: "p"), UInt8(ascii: "u"), UInt8(ascii: "s")])
        frame.append(UInt8(raw.count & 0xFF))
        frame.append(UInt8((raw.count >> 8) & 0xFF))
        frame.append(raw)
        return frame
    }

    /// 从一个 Ogg Opus 块里取出全部 Opus 音频包（Hy-ASR 的 PCM 上行用）：逐页、逐 lacing
    /// 段解析，一页多包也能拆开，OpusHead/OpusTags 不是音频包、跳过。
    /// 与 extractTencentOpusFrame 的差别：那个只认现网 muxer 的「一页一包」，且块首是头页
    /// 时整块丢弃（muxer 第一次 append 把头两页和第一个音频页拼在一起，于是第一个音频帧
    /// 不上行）——通用引擎的现网行为保持不变；这里把第一个音频帧也解出来。
    static func extractTencentOpusPackets(_ data: Data) -> [Data] {
        var packets: [Data] = []
        var pending = Data()
        var offset = data.startIndex
        while offset + 27 <= data.endIndex,
              data[offset] == UInt8(ascii: "O"), data[offset + 1] == UInt8(ascii: "g"),
              data[offset + 2] == UInt8(ascii: "g"), data[offset + 3] == UInt8(ascii: "S") {
            let pageSegments = Int(data[offset + 26])
            let tableStart = offset + 27
            guard tableStart + pageSegments <= data.endIndex else { break }
            var body = tableStart + pageSegments
            for index in 0..<pageSegments {
                let length = Int(data[tableStart + index])
                guard body + length <= data.endIndex else { return packets }
                pending.append(data[body..<(body + length)])
                body += length
                if length < 255 {   // 255 = 续段：packet 跨到下一段/下一页
                    appendAudioPacket(pending, to: &packets)
                    pending.removeAll(keepingCapacity: true)
                }
            }
            offset = body
        }
        return packets
    }

    /// 头包（"OpusHead"/"OpusTags"）不是音频；其余均为 Opus 音频包。
    private static func appendAudioPacket(_ packet: Data, to packets: inout [Data]) {
        guard packet.count >= 4,
              packet[packet.startIndex] == UInt8(ascii: "O"), packet[packet.startIndex + 1] == UInt8(ascii: "p"),
              packet[packet.startIndex + 2] == UInt8(ascii: "u"), packet[packet.startIndex + 3] == UInt8(ascii: "s") else {
            packets.append(packet)
            return
        }
    }

    /// 聚合 result.word_list 中所有稳态词（stable_flag == 1）为一个 definite 段；
    /// 已 emit 过的段（按 start:end:text 判重）不重复返回。
    /// timeOffsetMilliseconds：服务端的 start/end 是相对单个连接的毫秒数，滚动会话后
    /// 新连接从头计时，加上偏移保持整段时间轴单调、判重键不撞。
    static func extractWordListSegments(from root: [String: Any],
                                        emittedKeys: inout Set<String>,
                                        timeOffsetMilliseconds: Int = 0) -> [ASRSegment] {
        guard let result = root["result"] as? [String: Any],
              let wordList = result["word_list"] as? [[String: Any]] else {
            return []
        }

        var accumulatedText = ""
        var segmentStart: Int?
        var segmentEnd: Int?
        for wordObject in wordList {
            guard let word = wordObject["word"] as? String else { continue }
            let isStable = (wordObject["stable_flag"] as? Int ?? 0) == 1
            let start = (wordObject["start_time"] as? Int ?? 0) + timeOffsetMilliseconds
            let end = (wordObject["end_time"] as? Int ?? 0) + timeOffsetMilliseconds
            if isStable && !word.isEmpty {
                accumulatedText += word
                if segmentStart == nil { segmentStart = start }
                segmentEnd = end
            }
        }

        guard !accumulatedText.isEmpty else { return [] }
        let segment = ASRSegment(
            text: accumulatedText,
            definite: true,
            startTime: segmentStart,
            endTime: segmentEnd
        )
        let key = segmentKey(startMs: segment.startTime ?? -1, endMs: segment.endTime ?? -1, text: segment.text)
        guard !emittedKeys.contains(key) else { return [] }
        emittedKeys.insert(key)
        return [segment]
    }

    static func segmentKey(startMs: Int, endMs: Int, text: String) -> String {
        "\(startMs):\(endMs):\(text)"
    }

    /// 把单句稳态结果累积到已确定文本上。空 sentence 不改变累积。
    static func accumulateSentence(current: String, sentence: String) -> String {
        if sentence.isEmpty { return current }
        if current.isEmpty { return sentence }
        return current + sentence
    }
}

/// 按 asr_provider 创建对应 ASR 客户端（对齐 Windows win32_app.cc 的 make_asr 工厂）。
enum ASRClientFactory {
    static func makeClient(config: AppConfig) -> any ASRClient {
        // [local_asr] enabled（与 Windows 同语义）：设备语音会话整体走本地
        // 离线识别（SenseVoice / Cohere Transcribe），优先级高于 asr_provider——
        // 本地是显式隐私选择，模型/运行时未就位时 start 如实报错，不静默回云。
        // 键名与 Windows [local_asr] 同名。
        if config.localAsr.enabled {
            return LocalAsrClient(
                model: config.localAsr.model,
                modelsDir: config.localAsr.resolvedModelsDir(
                    configDirectory: AppConfig.configDirectory),
                partialIntervalMs: config.localAsr.partialIntervalMs)
        }
        switch config.asrProvider {
        case .tencent:
            return TencentASRClient(config: config)
        case .voiceStickCloud, .volcengine:
            return ASRWebSocketClient(config: config)
        }
    }
}
