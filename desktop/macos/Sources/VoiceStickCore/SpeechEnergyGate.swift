import Foundation

/// 语音能量门控：抑制大模型 ASR 在静音/纯噪声上的幻听。与 Windows `speech_energy_gate.h`
/// 同口径。
///
/// 为什么需要（2026-12-15 评估，数据见
/// `scripts/e2e_test/hy_asr_eval/results/2026-12-15/SUMMARY.md` §4）：
/// Hy-ASR 对数字静音稳定出「那我呢？」，对真机 11 条无人声的按键录音 22 轮里 7 轮出单字
/// 语气词「嗯。」；桌面端把最终文本直接注入，所以切 Hy-ASR 必须有一道「这段音频到底有没有
/// 人说话」的客户端判据。只对 Hy-ASR 启用——现网通用引擎没有这个毛病，不改变既有行为。
///
/// 判据按 668 条真机录音（3125 s）标定（`scan_debug_energy.py`）：20ms 帧 RMS > -50 dBFS 记为
/// 有声帧，累计有声 ≥120ms 判为有话。静音的一簇 13 条录音帧峰值全在 -50 dBFS 以下，正常说话
/// 几乎都 ≥ -40 dBFS（八成以上 ≥ -20）；门限贴着静音簇上沿，离说话簇约 10 dB。标准门控下
/// 668 条里 16 条被判「没人说话」，现网引擎当时出过字的 17 条全部放行。已知取舍：帧峰值
/// 低于 -50 dBFS 的轻声人声（离麦克风很远）会被拦掉——宁可不出字，也不把幻听打进文档。
/// 120ms 累计要求过滤掉碰撞/按键咔哒这类单帧尖峰。注意这不是 VAD：持续高于门限的环境噪声
/// （风扇/空调量级）会放行。
public final class SpeechEnergyGate {
    public struct Thresholds: Equatable {
        public var thresholdDbFS: Double
        public var minActiveMilliseconds: Double

        public init(thresholdDbFS: Double = -50, minActiveMilliseconds: Double = 120) {
            self.thresholdDbFS = thresholdDbFS
            self.minActiveMilliseconds = minActiveMilliseconds
        }

        /// 标定值（见类型注释）。
        public static let standard = Thresholds()
    }

    public static let sampleRate = 16000
    public static let frameSamples = 320  // 20ms @ 16kHz
    public static let frameMilliseconds: Double = 20

    private let thresholds: Thresholds
    /// 不足一帧的尾巴，跨 feed 调用拼接。
    private var carry: [Int16] = []
    private var activeFrameCount = 0
    private var trailingQuietFrameCount = 0
    public private(set) var maxFrameDbFS = -100.0
    public private(set) var totalFrameCount = 0

    /// 流末尾连续低于门限的时长（毫秒）：句间停顿的本地判据，来一帧有声就归零。
    /// Hy-ASR 滚动会话用它挑切分点——比等服务端判出句尾快（服务端有 0.5~1s 延迟，那时
    /// 下一句的音频已经发出去了）。
    public var trailingQuietMilliseconds: Double {
        Double(trailingQuietFrameCount) * Self.frameMilliseconds
    }

    public init(thresholds: Thresholds = .standard) {
        self.thresholds = thresholds
    }

    /// 本会话是否判定为「有人说话」。一旦成立保持到 reset（后半段静音不会撤销）。
    public var hasSpeech: Bool {
        activeMilliseconds >= thresholds.minActiveMilliseconds
    }

    public var activeMilliseconds: Double {
        Double(activeFrameCount) * Self.frameMilliseconds
    }

    /// 喂入 16k 单声道 PCM（任意长度，帧边界跨调用对齐）。
    public func feed(_ samples: [Int16]) {
        guard !samples.isEmpty else { return }
        var buffer = carry
        buffer.append(contentsOf: samples)
        let frameCount = buffer.count / Self.frameSamples
        guard frameCount > 0 else {
            carry = buffer
            return
        }
        carry = Array(buffer[(frameCount * Self.frameSamples)...])
        for frameIndex in 0..<frameCount {
            let start = frameIndex * Self.frameSamples
            let level = Self.rmsDbFS(buffer[start..<(start + Self.frameSamples)])
            totalFrameCount += 1
            maxFrameDbFS = max(maxFrameDbFS, level)
            if level > thresholds.thresholdDbFS {
                activeFrameCount += 1
                trailingQuietFrameCount = 0
            } else {
                trailingQuietFrameCount += 1
            }
        }
    }

    /// 新会话开始时调用。
    public func reset() {
        carry.removeAll(keepingCapacity: true)
        activeFrameCount = 0
        trailingQuietFrameCount = 0
        maxFrameDbFS = -100
        totalFrameCount = 0
    }

    /// 一段采样的 RMS 电平（dBFS，满幅方波=0）；全零返回 -100。
    public static func rmsDbFS(_ samples: ArraySlice<Int16>) -> Double {
        guard !samples.isEmpty else { return -100 }
        var sum: Int64 = 0
        for sample in samples {
            let value = Int64(sample)
            sum += value * value
        }
        let rms = (Double(sum) / Double(samples.count)).squareRoot()
        guard rms > 0 else { return -100 }
        return 20 * log10(rms / 32768.0)
    }
}
