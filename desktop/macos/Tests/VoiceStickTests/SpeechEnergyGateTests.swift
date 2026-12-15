import Foundation
import VoiceStickCore

// 语音能量门控回归（Hy-ASR 防幻听）：阈值 -50 dBFS / 累计有声 ≥120ms，按 668 条真机录音标定
//（scripts/e2e_test/hy_asr_eval/results/2026-12-15/SUMMARY.md §4.3）。
// 期望电平先按定义手算（20·log10(rms/32768)；正弦 rms = 峰值/√2），不抄被测代码的输出。
// 正弦取 100Hz：每 20ms 帧恰好 2 个整周期，逐帧 RMS 与解析值一致。

private func gateConstant(_ value: Int16, frames: Int) -> [Int16] {
    [Int16](repeating: value, count: frames * SpeechEnergyGate.frameSamples)
}

private func gateSine(amplitude: Double, frames: Int) -> [Int16] {
    (0..<(frames * SpeechEnergyGate.frameSamples)).map { n in
        Int16((amplitude * sin(2 * Double.pi * 100 * Double(n) / 16000)).rounded())
    }
}

/// 确定性伪噪声（LCG），取值均匀分布在 ±peak：rms ≈ peak/√3。
private func gateNoise(peak: Int, frames: Int, seed: UInt64 = 7) -> [Int16] {
    var state = seed
    return (0..<(frames * SpeechEnergyGate.frameSamples)).map { _ in
        state = state &* 6364136223846793005 &+ 1442695040888963407
        return Int16(Int64(bitPattern: state >> 33) % Int64(2 * peak + 1) - Int64(peak))
    }
}

private func gateLevel(_ samples: [Int16]) -> Double {
    SpeechEnergyGate.rmsDbFS(samples[...])
}

private func near(_ actual: Double, _ expected: Double, tolerance: Double = 0.05) -> Bool {
    abs(actual - expected) <= tolerance
}

func runSpeechEnergyGateTests() {
    checkEqual(SpeechEnergyGate.sampleRate, 16000, "gate：16k")
    checkEqual(SpeechEnergyGate.frameSamples, 320, "gate：20ms = 320 采样")
    checkEqual(SpeechEnergyGate.Thresholds.standard,
               SpeechEnergyGate.Thresholds(thresholdDbFS: -50, minActiveMilliseconds: 120),
               "gate：标准阈值 -50 dBFS / 120ms")

    // 1. RMS 电平定义（手算值）。
    checkEqual(gateLevel([]), -100, "gate：空 = -100")
    checkEqual(gateLevel([0, 0, 0]), -100, "gate：数字静音 = -100")
    check(near(gateLevel(gateConstant(16384, frames: 1)), -6.0206, tolerance: 1e-3),
          "gate：常数 16384 = -6.02 dBFS")
    check(near(gateLevel(gateConstant(32767, frames: 1)), 0, tolerance: 1e-3), "gate：满幅 = 0 dBFS")
    let square = (0..<320).map { Int16($0 % 2 == 0 ? 16384 : -16384) }
    check(near(gateLevel(square), -6.0206, tolerance: 1e-3), "gate：±16384 方波 rms = 16384")
    check(near(gateLevel(gateSine(amplitude: 4634, frames: 1)), -20.0), "gate：峰值 4634 正弦 = -20 dBFS")
    check(near(gateLevel(gateSine(amplitude: 3278, frames: 1)), -23.006), "gate：峰值 3278 正弦 = -23 dBFS")
    check(near(gateLevel(gateConstant(103, frames: 1)), -50.054, tolerance: 0.01), "gate：常数 103 = -50.05 dBFS")
    check(near(gateLevel(gateConstant(104, frames: 1)), -49.967, tolerance: 0.01), "gate：常数 104 = -49.97 dBFS")
    check(near(gateLevel(gateConstant(184, frames: 1)), -45.014, tolerance: 0.01), "gate：常数 184 = -45.01 dBFS")
    check(near(gateLevel(gateNoise(peak: 714, frames: 50)), -38, tolerance: 0.5), "gate：峰值 714 伪噪声 ≈ -38 dBFS")

    // 2. 帧边界跨 feed 对齐：不足一帧的尾巴留到下次。
    let gate = SpeechEnergyGate()
    gate.feed(Array(gateConstant(16384, frames: 1).dropLast()))
    checkEqual(gate.totalFrameCount, 0, "gate：319 采样不成帧")
    checkEqual(gate.activeMilliseconds, 0, "gate：不成帧不计有声")
    checkEqual(gate.maxFrameDbFS, -100, "gate：无帧时峰值保持 -100")
    gate.feed([16384])
    checkEqual(gate.totalFrameCount, 1, "gate：补 1 个采样凑成一帧")
    checkEqual(gate.activeMilliseconds, 20, "gate：该帧有声 20ms")
    check(near(gate.maxFrameDbFS, -6.0206, tolerance: 1e-3), "gate：记录帧峰值")
    let split = SpeechEnergyGate()
    var twoFrames = gateConstant(16384, frames: 2)
    for piece in [100, 220, 319, 1] {
        split.feed(Array(twoFrames[0..<piece]))
        twoFrames.removeFirst(piece)
    }
    checkEqual(split.totalFrameCount, 2, "gate：任意切分喂入仍按 320 采样成帧")
    split.feed([])
    checkEqual(split.totalFrameCount, 2, "gate：空输入不改变状态")

    // 2b. 末尾连续静音时长（滚动会话的切分点判据）：有声帧归零，静音帧累加，reset 清零。
    checkEqual(SpeechEnergyGate().trailingQuietMilliseconds, 0, "gate：刚开始没有末尾静音")
    let trailing = SpeechEnergyGate()
    trailing.feed(gateSine(amplitude: 8241, frames: 10))   // 200ms 语音
    checkEqual(trailing.trailingQuietMilliseconds, 0, "gate：语音后面末尾静音为 0")
    trailing.feed(gateNoise(peak: 10, frames: 10))
    checkEqual(trailing.trailingQuietMilliseconds, 200, "gate：200ms 静音")
    checkEqual(trailing.activeMilliseconds, 200, "gate：末尾静音不影响有声时长")
    check(trailing.hasSpeech, "gate：先有语音后有静音仍判为有话")
    trailing.feed(gateNoise(peak: 10, frames: 10))
    checkEqual(trailing.trailingQuietMilliseconds, 400, "gate：静音继续累加到 400ms")
    trailing.feed(gateSine(amplitude: 8241, frames: 1))
    checkEqual(trailing.trailingQuietMilliseconds, 0, "gate：来一帧有声立即归零")
    trailing.feed(gateNoise(peak: 10, frames: 3))
    checkEqual(trailing.trailingQuietMilliseconds, 60, "gate：归零后重新累加")
    trailing.reset()
    checkEqual(trailing.trailingQuietMilliseconds, 0, "gate：reset 清末尾静音")
    let quietOnly = SpeechEnergyGate()
    quietOnly.feed(gateNoise(peak: 10, frames: 25))
    checkEqual(quietOnly.trailingQuietMilliseconds, 500, "gate：全程静音 = 全部计入末尾静音")
    check(!quietOnly.hasSpeech, "gate：全程静音不判为有话")

    // 3. 阈值边界：严格大于 -50 dBFS 才算有声帧。
    let below = SpeechEnergyGate()
    below.feed(gateConstant(103, frames: 6))
    check(!below.hasSpeech, "gate：-50.05 dBFS ×120ms 不算有声")
    checkEqual(below.activeMilliseconds, 0, "gate：低于门限有声时长为 0")
    let above = SpeechEnergyGate()
    above.feed(gateConstant(104, frames: 6))
    check(above.hasSpeech, "gate：-49.97 dBFS ×120ms 判为有话")

    // 4. 累计有声时长 ≥120ms（100ms 不够）。
    let short = SpeechEnergyGate()
    short.feed(gateConstant(16384, frames: 5))
    check(!short.hasSpeech, "gate：有声 100ms 不够")
    checkEqual(short.activeMilliseconds, 100, "gate：有声时长按时帧累计")
    short.feed(gateConstant(16384, frames: 1))
    check(short.hasSpeech, "gate：补到 120ms 判为有话")

    // 5. 有声帧不要求连续（累计口径）；零散单帧尖峰凑不够 120ms 仍被过滤。
    let scattered = SpeechEnergyGate()
    scattered.feed(gateConstant(16384, frames: 3))
    scattered.feed(gateConstant(0, frames: 3))
    scattered.feed(gateConstant(16384, frames: 3))
    check(scattered.hasSpeech, "gate：3+3 帧不连续有声 = 120ms 判为有话")
    checkEqual(scattered.activeMilliseconds, 120, "gate：静音帧不计入")
    checkEqual(scattered.totalFrameCount, 9, "gate：总帧数含静音帧")
    let spikes = SpeechEnergyGate()
    for _ in 0..<5 {
        spikes.feed(gateConstant(16384, frames: 1))
        spikes.feed(gateConstant(0, frames: 4))
    }
    check(!spikes.hasSpeech, "gate：5 个 20ms 尖峰（共 100ms）不算有话")

    // 6. 一旦判为有话保持到 reset（后半段静音不撤销）。
    let sticky = SpeechEnergyGate()
    sticky.feed(gateSine(amplitude: 4634, frames: 8))
    check(sticky.hasSpeech, "gate：160ms 语音判为有话")
    sticky.feed(gateConstant(0, frames: 50))
    check(sticky.hasSpeech, "gate：后续 1s 静音不撤销")
    checkEqual(sticky.activeMilliseconds, 160, "gate：有声时长不随静音增长")

    // 7. reset 清空计数与跨调用尾巴。
    sticky.feed([16384])
    sticky.reset()
    check(!sticky.hasSpeech, "gate：reset 后无话")
    checkEqual(sticky.activeMilliseconds, 0, "gate：reset 清有声时长")
    checkEqual(sticky.totalFrameCount, 0, "gate：reset 清总帧数")
    checkEqual(sticky.maxFrameDbFS, -100, "gate：reset 清峰值")
    sticky.feed(Array(gateConstant(16384, frames: 1).dropLast()))
    checkEqual(sticky.totalFrameCount, 0, "gate：reset 丢掉上次遗留的尾巴")
    sticky.feed([16384])
    checkEqual(sticky.totalFrameCount, 1, "gate：reset 后重新成帧")

    // 8. 标定结论回放（SUMMARY §4）：短句放行；静音与低噪声拦截；
    //    持续高于门限的噪声会放行——这是已知取舍（能量门控不是 VAD）。
    let shortWord = SpeechEnergyGate()
    shortWord.feed(gateSine(amplitude: 8241, frames: 21))   // 「对。」0.42s @ -15 dBFS
    check(shortWord.hasSpeech, "gate：0.42s 短句放行")
    checkEqual(shortWord.activeMilliseconds, 420, "gate：短句全程有声")
    let speechThenQuiet = SpeechEnergyGate()
    speechThenQuiet.feed(gateSine(amplitude: 4634, frames: 15))
    speechThenQuiet.feed(gateNoise(peak: 10, frames: 35))
    check(speechThenQuiet.hasSpeech, "gate：300ms 语音 + 700ms 低噪声放行")
    checkEqual(speechThenQuiet.activeMilliseconds, 300, "gate：只统计语音段")
    let quietNoise = SpeechEnergyGate()
    quietNoise.feed(gateNoise(peak: 10, frames: 50))
    check(!quietNoise.hasSpeech, "gate：1s ≈-75 dBFS 噪声拦截")
    checkEqual(quietNoise.activeMilliseconds, 0, "gate：低噪声无有声帧")
    let faintNoise = SpeechEnergyGate()
    faintNoise.feed(gateNoise(peak: 36, frames: 50))
    check(!faintNoise.hasSpeech, "gate：1s -64 dBFS 白噪声拦截")
    let silence = SpeechEnergyGate()
    silence.feed(gateConstant(0, frames: 50))
    check(!silence.hasSpeech, "gate：1s 数字静音拦截")
    checkEqual(silence.activeMilliseconds, 0, "gate：数字静音无有声帧")
    let steadyNoise = SpeechEnergyGate()
    steadyNoise.feed(gateNoise(peak: 714, frames: 50))
    check(steadyNoise.hasSpeech, "gate：-38 dBFS 持续噪声放行（已知取舍：不是 VAD）")

    // 9. 自定义阈值生效。
    let custom = SpeechEnergyGate(thresholds: .init(thresholdDbFS: -40, minActiveMilliseconds: 240))
    custom.feed(gateConstant(184, frames: 20))   // -45 dBFS × 400ms
    check(!custom.hasSpeech, "gate：自定义门限 -40 下 -45 dBFS 不算有声")
    custom.reset()
    custom.feed(gateSine(amplitude: 3278, frames: 11))   // -23 dBFS × 220ms
    check(!custom.hasSpeech, "gate：自定义最短有声 240ms 下 220ms 不够")
    custom.feed(gateSine(amplitude: 3278, frames: 1))
    check(custom.hasSpeech, "gate：补到 240ms 判为有话")
}
