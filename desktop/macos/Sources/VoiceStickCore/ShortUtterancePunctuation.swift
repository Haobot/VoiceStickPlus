import Foundation

/// 2026-12-23 用户：说短句/短语（如单独说「上海」）时，不要在末尾自己冒出标点。
/// 阈值与既有「短文本跳过精修」相同（12 graphemes）：≤12 字的整句，去掉尾部
/// 自动标点（。！？；，、：.. 及 ASCII 变体）；长句与带内部句末标点的长文本不动。
/// - 只剥末尾连续的标点，正文含「。」但末尾是字 → 原样；
/// - 整串只有标点 / 标点独词（「句号」→「。」）不动，保留 SpokenPunctuation 语义。
public enum ShortUtterancePunctuation {
    public static let maxGraphemeCount = 12

    private static let trailingPunctuation: Set<Character> = [
        "。", "．", ".", "！", "!", "？", "?", "；", ";", "，", ",", "、",
        "：", ":", "…", "～", "~"
    ]

    public static func strippingTrailingPunctuation(_ text: String) -> String {
        let trimmed = text.trimmingCharacters(in: .whitespacesAndNewlines)
        guard !trimmed.isEmpty, trimmed.count <= maxGraphemeCount else { return text }
        if SpokenPunctuation.symbolIfSoleUtterance(trimmed) != nil { return text }
        var chars = Array(trimmed)
        while let last = chars.last, trailingPunctuation.contains(last) { chars.removeLast() }
        // 全串就是标点（例如用户单独说「句号」->「。」）：保留原样。
        guard !chars.isEmpty else { return text }
        let out = String(chars).trimmingCharacters(in: .whitespacesAndNewlines)
        return out.isEmpty ? text : out
    }
}
