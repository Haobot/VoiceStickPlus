import Foundation

/// 腾讯实时 ASR 的引擎能力表与选择逻辑（纯逻辑，macOS/Windows 同口径：
/// Windows 见 `tencent_asr_engine.h`）。
///
/// 背景（2026-12-15 评估，数据见 `scripts/e2e_test/hy_asr_eval/`）：
/// - 旧默认 `16k_zh` 是通用引擎；腾讯最新实时引擎是 `Hy-ASR`（控制台标「大模型 2.0」，
///   即 Hy ASR 3.0 的流式接口），识别率显著更好，但**只收 16k 单声道 PCM**。
///   2026-12-17 用户自测确认后把默认引擎改为 `Hy-ASR`（旧配置迁移见 `isLegacyDefault`）。
/// - 把配置直接改成 `Hy-ASR` 而不改代码 = 空结果且无报错（服务端收 Opus 不报错也不出字），
///   所以引擎与上行格式必须由这里成对决定，不能各改各的。
/// - Hy-ASR 单会话音频 ≤5 分钟，长按/字幕没有上限，客户端必须滚动会话。
/// - 握手：连接建立后服务端立刻回确认帧；引擎不可用时回错误 JSON 并断开（实测
///   `4001 参数不合法(Not support [engine_model_type: …])`、`4002 签名错误`）。
///   客户端在确认帧之前被拒可以无损回退——音频一个字节都还没发出去。
public enum TencentAsrEngine {
    /// 大模型 2.0 实时引擎的规范名。
    public static let hy = "Hy-ASR"
    /// Hy-ASR 不可用（握手被拒）时的回退引擎：通用引擎收 Opus，现网同款链路；
    /// 也是 2026-12-17 之前的默认引擎（旧配置迁移见 `isLegacyDefault`）。
    public static let fallback = "16k_zh"

    /// 配置文件的迁移版本（`config_version` 键：app 保存配置时写入，用户不用管）。
    /// 1 = 默认引擎从 `16k_zh` 改为 `Hy-ASR` 的那一版；没有这个键的文件都由更早的版本写出。
    public static let configVersion = 1

    /// Opus 直传（voice_format=10）与裸 PCM（voice_format=1，16k/单声道/16bit 小端）。
    public static let opusVoiceFormat = "10"
    public static let pcmVoiceFormat = "1"

    /// Hy-ASR 单会话音频上限是 300 秒。音频发到 `hyMaxSessionAudioSeconds` 后挑一个句间
    /// 停顿再滚动，句子不被拦腰截断；一直等不到停顿（连续不停口）就到
    /// `hyForcedRolloverSeconds` 强制滚动，给「发 end → 收 final → 重连」留余量
    ///（实测 Hy-ASR 尾延迟最长 600ms）。
    public static let hyMaxSessionAudioSeconds: Double = 270
    public static let hyForcedRolloverSeconds: Double = 290
    /// 滚动切分点的本地判据：末尾连续低于门控门限的音频达到这么长就算句间停顿
    ///（`SpeechEnergyGate.trailingQuietMilliseconds`）。取 400ms 是为了跳过句内的换气/逗号
    /// 停顿；环境噪声高于门限（-50 dBFS）时判不出停顿，退回「服务端稳态句结果到达」或强制滚动。
    public static let rolloverQuietMilliseconds: Double = 400
    /// 等握手确认帧的时限：超时就不再等，按「连上即发」放行（服务端行为变化时不至于卡死）。
    public static let handshakeTimeoutSeconds: Double = 3
    /// 滚动会话时等旧连接收尾（已发 end，等 final=1）的时限；超时丢掉旧连接最后一句未稳态的尾巴。
    public static let rolloverRetireGraceSeconds: Double = 1.5
    /// Hy-ASR 上行每片 PCM 的字节数：40ms @16kHz/16bit 单声道（官方建议 40ms 或 200ms 一片）。
    public static let pcmSliceBytes = 1280
    /// Hy-ASR 被服务端明确拒绝后，多久之内不再尝试（期间直接用回退引擎）。
    /// 用户在控制台开通/续费后最迟这段时间恢复；调大 = 少一次失败握手，调小 = 恢复更快。
    public static let hySuppressCooldown: TimeInterval = 600

    /// 旧配置迁移：`config_version` 引入之前，app 每次保存配置都会把当时的默认引擎
    /// `16k_zh` 原样写回文件——那是「没选过」，不是用户的选择。所以没有版本号的老文件里
    /// 写着 `16k_zh` 时换用新默认值（加载后回写 `config_version`）；带版本号的文件里
    /// `16k_zh` 一律视为用户明确选择，原样保留。更高版本号（更新的 app 写的）同样不迁移。
    public static func isLegacyDefault(_ configured: String, fileConfigVersion: Int?) -> Bool {
        (fileConfigVersion ?? 0) < configVersion && normalize(configured) == fallback
    }

    /// 设置界面可选的引擎（顺序即下拉顺序；默认项恒为第一位，与 `AppConfig` 默认值一致）。
    public static let selectable: [(id: String, label: String)] = [
        ("Hy-ASR", "Hy-ASR（默认，大模型 2.0：识别最准，上行 PCM，流量约 8 倍）"),
        ("16k_zh", "16k_zh（通用引擎，上行 Opus）"),
        ("16k_zh_en", "16k_zh_en（大模型 1.0：普通话+粤语+英语+方言）")
    ]

    // MARK: - 回退冷却（进程级；客户端在各自串行队列上读写，这里再用锁兜底）

    private static let suppressLock = NSLock()
    private static var suppressedUntil: Date?

    /// Hy-ASR 当前是否处于「被拒后的冷却期」。
    public static func isHySuppressed(now: Date = Date()) -> Bool {
        suppressLock.lock()
        defer { suppressLock.unlock() }
        guard let until = suppressedUntil else { return false }
        return now < until
    }

    /// 记一次「Hy-ASR 被服务端拒绝」，进入冷却期。
    public static func suppressHy(now: Date = Date(), cooldown: TimeInterval = hySuppressCooldown) {
        suppressLock.lock()
        defer { suppressLock.unlock() }
        suppressedUntil = now.addingTimeInterval(cooldown)
    }

    /// 清除冷却（单测与设置变更后重试用）。
    public static func clearHySuppression() {
        suppressLock.lock()
        defer { suppressLock.unlock() }
        suppressedUntil = nil
    }

    // MARK: - 引擎名与能力

    /// 归一化用户配置的引擎名：只把 Hy-ASR 的别名（大小写变体、旧预览名
    /// `Hy-ASR-3.0-preview`）收敛到规范名——服务端对小写 `hy-asr` 直接拒绝，而旧预览名
    /// 当前仍被接受但随时可能下线。其余引擎名原样透传（未知名字交给服务端报错）。
    public static func normalize(_ raw: String) -> String {
        let trimmed = raw.trimmingCharacters(in: .whitespacesAndNewlines)
        if trimmed.caseInsensitiveCompare(hy) == .orderedSame
            || trimmed.caseInsensitiveCompare("Hy-ASR-3.0-preview") == .orderedSame {
            return hy
        }
        return trimmed
    }

    /// 该引擎是否只收 PCM（Hy-ASR）。
    public static func requiresPcm(_ engine: String) -> Bool {
        normalize(engine) == hy
    }

    /// 该引擎对应的 `voice_format` 查询参数。
    public static func voiceFormat(for engine: String) -> String {
        requiresPcm(engine) ? pcmVoiceFormat : opusVoiceFormat
    }

    /// 一次识别会话要依次尝试的引擎：Hy-ASR 握手失败时回退通用引擎；其余引擎不回退
    /// （保持现网行为不变）。纯函数，不考虑冷却期（见 `effectivePlan(configured:now:)`）。
    public static func plan(configured: String) -> [String] {
        let engine = normalize(configured)
        if engine == hy {
            return [hy, fallback]
        }
        return [engine]
    }

    /// 实际使用的引擎计划：Hy-ASR 处于冷却期时直接跳过它。
    public static func effectivePlan(configured: String, now: Date = Date()) -> [String] {
        let engines = plan(configured: configured)
        guard engines.first == hy, isHySuppressed(now: now) else { return engines }
        return [fallback]
    }

    /// 已发送音频时长是否到了滚动线（只有有时长上限的引擎才需要）：到了就等句边界滚动。
    public static func shouldRollOver(sentAudioSeconds: Double, engine: String,
                                      limit: Double = hyMaxSessionAudioSeconds) -> Bool {
        requiresPcm(engine) && sentAudioSeconds >= limit
    }

    /// 已发送音频时长是否必须立刻滚动（不再等句边界）。
    public static func mustRollOver(sentAudioSeconds: Double, engine: String,
                                    limit: Double = hyForcedRolloverSeconds) -> Bool {
        requiresPcm(engine) && sentAudioSeconds >= limit
    }

    // MARK: - PCM 上行

    /// 16bit 采样转小端字节流（腾讯云 voice_format=1 的载荷）。
    public static func pcm16LittleEndianBytes(_ samples: [Int16]) -> Data {
        var data = Data(capacity: samples.count * 2)
        for sample in samples {
            let value = UInt16(bitPattern: sample)
            data.append(UInt8(truncatingIfNeeded: value))
            data.append(UInt8(truncatingIfNeeded: value >> 8))
        }
        return data
    }
}

/// 把解码得到的 PCM 采样按固定字节数切片（Hy-ASR 每片 40ms，见
/// `TencentAsrEngine.pcmSliceBytes`）。设备每 40ms 出一帧 Opus，解码后恰好一片；
/// 片长不足时攒到下一帧，结尾的零头由 `flush()` 交给调用方在发 end 之前补发。
public struct TencentPcmSlicer {
    public let sliceBytes: Int
    private var pending = Data()

    public init(sliceBytes: Int = TencentAsrEngine.pcmSliceBytes) {
        // 采样是 2 字节，片长必须为偶数且至少放得下一个采样。
        self.sliceBytes = max(2, sliceBytes - sliceBytes % 2)
    }

    /// 喂入采样，返回已经凑满的整片（可能为空）。
    public mutating func push(_ samples: [Int16]) -> [Data] {
        guard !samples.isEmpty else { return [] }
        pending.append(TencentAsrEngine.pcm16LittleEndianBytes(samples))
        var slices: [Data] = []
        while pending.count >= sliceBytes {
            slices.append(Data(pending.prefix(sliceBytes)))
            pending.removeFirst(sliceBytes)
        }
        return slices
    }

    /// 结尾零头（不足一片）；没有零头返回 nil。调用后切片器回到初始状态。
    public mutating func flush() -> Data? {
        guard !pending.isEmpty else { return nil }
        defer { pending.removeAll(keepingCapacity: true) }
        return pending
    }
}
