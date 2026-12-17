import Foundation
import VoiceStickCore

// 腾讯实时 ASR 引擎能力表回归：默认引擎 Hy-ASR（大模型 2.0，2026-12-17 起），16k_zh 仍可选、
// 仍是回退引擎；旧配置里落盘的 16k_zh 经 config_version 迁移一次性换成新默认值。
// 关键不变量：引擎与上行格式成对决定（Hy-ASR 只收 PCM——配置直接改成 Hy-ASR 而仍发
// Opus = 空结果且无报错，2026-12-15 评估实测）；别名归一化；冷却期跳过 Hy-ASR；
// PCM 切片 40ms 一片、小端。Windows 侧同一组断言见 tests/core_tests_tencent.cc。

func runTencentAsrEngineTests() {
    // 0. 默认值 = Hy-ASR；回退引擎仍是 16k_zh。
    checkEqual(AppConfig.defaults.tencentEngineModelType, "Hy-ASR", "engine：默认引擎是 Hy-ASR")
    checkEqual(TencentAsrEngine.fallback, "16k_zh", "engine：回退引擎仍是 16k_zh")
    checkEqual(TencentAsrEngine.selectable.first?.id, "Hy-ASR", "engine：下拉首项是默认引擎")
    checkEqual(AppConfig.defaults.tencentEngineModelType, TencentAsrEngine.selectable.first?.id,
               "engine：默认值与下拉首项一致")

    // 1. 引擎名归一化：只收敛 Hy-ASR 的别名，其余原样透传。
    for raw in ["Hy-ASR", "hy-asr", "HY-ASR", " Hy-ASR\n", "Hy-ASR-3.0-preview", "hy-asr-3.0-preview"] {
        checkEqual(TencentAsrEngine.normalize(raw), "Hy-ASR", "engine：归一化 \(raw.debugDescription)")
    }
    checkEqual(TencentAsrEngine.normalize("16k_zh"), "16k_zh", "engine：通用引擎名不改")
    checkEqual(TencentAsrEngine.normalize("16k_zh_en"), "16k_zh_en", "engine：大模型 1.0 名不改")
    checkEqual(TencentAsrEngine.normalize(" 16k_zh "), "16k_zh", "engine：首尾空白裁掉")
    checkEqual(TencentAsrEngine.normalize(""), "", "engine：空串保持为空（走默认/服务端报错）")
    checkEqual(TencentAsrEngine.normalize("16K_ZH"), "16K_ZH", "engine：非 Hy 引擎大小写不改写")

    // 2. 能力：只有 Hy-ASR 只收 PCM，其余直传 Opus。
    for engine in ["Hy-ASR", "hy-asr", "Hy-ASR-3.0-preview"] {
        check(TencentAsrEngine.requiresPcm(engine), "engine：\(engine) 只收 PCM")
        checkEqual(TencentAsrEngine.voiceFormat(for: engine), "1", "engine：\(engine) voice_format=1")
    }
    for engine in ["16k_zh", "16k_zh_en", "", "16k_en"] {
        check(!TencentAsrEngine.requiresPcm(engine), "engine：\(engine.debugDescription) 不要求 PCM")
        checkEqual(TencentAsrEngine.voiceFormat(for: engine), "10", "engine：\(engine.debugDescription) voice_format=10")
    }

    // 3. 引擎计划：Hy-ASR 带回退；其余引擎不回退（现网行为不变）。
    checkEqual(TencentAsrEngine.plan(configured: "Hy-ASR"), ["Hy-ASR", "16k_zh"], "engine：Hy-ASR 计划带回退")
    checkEqual(TencentAsrEngine.plan(configured: "hy-asr"), ["Hy-ASR", "16k_zh"], "engine：别名同样带回退")
    checkEqual(TencentAsrEngine.plan(configured: "16k_zh"), ["16k_zh"], "engine：16k_zh 不回退")
    checkEqual(TencentAsrEngine.plan(configured: "16k_zh_en"), ["16k_zh_en"], "engine：16k_zh_en 不回退")
    checkEqual(TencentAsrEngine.plan(configured: ""), [""], "engine：空配置不擅自回退")

    // 4. 冷却期：被拒后 10 分钟内直接用回退引擎，到期自动恢复。
    let t0 = Date(timeIntervalSince1970: 1_700_000_000)
    TencentAsrEngine.clearHySuppression()
    check(!TencentAsrEngine.isHySuppressed(now: t0), "engine：初始无冷却")
    checkEqual(TencentAsrEngine.effectivePlan(configured: "Hy-ASR", now: t0), ["Hy-ASR", "16k_zh"],
               "engine：无冷却时计划不变")
    TencentAsrEngine.suppressHy(now: t0, cooldown: 60)
    check(TencentAsrEngine.isHySuppressed(now: t0), "engine：被拒后进入冷却")
    check(TencentAsrEngine.isHySuppressed(now: t0.addingTimeInterval(59.9)), "engine：冷却期内")
    check(!TencentAsrEngine.isHySuppressed(now: t0.addingTimeInterval(60)), "engine：冷却到期")
    checkEqual(TencentAsrEngine.effectivePlan(configured: "Hy-ASR", now: t0.addingTimeInterval(1)),
               ["16k_zh"], "engine：冷却期直接用回退引擎")
    checkEqual(TencentAsrEngine.effectivePlan(configured: "hy-asr", now: t0.addingTimeInterval(1)),
               ["16k_zh"], "engine：别名在冷却期同样跳过")
    checkEqual(TencentAsrEngine.effectivePlan(configured: "Hy-ASR", now: t0.addingTimeInterval(61)),
               ["Hy-ASR", "16k_zh"], "engine：冷却到期后恢复尝试 Hy-ASR")
    checkEqual(TencentAsrEngine.effectivePlan(configured: "16k_zh_en", now: t0.addingTimeInterval(1)),
               ["16k_zh_en"], "engine：冷却不影响其他引擎")
    TencentAsrEngine.clearHySuppression()
    check(!TencentAsrEngine.isHySuppressed(now: t0), "engine：clearHySuppression 清除冷却")

    // 5. 会话滚动：只有 Hy-ASR 有 5 分钟上限，提前 30 秒滚动。
    check(TencentAsrEngine.hyMaxSessionAudioSeconds > 0 && TencentAsrEngine.hyMaxSessionAudioSeconds < 300,
          "engine：滚动阈值落在 (0, 300) 内")
    check(!TencentAsrEngine.shouldRollOver(sentAudioSeconds: 10_000, engine: "16k_zh"),
          "engine：16k_zh 不滚动")
    check(!TencentAsrEngine.shouldRollOver(sentAudioSeconds: 10_000, engine: "16k_zh_en"),
          "engine：16k_zh_en 不滚动")
    check(!TencentAsrEngine.shouldRollOver(sentAudioSeconds: 269.99, engine: "Hy-ASR"),
          "engine：Hy-ASR 未到阈值不滚动")
    check(TencentAsrEngine.shouldRollOver(sentAudioSeconds: 270, engine: "Hy-ASR"), "engine：Hy-ASR 到阈值滚动")
    check(TencentAsrEngine.shouldRollOver(sentAudioSeconds: 271.5, engine: "Hy-ASR"), "engine：Hy-ASR 超阈值滚动")
    check(TencentAsrEngine.shouldRollOver(sentAudioSeconds: 270, engine: "hy-asr"), "engine：别名同样滚动")
    check(!TencentAsrEngine.shouldRollOver(sentAudioSeconds: 9.99, engine: "Hy-ASR", limit: 10),
          "engine：自定义阈值边界（未到）")
    check(TencentAsrEngine.shouldRollOver(sentAudioSeconds: 10, engine: "Hy-ASR", limit: 10),
          "engine：自定义阈值边界（到达）")

    // 5b. 强制滚动线：软线之后等句边界，硬线到了不等。硬线必须落在软线与 300s 上限之间。
    check(TencentAsrEngine.hyMaxSessionAudioSeconds < TencentAsrEngine.hyForcedRolloverSeconds,
          "engine：硬线在软线之后")
    check(TencentAsrEngine.hyForcedRolloverSeconds < 300, "engine：硬线在 300s 上限之前")
    check(!TencentAsrEngine.mustRollOver(sentAudioSeconds: 270, engine: "Hy-ASR"), "engine：刚到软线不强制")
    check(!TencentAsrEngine.mustRollOver(sentAudioSeconds: 289.99, engine: "Hy-ASR"), "engine：未到硬线不强制")
    check(TencentAsrEngine.mustRollOver(sentAudioSeconds: 290, engine: "Hy-ASR"), "engine：到硬线强制滚动")
    check(TencentAsrEngine.mustRollOver(sentAudioSeconds: 300, engine: "hy-asr"), "engine：别名同样强制")
    check(!TencentAsrEngine.mustRollOver(sentAudioSeconds: 9_999, engine: "16k_zh"), "engine：16k_zh 永不强制滚动")
    check(TencentAsrEngine.mustRollOver(sentAudioSeconds: 275, engine: "Hy-ASR", limit: 275), "engine：自定义硬线边界（到达）")

    // 6. 时序常量与下拉项自洽。
    check(TencentAsrEngine.handshakeTimeoutSeconds > 0, "engine：握手确认超时为正")
    check(TencentAsrEngine.rolloverRetireGraceSeconds > 0, "engine：滚动收尾宽限为正")
    checkEqual(TencentAsrEngine.pcmSliceBytes, 16000 * 2 * 40 / 1000, "engine：PCM 片长 = 40ms")
    checkEqual(TencentAsrEngine.hySuppressCooldown, 600, "engine：冷却 10 分钟")
    let ids = TencentAsrEngine.selectable.map(\.id)
    checkEqual(Set(ids).count, ids.count, "engine：下拉项无重复")
    check(ids.contains(TencentAsrEngine.hy), "engine：下拉含 Hy-ASR")
    check(ids.contains(TencentAsrEngine.fallback), "engine：下拉含回退引擎")
    for id in ids {
        checkEqual(TencentAsrEngine.normalize(id), id, "engine：下拉项 \(id) 已是规范名")
        check(["1", "10"].contains(TencentAsrEngine.voiceFormat(for: id)), "engine：下拉项 \(id) 有确定的上行格式")
    }
    checkEqual(Set(ids), Set(["16k_zh", "16k_zh_en", "Hy-ASR"]), "engine：下拉项集合")

    // 7. PCM 小端字节流。
    checkEqual(TencentAsrEngine.pcm16LittleEndianBytes([]), Data(), "pcm：空采样为空")
    checkEqual(
        TencentAsrEngine.pcm16LittleEndianBytes([0, -1, 32767, -32768, 258, -258]),
        Data([0x00, 0x00, 0xFF, 0xFF, 0xFF, 0x7F, 0x00, 0x80, 0x02, 0x01, 0xFE, 0xFE]),
        "pcm：小端补码向量"
    )

    // 8. PCM 切片器：40ms 一片，零头留给 flush。
    var slicer = TencentPcmSlicer()
    checkEqual(slicer.sliceBytes, 1280, "pcm：默认片长 1280 字节")
    let loud = [Int16](repeating: 16384, count: 320)   // 20ms
    checkEqual(slicer.push(loud).count, 0, "pcm：20ms 不出片")
    checkEqual(slicer.push(loud).map(\.count), [1280], "pcm：凑满 40ms 出一片")
    checkEqual(slicer.push([Int16](repeating: 8192, count: 640)).map(\.count), [1280], "pcm：一帧 40ms 出一片")
    let mixed = (0..<960).map { Int16(truncatingIfNeeded: $0 * 7 - 3000) }   // 60ms
    let slices = slicer.push(mixed)
    checkEqual(slices.map(\.count), [1280], "pcm：60ms 只出一片整片")
    let tail = slicer.flush()
    checkEqual(tail?.count, 640, "pcm：零头 20ms")
    var rejoined = Data()
    for slice in slices { rejoined.append(slice) }
    if let tail { rejoined.append(tail) }
    checkEqual(rejoined, TencentAsrEngine.pcm16LittleEndianBytes(mixed), "pcm：整片+零头拼回原字节流")
    checkNil(slicer.flush(), "pcm：零头只出一次")
    checkEqual(slicer.push(loud).count, 0, "pcm：flush 后继续累积")
    checkEqual(slicer.push([]).count, 0, "pcm：空采样不出片")

    let odd = TencentPcmSlicer(sliceBytes: 1279)
    checkEqual(odd.sliceBytes, 1278, "pcm：奇数片长收到偶数")
    var tiny = TencentPcmSlicer(sliceBytes: 0)
    checkEqual(tiny.sliceBytes, 2, "pcm：片长下限 2 字节")
    checkEqual(tiny.push([1, 2]).count, 2, "pcm：下限片长每采样一片")

    // 9. 配置加载时归一化：TOML 与 legacy（TOML 解析失败回退的逐行解析）两条路径。
    let toml = "asr_provider = \"tencent\"\ntencent_engine_model_type = \"%@\"\n"
    checkEqual(AppConfig.parse(text: String(format: toml, "hy-asr")).tencentEngineModelType, "Hy-ASR",
               "engine：TOML 配置里的 hy-asr 归一化")
    checkEqual(AppConfig.parse(text: String(format: toml, "Hy-ASR-3.0-preview")).tencentEngineModelType,
               "Hy-ASR", "engine：TOML 配置里的旧预览名归一化")
    checkEqual(AppConfig.parse(text: String(format: toml, " 16k_zh_en ")).tencentEngineModelType, "16k_zh_en",
               "engine：TOML 配置里的其他引擎只裁空白")
    checkEqual(AppConfig.parse(text: "").tencentEngineModelType, "Hy-ASR", "engine：未配置取默认 Hy-ASR")
    let legacy = "asr_provider = tencent\ntencent_engine_model_type = hy-asr\n"   // 无引号：TOML 解析失败
    checkEqual(AppConfig.parse(text: legacy).tencentEngineModelType, "Hy-ASR",
               "engine：legacy 逐行解析同样归一化")

    // 10. 旧配置迁移：config_version 引入前 app 保存时落盘的 16k_zh 是旧默认值，不是用户选择。
    checkEqual(TencentAsrEngine.configVersion, 1, "engine：配置迁移版本为 1")
    check(TencentAsrEngine.isLegacyDefault("16k_zh", fileConfigVersion: nil),
          "engine：无版本号的 16k_zh 是旧默认值")
    check(TencentAsrEngine.isLegacyDefault(" 16k_zh ", fileConfigVersion: nil), "engine：旧默认值判定先归一化")
    check(!TencentAsrEngine.isLegacyDefault("16k_zh", fileConfigVersion: 1), "engine：带版本号的 16k_zh 是用户选择")
    check(!TencentAsrEngine.isLegacyDefault("16k_zh", fileConfigVersion: 2), "engine：更高版本号不迁移")
    check(!TencentAsrEngine.isLegacyDefault("Hy-ASR", fileConfigVersion: nil), "engine：Hy-ASR 本身不迁移")
    check(!TencentAsrEngine.isLegacyDefault("", fileConfigVersion: nil), "engine：键缺失不迁移（本来就走默认）")
    check(!TencentAsrEngine.isLegacyDefault("16k_zh_en", fileConfigVersion: nil), "engine：其他引擎不迁移")

    // TOML 路径：迁移并告知可回写；legacy 逐行路径：只在内存里迁移（解析有损，不回写）。
    let legacyFile = "asr_provider = \"tencent\"\ntencent_engine_model_type = \"16k_zh\"\n"
    let migrated = AppConfig.parseWithMigration(text: legacyFile)
    checkEqual(migrated.config.tencentEngineModelType, "Hy-ASR", "engine：无版本号的老配置迁到新默认值")
    check(migrated.migratedDefaultEngine, "engine：TOML 解析成功的迁移要回写")
    let kept = AppConfig.parseWithMigration(text: "config_version = 1\n" + legacyFile)
    checkEqual(kept.config.tencentEngineModelType, "16k_zh", "engine：带版本号的 16k_zh 原样保留")
    check(!kept.migratedDefaultEngine, "engine：保留时不回写")
    // 带 BOM（部分编辑器存出的 UTF-8）：解析器会跳过它，版本号照常生效——显式 16k_zh 不被误迁。
    let bomKept = AppConfig.parseWithMigration(text: "\u{FEFF}config_version = 1\n" + legacyFile)
    checkEqual(bomKept.config.tencentEngineModelType, "16k_zh", "engine：带 BOM 的带版本号文件同样保留")
    check(!bomKept.migratedDefaultEngine, "engine：带 BOM 保留时不回写")
    let untouched = AppConfig.parseWithMigration(text: "asr_provider = \"tencent\"\n")
    checkEqual(untouched.config.tencentEngineModelType, "Hy-ASR", "engine：两个键都缺取默认值")
    check(!untouched.migratedDefaultEngine, "engine：取默认值不算迁移")
    let legacyLines = "asr_provider = tencent\ntencent_engine_model_type = 16k_zh\n"   // 无引号：TOML 解析失败
    let legacyMigrated = AppConfig.parseWithMigration(text: legacyLines)
    checkEqual(legacyMigrated.config.tencentEngineModelType, "Hy-ASR", "engine：legacy 逐行解析同样迁移")
    check(!legacyMigrated.migratedDefaultEngine, "engine：legacy 解析有损，不回写")
    let legacyKept = AppConfig.parseWithMigration(text: "config_version = 1\n" + legacyLines)
    checkEqual(legacyKept.config.tencentEngineModelType, "16k_zh", "engine：legacy 路径带版本号也保留")

    // 保存时写 config_version：写出的文件再读回来，显式的 16k_zh 不会被迁走。
    check(AppConfig.defaults.serializedText().hasPrefix("config_version = 1\n"),
          "engine：保存时首行写 config_version")
    var explicit = AppConfig.defaults
    explicit.tencentEngineModelType = "16k_zh"
    checkEqual(AppConfig.parse(text: explicit.serializedText()).tencentEngineModelType, "16k_zh",
               "engine：保存→加载后显式 16k_zh 保持")
}
