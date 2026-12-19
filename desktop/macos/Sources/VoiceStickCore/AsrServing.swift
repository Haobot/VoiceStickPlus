import Foundation

// N1 切5 步4 闸1：ASR 出口四件套下沉——VoiceStickCoordinator 持有 any ASRClient，
// 协议与两个数据类型随迁 Core 后，类离 Core 仅剩：ASR 工厂注入（factory 构造 App 实现
// 故留 App）、LLMTranslationClient（仅 1 处调用→闭包化）、两个 AppKit 方法的私有链
//（statusController/recoverFromASRError 等与步4 public 化一并处理）、public 化与整迁。
// 具体客户端（ASRWebSocket/TencentASR）留 App 合规。

/// ASR 结果形态（原 ASRWebSocketClient.swift 顶部）。
public enum ASRResultType: String {
    case full
    case single
}

/// 会话参数（原 ASRWebSocketClient.swift；字段默认值即构造默认）。
public struct ASRSessionOptions {
    public var hotwords: [String] = []
    /// 最近精修文本对话上下文（用户数据飞轮 P1-6：火山 corpus.context.dialog_ctx，
    /// 让同音纠错在第一遍发生；调用方负责总量预算）。
    public var dialogContext: [String] = []
    public var resultType: ASRResultType = .full
    public var showUtterances: Bool = false

    public init(hotwords: [String] = [], dialogContext: [String] = [],
                resultType: ASRResultType = .full, showUtterances: Bool = false) {
        self.hotwords = hotwords
        self.dialogContext = dialogContext
        self.resultType = resultType
        self.showUtterances = showUtterances
    }
}

/// 火山 bigmodel corpus.context 直传载荷（纯函数，双端对拍口径）：
/// `{"hotwords":[{"word":..}],"dialog_ctx":[..]}`，两段皆空返回 nil（不带 corpus）。
/// 预算裁剪由调用方经 fitToCorpusBudget 负责（2026-12-18 起 macOS 补上——
/// 旧实现直传未裁剪，与 Windows AsrProtocol::FitHotwordsToCorpusBudget 不对齐；
/// 标点名垫底注入后预算纪律必须双端一致，否则标点名会挤爆用户热词预算）。
public enum ASRCorpus {
    /// 与 Windows AsrProtocol.h 同值：直传热词 80 tokens、单词上限 10 tokens。
    public static let tokenBudget = 80
    public static let maxWordTokens = 10

    /// 与 Windows AsrProtocol::EstimateHotwordTokens / hotword_select.py
    /// estimate_tokens 同口径：非 ASCII 码点数 + (ASCII 数 + 2) / 3。
    public static func estimateTokens(_ word: String) -> Int {
        let cjk = word.unicodeScalars.filter { $0.value >= 0x80 }.count
        let ascii = word.count - cjk
        return max(cjk + (ascii + 2) / 3, word.isEmpty ? 0 : 1)
    }

    /// 按给定顺序逐词装入预算（超单词上限或累计超预算的丢弃）——调用方保证
    /// 用户热词在前、标点名垫底，装不下时先丢标点。
    public static func fitToCorpusBudget(_ hotwords: [String]) -> [String] {
        var fitted: [String] = []
        var used = 0
        for word in hotwords {
            let tokens = estimateTokens(word)
            if tokens > maxWordTokens || used + tokens > tokenBudget { continue }
            fitted.append(word)
            used += tokens
        }
        return fitted
    }

    public static func contextJSON(hotwords: [String], dialogContext: [String]) -> String? {
        var context: [String: Any] = [:]
        let words = hotwords
            .map { $0.trimmingCharacters(in: .whitespacesAndNewlines) }
            .filter { !$0.isEmpty }
        if !words.isEmpty {
            context["hotwords"] = words.map { ["word": $0] }
        }
        let dialog = dialogContext
            .map { $0.trimmingCharacters(in: .whitespacesAndNewlines) }
            .filter { !$0.isEmpty }
        if !dialog.isEmpty {
            context["dialog_ctx"] = dialog
        }
        guard !context.isEmpty,
              let data = try? JSONSerialization.data(withJSONObject: context) else { return nil }
        return String(data: data, encoding: .utf8)
    }
}

/// 一段 ASR 确定/部分结果（原 ASRWebSocketClient.swift）。
public struct ASRSegment {
    public let text: String
    public let definite: Bool
    public let startTime: Int?
    public let endTime: Int?

    public init(text: String, definite: Bool, startTime: Int?, endTime: Int?) {
        self.text = text
        self.definite = definite
        self.startTime = startTime
        self.endTime = endTime
    }
}

/// ASR 客户端出口（原 ASRWebSocketClient.swift；实现类留 App）。
public protocol ASRClient: AnyObject {
    var onPartial: ((String) -> Void)? { get set }
    var onSegment: ((ASRSegment) -> Void)? { get set }
    var onFinal: ((String) -> Void)? { get set }
    var onError: ((String) -> Void)? { get set }
    var onUpgradeURL: ((URL, String) -> Void)? { get set }

    func start(options: ASRSessionOptions) -> Bool
    func sendOggOpusChunk(_ data: Data, isLast: Bool)
    func finish()
    func cancel()
}
