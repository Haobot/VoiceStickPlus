import Foundation

/// 标点独词输入：整轮 ASR final 只说了标点名（如「逗号」「左引号」）时，
/// 直接产出符号本身（「，」「“」）而不是对应文字。对齐 Windows
/// spoken_punctuation.{h,cc}——映射表与判定向量双端 1:1 钉死
///（SpokenPunctuationTests.swift / core_tests_spoken_punctuation.cc）。
public enum SpokenPunctuation {
    /// 标点名 → 符号。成对符号只收「左/右」显式说法（裸「引号」「括号」
    /// 方向歧义，不映射）；英文标点名不收（ASR 为中文引擎）。
    static let symbolsByName: [String: String] = [
        "逗号": "，",
        "逗点": "，",
        "句号": "。",
        "句点": "。",
        "问号": "？",
        "叹号": "！",
        "感叹号": "！",
        "惊叹号": "！",
        "顿号": "、",
        "冒号": "：",
        "分号": "；",
        "省略号": "……",
        "破折号": "——",
        "波浪号": "～",
        "间隔号": "·",
        "左引号": "“",
        "左双引号": "“",
        "右引号": "”",
        "右双引号": "”",
        "左单引号": "‘",
        "右单引号": "’",
        "左括号": "（",
        "右括号": "）",
        "左书名号": "《",
        "右书名号": "》",
        // 空格（2026-12-10 用户需求 F12）：整轮只说「空格」→ 一个半角空格；
        // 句中出现的「空格」不转（非独词直通）。
        "空格": " ",
    ]

    /// 左/右 的同音字归一（只作用于标点名候选首字；与 Windows
    /// spoken_punctuation.cc 的 NormalizeDirectionHomophone 同集合）。
    /// 2026-12-10 采样实测（scripts/e2e_test/probe_spoken_punctuation.py，
    /// 腾讯 ASR 回放 TTS 语音）：「左括号」被听成「做括号」、「左书名号」被听成
    /// 「做书名号」——方向词一错，整条映射就落空。
    private static let directionHomophones: [Unicode.Scalar: Unicode.Scalar] = [
        "做": "左", "佐": "左", "座": "左", "昨": "左",
        "又": "右", "佑": "右", "幼": "右", "柚": "右",
    ]

    /// 首尾噪声字符（空白另算）：ASR 常在词后补「。」；波浪号 〜～ 在
    /// Unicode 分类里是符号不是标点，须显式列入。与 Windows
    /// spoken_punctuation.cc 的 kEdgeNoise 同集合。
    private static let edgeNoiseScalars: Set<Unicode.Scalar> = Set(
        "，。、！？：；（）〈〉《》【】“”‘’·…—–～〜.,!?;:()\"'~".unicodeScalars
    )

    /// 整段文本剥掉首尾空白/标点后恰好是一个标点名时返回对应符号；其余
    /// 情况返回 nil 按原文直通——包括文本本身已是纯符号（剥完为空，说明
    /// ASR 已直接上符号，不需要也不应再转换）。
    public static func symbolIfSoleUtterance(_ text: String) -> String? {
        let scalars = Array(text.unicodeScalars)
        var start = 0
        var end = scalars.count
        while start < end, isEdgeNoise(scalars[start]) { start += 1 }
        while end > start, isEdgeNoise(scalars[end - 1]) { end -= 1 }
        guard start < end else { return nil }
        let name = String(String.UnicodeScalarView(scalars[start..<end]))
        if let mapped = symbolsByName[name] { return mapped }
        // 同音归一后重试（仅首字）：候选整体必须归一后仍恰好是一个标点名，
        // 句中出现的方向词同音字不会被改写。
        if let normalized = directionHomophones[scalars[start]] {
            var candidate = String(normalized)
            candidate += String(String.UnicodeScalarView(scalars[(start + 1)..<end]))
            return symbolsByName[candidate]
        }
        return nil
    }

    private static func isEdgeNoise(_ scalar: Unicode.Scalar) -> Bool {
        scalar.properties.isWhitespace || edgeNoiseScalars.contains(scalar)
    }
}
