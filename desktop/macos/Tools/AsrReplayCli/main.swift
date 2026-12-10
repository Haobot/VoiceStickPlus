import Foundation
import VoiceStickCore

// 诊断回放：把 DebugAudio 的会话 ogg 按 BLE 节奏喂给真实 LocalAsrClient，
// 打印每一步（引擎加载/回调/延迟）。用法：
//   swift run AsrReplayCli <ogg 路径> [models_dir] [model] [--pace]
//
// --pace：按 ~20ms 音频节奏分块喂（模拟 BLE 实时到达），才能观测节流等待
//（wait_ms）、流式时延（lag_ms）与解码间隔（gap_ms）；不带则一次性喂完只测计算耗时。
// 配合 VOICESTICK_LATENCY_TRACE=1 可产出 LT 埋点行，供 local_asr_latency_report.py 汇总。
let args = CommandLine.arguments
guard args.count >= 2 else {
    print("usage: AsrReplayCli <session.ogg> [models_dir] [model] [--pace]")
    exit(2)
}
// 位置参数（剔除 --flag），顺序：<ogg> [models_dir] [model]
let positional = Array(args.dropFirst().filter { !$0.hasPrefix("--") })
let paced = args.contains("--pace")
guard let oggPath = positional.first else {
    print("usage: AsrReplayCli <session.ogg> [models_dir] [model] [--pace]"); exit(2)
}
let oggURL = URL(fileURLWithPath: oggPath)
let model = positional.count >= 3 ? LocalAsrModel.fromConfig(positional[2]) : LocalAsrModel.default
let modelsDir = positional.count >= 2 ? positional[1]
    : AppConfig.configDirectory.appendingPathComponent(
        "models/" + model.installDirName).path

guard let ogg = try? Data(contentsOf: oggURL) else {
    print("无法读取 \(oggURL.path)"); exit(1)
}
print("paced: \(paced)（LT 埋点行需 VOICESTICK_LATENCY_TRACE=1）")
print("ogg: \(oggURL.lastPathComponent) \(ogg.count) bytes")
print("models_dir: \(modelsDir)  model: \(model.rawValue)")
if let err = LocalAsrClient.validateModelsDir(modelsDir, model: model) {
    print("模型校验失败: \(err)"); exit(1)
}
let dylibs = SherpaOfflineAsrEngine.librarySearchPaths()
print("dylib 搜索:", dylibs)
print("dylib 命中:", dylibs.first { FileManager.default.fileExists(atPath: $0) } ?? "无!")

// 先直接测 demuxer + 引擎（绕过 client 状态机）
var stream = OggOpusStream()
let parseOK = OggOpusDemuxer.parse(ogg, into: &stream)
print("demux: ok=\(parseOK) packets=\(stream.packets.count) rate=\(stream.sampleRate) ch=\(stream.channels)")
let dec = try! AudioOpusDecoder()
var pcm = [Int16]()
for p in stream.packets {
    if let f = dec.decode(p) { pcm.append(contentsOf: f) }
}
print("decoded pcm samples: \(pcm.count) (\(Double(pcm.count)/16000.0)s)")

// 直接推理：仅 sherpa 引擎路径。MLX 权重不经 sherpa——模型即引擎选择，选
// `cohere-transcribe-mlx` 时只走下方 client 路径（LocalAsrClient 内部路由到 MLX）。
if model != .cohereTranscribeMLX {
    guard let engine = try? SherpaOfflineAsrEngine(
        model: model, modelsDir: modelsDir) else {
        print("引擎创建失败！")
        exit(1)
    }
    let t0 = Date()
    let text = engine.decode(pcm)
    print(String(format: "直接推理(%.0fms): \"%@\"", -t0.timeIntervalSinceNow*1000, text))
}

// 再过完整 client 状态机（按页分块喂，模拟 BLE chunk 节奏）
let client = LocalAsrClient(model: model, modelsDir: modelsDir)
var partialCount = 0
var sawFinal = false
client.onPartial = { partialCount += 1; print("  onPartial[\(partialCount)]: \($0)") }
client.onFinal = { sawFinal = true; print("  onFinal: \($0)") }
client.onError = { print("  onError: \($0)") }
let t1 = Date()
let ok = client.start(options: ASRSessionOptions())
print(String(format: "client.start = %@ (%.0fms)", "\(ok)", -t1.timeIntervalSinceNow*1000))
if ok {
    // 分块喂：paced 时按 ~20ms 音频节奏（模拟 BLE 实时到达），否则均分 5 块一次喂完。
    let duration = Double(pcm.count) / 16000.0
    let chunks = paced ? max(1, Int(duration / 0.02)) : 5
    let chunkSize = max(1, ogg.count / chunks)
    var i = 0
    var nextTick = Date()
    while i < ogg.count {
        let end = min(i + chunkSize, ogg.count)
        client.sendOggOpusChunk(ogg.subdata(in: i..<end), isLast: end == ogg.count)
        i = end
        if paced, i < ogg.count {
            // 按绝对节拍补偿处理耗时，保证总跨度≈音频时长（否则时延被系统性放大）。
            nextTick = nextTick.addingTimeInterval(0.02)
            let delay = nextTick.timeIntervalSinceNow
            if delay > 0 { Thread.sleep(forTimeInterval: delay) } else { nextTick = Date() }
        }
    }
    // 等 final 回调最多 30s
    let deadline = Date().addingTimeInterval(30)
    while !sawFinal, Date() < deadline { Thread.sleep(forTimeInterval: 0.05) }
    print("done (partialCount=\(partialCount) sawFinal=\(sawFinal))")
}
