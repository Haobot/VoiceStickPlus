import Foundation

/// 标点独词输入：整轮 ASR final 只说了标点名（如「逗号」「左引号」）时，
/// 直接产出符号本身（「，」「“」）而不是对应文字。对齐 Windows
/// spoken_punctuation.{h,cc}——映射表与判定向量双端 1:1 钉死
///（SpokenPunctuationTests.swift / core_tests_spoken_punctuation.cc）。
public enum SpokenPunctuation {
    /// 标点名 → 符号。成对符号收「左/右」显式说法；裸「引号」「双引号」
    /// 「单引号」「括号」「书名号」映射为整对符号（注入后光标回移一格落到
    /// 对中间，见 pairSymbols）。英文标点名不收（ASR 为中文引擎）。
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
        // 裸词 → 成对符号（2026-12-18 用户拍板，F1/F12）：独词场景裸说方向词
        // 几乎必然想要符号，原样注入中文词被报「书名号没法直接输入」。2026-12-18
        // 基线采样实测 5 个裸词 ASR 全部识别正确、只差映射层。精确查表先于
        // 同音归一，显式「左/右」说法优先级不变。
        "书名号": "《》",
        "引号": "“”",
        "双引号": "“”",
        "单引号": "‘’",
        "括号": "（）",
        // 数学/技术符号名（2026-12-18 晚真人首测反馈：百分号/等于号/圆括号/
        // 方括号/大括号全部原样注入中文词——表缺这些名字；连带补同场景最小
        // 集 加/减/乘/除/大于/小于，避免下一轮同场景再缺）。方括号/大括号取
        // ASCII 形（[] {}，代码与数学惯例）；圆括号与「括号」同取全角（）。
        "百分号": "%",
        "等号": "=",
        "等于号": "=",
        "圆括号": "（）",
        "方括号": "[]",
        "大括号": "{}",
        "加号": "+",
        "减号": "-",
        "乘号": "×",
        "除号": "÷",
        "大于号": ">",
        "小于号": "<",
        // 空格（2026-12-10 用户需求 F12）：整轮只说「空格」→ 一个半角空格；
        // 句中出现的「空格」不转（非独词直通）。
        "空格": " ",
    ]

    /// 成对符号集合（裸词映射的产物）：注入后需把光标回移一格落到对中间
    /// （VoiceStickCoordinator.completePendingPaste 处理）。省略号「……」是
    /// 既有多字符符号、非成对结构，不在此列。
    public static let pairSymbols: Set<String> = ["《》", "“”", "‘’", "（）", "[]", "{}"]

    /// 注入文本是否为成对符号（光标回移判据）。
    public static func isPairSymbol(_ text: String) -> Bool {
        pairSymbols.contains(text)
    }

    /// 全量标点名（热词注入用；与 Windows kSpokenPunctuationTable 同集合）。
    public static var allNames: [String] { Array(symbolsByName.keys) }

    /// 首字同音归一（只作用于标点名候选首字；与 Windows
    /// spoken_punctuation.cc 的 NormalizeFirstCharHomophone 同集合）。
    /// 归一后候选必须仍恰好是一个表内标点名，否则直通——「豆沙包」归一成
    /// 「逗沙包」不在表里，不受影响。采样证据
    ///（scripts/e2e_test/probe_spoken_punctuation.py，TTS 回放）：
    /// - 2026-12-10：「左括号」→「做括号」、「左书名号」→「做书名号」（方向词）
    /// - 2026-12-18 基线：「逗点」→「豆点」（腾讯）、「句点」→「据点」（双端，
    ///   精确同音 dòu/jù）——非方向词的同音误听，一并收录。
    /// - 2026-12-18 晚真人首测热词复采：「乘号」→「称号」（chēng/chéng 声调
    ///   漂移，同「做/左」类别；热词未兜住）。归一后必须成表内名，只有独词
    ///   「称号」会被改写成乘号——与「豆点」同风险取舍。
    /// 非同音误听不收（如火山「逗点」→「六点」）：六/逗不同音且「六点」是
    /// 常用词，归一会把「六点」独词误杀成逗号。
    private static let firstCharHomophones: [Unicode.Scalar: Unicode.Scalar] = [
        "做": "左", "佐": "左", "座": "左", "昨": "左",
        "又": "右", "佑": "右", "幼": "右", "柚": "右",
        "豆": "逗", "据": "句", "称": "乘",
    ]

    /// 整词近音别名（仅整轮独词精确命中才生效；首字归一兜不住的采样实证，
    /// 2026-12-18 晚真人复测）：「乘号」6 次尝试全被 Hy-ASR 听成人名——
    /// 陈浩×3 / 程浩（chéng hào 与乘号完全同音）/ 陈宇浩（中间多字，逐字
    /// 归一也救不了）；「小于号」首试听成「小雨后」；「除号」首试丢尾字成
    /// 「除」。词表热词（weight 10）实测拦不住这批漂移，必须映射层兜。
    /// 取舍：独词孤立说人名「陈浩/程浩」会被改写成 ×——带上下文（「陈浩
    /// 你好」）不受影响；只收采样实证写法，不做生成式推测（误写形式不可
    /// 枚举，backlog F1）。与 Windows variant_aliases 同表。
    private static let variantAliases: [String: String] = [
        "陈浩": "乘号", "程浩": "乘号", "陈宇浩": "乘号",
        "小雨后": "小于号", "除": "除号",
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
        // 句中出现的同音字不会被改写。
        if let normalized = firstCharHomophones[scalars[start]] {
            var candidate = String(normalized)
            candidate += String(String.UnicodeScalarView(scalars[(start + 1)..<end]))
            if let mapped = symbolsByName[candidate] { return mapped }
        }
        // 整词近音别名重试（采样实证，见 variantAliases 注释）：整轮恰好
        // 命中别名才改写，别名目标必须仍是表内标点名。
        if let target = variantAliases[name], let mapped = symbolsByName[target] {
            return mapped
        }
        return nil
    }

    private static func isEdgeNoise(_ scalar: Unicode.Scalar) -> Bool {
        scalar.properties.isWhitespace || edgeNoiseScalars.contains(scalar)
    }
}
