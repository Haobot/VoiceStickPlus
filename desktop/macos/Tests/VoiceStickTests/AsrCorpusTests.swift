import Foundation
import VoiceStickCore

// ASR corpus.context 直传载荷单测（用户数据飞轮 P1-6；与 Windows asr_protocol
// FitHotwordsToCorpusBudget 口径互补——本函数只做序列化，预算由调用方负责）。

func runAsrCorpusTests() {
    // 热词段。
    guard let hotwordsOnly = unwrap(
        ASRCorpus.contextJSON(hotwords: ["语气词", "  ", "AGENTS.md"], dialogContext: []),
        "corpus：热词段可序列化"
    ) else { return }
    var object = (try? JSONSerialization.jsonObject(with: Data(hotwordsOnly.utf8))) as? [String: Any]
    checkNotNil(object, "corpus：热词段 JSON 合法")
    checkEqual(
        object?["hotwords"] as? [[String: String]],
        [["word": "语气词"], ["word": "AGENTS.md"]],
        "corpus：热词段过滤空白项并保留词形"
    )
    check(object?["dialog_ctx"] == nil, "corpus：无对话上下文时不发 dialog_ctx")

    // dialog_ctx 段（旧→新语序原样保留）。
    guard let dialogOnly = unwrap(
        ASRCorpus.contextJSON(hotwords: [], dialogContext: ["上一句", "上上句"]),
        "corpus：对话段可序列化"
    ) else { return }
    object = (try? JSONSerialization.jsonObject(with: Data(dialogOnly.utf8))) as? [String: Any]
    checkEqual(
        object?["dialog_ctx"] as? [String],
        ["上一句", "上上句"],
        "corpus：对话段保序"
    )
    check(object?["hotwords"] == nil, "corpus：无热词时不发 hotwords 键")

    // 两段并存。
    guard let both = unwrap(
        ASRCorpus.contextJSON(hotwords: ["Claude"], dialogContext: ["上一句"]),
        "corpus：两段并存可序列化"
    ) else { return }
    object = (try? JSONSerialization.jsonObject(with: Data(both.utf8))) as? [String: Any]
    checkNotNil(object?["hotwords"], "corpus：并存含热词段")
    checkNotNil(object?["dialog_ctx"], "corpus：并存含对话段")

    // 全空（含纯空白）不带 corpus。
    checkNil(ASRCorpus.contextJSON(hotwords: [], dialogContext: []), "corpus：全空返回 nil")
    checkNil(
        ASRCorpus.contextJSON(hotwords: ["  "], dialogContext: ["\n"]),
        "corpus：纯空白返回 nil"
    )

    // ---- 预算裁剪（2026-12-18 补齐，与 Windows AsrProtocol::FitHotwordsToCorpusBudget 同口径）----
    checkEqual(ASRCorpus.estimateTokens("杜甫"), 2, "corpus 估算：两汉字 = 2 tokens")
    checkEqual(ASRCorpus.estimateTokens("Claude"), 2, "corpus 估算：6 ASCII = (6+2)/3 = 2")
    checkEqual(ASRCorpus.estimateTokens(""), 0, "corpus 估算：空词 = 0")
    checkEqual(ASRCorpus.estimateTokens("VoiceStick"), 4, "corpus 估算：10 ASCII = (10+2)/3")
    // 装不下先丢后面的（用户词在前恒保留——分层注入的预算纪律）。
    let many = (1...50).map { "词\($0)" }  // 每词 2 tokens，50 词 = 100 > 80
    let fitted = ASRCorpus.fitToCorpusBudget(many)
    check(fitted.count == 40, "corpus 裁剪：80 budget / 2 per word = 40 kept")
    checkEqual(fitted.first, "词1", "corpus 裁剪：保序，头部用户词保留")
    checkEqual(fitted.last, "词40", "corpus 裁剪：尾部截断")
    // 单词超上限（11 汉字 = 11 tokens > 10）跳过但继续装后续小词。
    let tooLong = String(repeating: "长", count: 11)
    let mixed = [tooLong, "短词"]
    checkEqual(ASRCorpus.fitToCorpusBudget(mixed).last, "短词", "corpus 裁剪：超单词上限跳过不中止")
    checkEqual(ASRCorpus.fitToCorpusBudget(mixed).count, 1, "corpus 裁剪：超限词不入表")
    check(ASRCorpus.fitToCorpusBudget([]).isEmpty, "corpus 裁剪：空表恒空")
}
