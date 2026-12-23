import Foundation

// 语音编辑指令（Voice Edit Commands）纯逻辑层——解析器 + 删除计划。
// 对应 Doc/Plan/voice-edit-commands.md §5（语法表/数据结构）与 §6.3（目标校验算法
// 伪码/附录 B 失败码）。本文件位于 VoiceStickCore，不依赖 AppKit，供 App 与测试
// runner 共用；双端同构：Windows voice_edit_command.{h,cc} 使用同一张语法表与
// 同一份测试向量（延续 correction_pairs 的「双端同向量」约定）。
//
// 职责边界：
//   VoiceEditParser —— ASR final 文本（整句）→ 结构化指令；不做任何 IO/时间判断。
//   VoiceEditPlanner —— LastInjection 剩余文本 + 焦点字段/光标状态 + verify_mode
//                        → 退格次数 / 新剩余文本 / 新 pressedEnter，或拒绝码。
// L0 作用域闸（enabled / focused_app / 时间窗 / 前台应用 / AX 权限）由协调器
// 负责——那些条件依赖运行时状态，不进入纯函数。

/// 指令文本长度上限（方案 §5.3 误触发防护 #2）：超长文本不识别为指令。
public let kVoiceEditMaxCommandChars = 24

/// 焦点字段 UTF-16 长度上限（方案 §6.3）：超过即跳过 L1 校验（按不可验证处理），
/// 避免主线程读取/比对超大文本。
public let kVoiceEditMaxVerifiableFieldUTF16 = 2_000_000

// ---- 数据结构（方案 §5.5，两端同构）----

/// 指令动作：一期只支持「字 / 句 / 整段」三种动作（决策点 D3）。
public enum VoiceEditAction: Equatable {
    /// 删除最后 N 个字（grapheme 计数）。
    case deleteLastChars(Int)
    /// 删除最后 N 句（句子边界见哨兵集合）。
    case deleteLastSentences(Int)
    /// 删除最前面 N 句（2026-12-23：键盘平替——「删除前面三句话」）。
    case deleteFirstSentences(Int)
    /// 删除本次注入剩余的整段文本。
    case deleteAll
}

/// 指令来源：显式数量 / 缺省数量（单独「删除」用 default_chars）/ 整段。
public enum VoiceEditCommandSource: Equatable {
    case explicitCount
    case defaultCount
    case all
}

/// 解析结果（方案 §5.5）。
public struct VoiceEditCommand: Equatable {
    public let action: VoiceEditAction
    public let source: VoiceEditCommandSource

    public init(action: VoiceEditAction, source: VoiceEditCommandSource) {
        self.action = action
        self.source = source
    }
}

/// L1 校验模式（方案 §6.5，配置 [voice_edit].verify_mode）。
public enum VoiceEditVerifyMode: String, CaseIterable, Equatable {
    /// 读不到字段/光标 → 一律拒绝（安全优先）。
    case strict
    /// 可验证→必须通过；不可验证→仅在 unverified 窗口内执行（默认）。
    case auto
    /// 不校验 L1，仅依赖 L0（高级/排障）。
    case off

    /// 配置值解析：未知值回落 auto（与方案默认一致）。
    public static func parse(_ raw: String) -> VoiceEditVerifyMode {
        VoiceEditVerifyMode(rawValue: raw.trimmingCharacters(in: .whitespacesAndNewlines).lowercased()) ?? .auto
    }
}

/// 失败码（方案附录 B，raw = 日志用 code；用户提示文案由 App 层 L10nKey 映射）。
/// 批次 1（字段内定位）尾部追加两个新码（双端同构，别插中间）。
public enum VoiceEditFailureCode: String, CaseIterable, Equatable {
    case noInjection = "no_injection"
    case scopeExpired = "scope_expired"
    case appChanged = "app_changed"
    case fieldMismatch = "field_mismatch"
    case caretNotEnd = "caret_not_end"
    case selectionPresent = "selection_present"
    case verifyUnavailable = "verify_unavailable"
    case foregroundElevated = "foreground_elevated"
    case accessibilityDenied = "accessibility_denied"
    case injectFailed = "inject_failed"
    /// anchored 段在字段中出现 ≥2 次且 P1 全 miss（VoiceEditAnchor 零容错拒绝）。
    case anchorAmbiguous = "anchor_ambiguous"
    /// 尾删前置光标移动（writeTargetedSelection(anchorEnd, 0) + 轮询确认）失败：
    /// 零退格、记录保留，由协调器产生（planner 只产出 needsCaretMove）。
    case caretMoveFailed = "caret_move_failed"
}

/// 焦点字段状态（App 层 AX 读取 → 协调器 L1 校验 → planner）。
/// 方案 §6.3：kAXValueAttribute 文本 + kAXSelectedTextRange 选区范围一次读出；
/// 任一属性不可读（安全输入框/无文本焦点/无选区属性）时整体返回 nil = 不可验证。
/// 隐私红线：字段全文只在内存参与校验，不落库、不上传、不写日志内容。
public struct FocusedFieldState: Equatable {
    /// 焦点字段全文。
    public let text: String
    /// kAXSelectedTextRange.location（UTF-16 偏移；折叠光标 = 插入点）。
    public let caretUTF16: Int?
    /// kAXSelectedTextRange.length（0 = 折叠光标，>0 = 存在选区）。
    public let selectionLength: Int?

    public init(text: String, caretUTF16: Int?, selectionLength: Int?) {
        self.text = text
        self.caretUTF16 = caretUTF16
        self.selectionLength = selectionLength
    }
}

/// 本次删除是否通过了 L1 校验（日志/文案区分 verified / unverified）。
public enum VoiceEditVerification: String, Equatable {
    case verified
    case unverified
}

/// 删除计划（方案 §6.3 输出）：count = 退格次数（含尾随换行），执行后写回
/// LastInjection.remainingText / pressedEnter。批次 1 起 verified 计划附带
/// anchorEndUTF16/needsCaretMove（anchored 段终点 + 光标是否需先移过去）；
/// 批次 2（交付 D）起 caretFallback 标记「定位失败降级为删光标前 N 字/句」
///（此时 newRemainingText/newPressedEnter 保持原值 = 注入记录不变）。
public struct VoiceEditDeletionPlan: Equatable {
    /// 退格注入次数（charCount + newlineCount）。
    public let count: Int
    /// 删除的 grapheme 数（不含换行）。
    public let charCount: Int
    /// 是否额外删掉 1 个尾随换行（auto_enter 注入的 Return）。
    public let newlineCount: Int
    /// 执行后的 LastInjection.remainingText。
    public let newRemainingText: String
    /// 执行后的 LastInjection.pressedEnter。
    public let newPressedEnter: Bool
    public let verification: VoiceEditVerification
    /// anchored 段终点（UTF-16 偏移；退格从该位置向后删）。unverified 计划读不到
    /// 字段无从定位 → -1。
    public let anchorEndUTF16: Int
    /// 光标不在 anchorEnd 时为 true：协调器须先移光标（移动失败零退格）。
    /// unverified 计划恒 false（盲退格窗口语义不变）。
    public let needsCaretMove: Bool
    /// 批次 2（交付 D）：定位失败且选区折叠且 field_scope 开时，降级为删光标前
    /// N 字/句（anchorEndUTF16 = 光标、needsCaretMove = false、注入记录不变）。
    public let caretFallback: Bool

    public init(count: Int, charCount: Int, newlineCount: Int,
                newRemainingText: String, newPressedEnter: Bool,
                verification: VoiceEditVerification,
                anchorEndUTF16: Int = -1, needsCaretMove: Bool = false,
                caretFallback: Bool = false) {
        self.count = count
        self.charCount = charCount
        self.newlineCount = newlineCount
        self.newRemainingText = newRemainingText
        self.newPressedEnter = newPressedEnter
        self.verification = verification
        self.anchorEndUTF16 = anchorEndUTF16
        self.needsCaretMove = needsCaretMove
        self.caretFallback = caretFallback
    }
}

/// 计划结果：成功计划或拒绝码（拒绝时绝不注入任何按键）。
public enum VoiceEditPlanResult: Equatable {
    case plan(VoiceEditDeletionPlan)
    case failure(VoiceEditFailureCode)
}

/// WIN命令语义（2026-12-10 需求 F13：「复制、粘贴、剪切」→ 前台应用
/// Cmd+C/V/X）。与 Windows voice_edit_command.h 的 VoiceWinCommand 同构；
/// 「删除」沿用语音编辑删除指令，不在本枚举内。
public enum VoiceWinCommand: Equatable {
    case copy
    case paste
    case cut
}

// ---- 解析器（方案 §5.1 语法表）----

/// 中文整句白名单解析器：只接受「整句恰好是一条编辑指令」，任何多余内容都不命中
/// （宁可当作普通文本上屏，也不误执行）。纯函数，无状态。
public enum VoiceEditParser {
    // 动词白名单（方案 §5.1）；多字动词按长度降序匹配。单独「删」只在带数量时接受。
    private static let verbs: [String] = [
        "删除", "删掉", "删去", "删了", "去掉", "移除", "清除", "取消", "删"
    ]
    /// 兜底动词（末尾动词句式）不含「删」以外的特殊限制；「删」同样要求显式数量。
    private static let positionWords: [String] = ["最后", "末尾", "结尾", "后面"]
    /// 开头位置词（2026-12-23）：命中 → 句级动作为 deleteFirstSentences。
    private static let leadingPositionWords: [String] = ["最前面", "最开始", "开头", "前面", "前边", "前"]
    private static let demonstratives: [String] = ["这", "那"]
    private static let classifiers: [String] = ["个"]
    private static let charUnits: [String] = ["字符", "汉字", "文字", "字"]
    private static let sentenceUnits: [String] = ["句话", "句子", "句"]
    private static let politePrefixes: [String] = ["请帮我", "麻烦帮我", "帮我", "麻烦", "请"]
    private static let trailingParticles: Set<Character> = ["吧", "啊", "呀", "哦", "嘛"]
    private static let trailingPunctuation: Set<Character> = [
        "。", "．", ".", "！", "!", "？", "?", "，", ",", "；", ";", "、"
    ]
    /// 句末分隔符（方案 §6.3：。！？；与换行；另收 ASCII 变体与分号，句号不收回退）。
    private static let sentenceTerminators: Set<Character> = [
        "。", "！", "？", "；", "!", "?", ";", "\n", "\r"
    ]
    private static let chineseDigits: [Character: Int] = [
        "零": 0, "〇": 0, "一": 1, "二": 2, "两": 2, "俩": 2,
        "三": 3, "四": 4, "五": 5, "六": 6, "七": 7, "八": 8, "九": 9
    ]

    /// 单独动词 → 默认删除字数（决策点 D1：default_chars 默认 1）。
    private static let bareDeleteForms: Set<String> = [
        "删除", "删掉", "去掉", "删除一下", "删掉一下", "去掉一下"
    ]

    /// 整段删除白名单（「撤销/撤回」= 撤销本次输入；方案 §5.1 表格 + D1）。
    /// 全部为整句精确匹配，不参与其它语法组合。
    private static let deleteAllForms: Set<String> = [
        "删除刚才的", "删除刚才", "删掉刚才的", "删掉刚才",
        "删除刚才的内容", "删掉刚才的内容", "删除刚才说的", "删掉刚才说的",
        "删除刚才输入", "删除刚才输入的", "删掉刚才输入的",
        "删除刚输入的", "删掉刚输入的", "删除上次输入", "删掉上次输入",
        "删除本次输入", "删掉本次输入", "删除这次输入", "删掉这次输入",
        "删除全部", "删掉全部", "全部删除", "全部删掉", "都删掉", "都删除",
        "删除所有", "删掉所有", "清空", "清空刚才的", "撤销", "撤回",
        "撤销刚才的", "撤回刚才的",
        "把刚才的删掉", "把刚才删掉", "把刚才的删除",
        "把刚才输入的删掉", "把本次输入删掉", "把这次输入删掉"
    ]

    /// 选区删除短语白名单（2026-12-23）：与裸「删除」同一 action——有选区时由
    /// selectionDeleteEligible 先走「删选区」分支；无选区回落 defaultChars 尾删。
    private static let selectionDeleteForms: Set<String> = [
        "删除选中", "删除选中内容", "删除选中的", "删除选中的内容", "删除选中的文字",
        "删除选中文字", "删掉选中", "删掉选中内容", "删掉选中的", "删掉选中的内容",
        "删掉选中的文字", "选中删除", "选中删除内容", "选中删掉", "选中删除掉",
        "删除所选", "删除所选内容", "删掉所选", "删掉所选内容", "删除选区",
        "把选中的删掉", "把选中的删除", "把选中的内容删掉", "把选中的内容删除",
        "把选中内容删掉", "把选中内容删除", "把选中内容删除掉"
    ]

    /// WIN命令整句白名单（2026-12-10 F13；与 Windows ParseWinCommand 逐字对齐）：
    /// 命中返回指令，否则 nil（调用方按原链路当普通文本处理）。归一化口径与
    /// parse 一致（去空白/尾标点、剥一层礼貌前缀与语气尾），必须**整句**命中，
    /// 避免吞掉正常口述里的「复制/粘贴/剪切」。
    public static func parseWinCommand(_ text: String) -> VoiceWinCommand? {
        var normalized = normalize(text)
        guard !normalized.isEmpty, normalized.count <= kVoiceEditMaxCommandChars else {
            return nil
        }
        // 礼貌前缀（「请/帮我/麻烦」，只剥一层，最长匹配优先）。
        if let prefix = politePrefixes.first(where: { hasPrefix(Array(normalized), $0) }) {
            normalized.removeFirst(prefix.count)
        }
        // 语气尾（「吧/啊/呀/哦/嘛」，可叠加，循环剥离）。
        while let last = normalized.last, trailingParticles.contains(last) {
            normalized.removeLast()
        }
        switch normalized {
        case "复制", "拷贝", "复制一下": return .copy
        case "粘贴", "粘贴一下": return .paste
        case "剪切", "剪切一下": return .cut
        default: return nil
        }
    }

    /// 回车/换行命令整句白名单（2026-12-22；与 Windows IsEnterCommand 逐字对齐）：
    /// 命中 → 向当前输入环境注入一次 Return 键。语义由目标应用决定（多行文本
    /// 换到下一行；聊天/提示词输入框触发发送执行）。「发送」也是同一命令（用户
    /// 2026-12-22 追加：单独说「发送」也要输出 Enter）。必须**整句**命中，含这些
    /// 词的正常口述照常上屏。
    private static let enterCommandForms: Set<String> = [
        "回车", "回车键", "回车一下", "按回车", "按一下回车", "敲回车",
        "换行", "换行键", "换行一下", "按换行", "换一行", "换个行",
        "发送", "发送一下", "回车换行"
    ]

    /// 回车/换行命令（「回车」「换行」）：整句白名单命中返回 true（调用方按指令
    /// 处理并吞轮），否则 false（按普通文本走原链路）。归一化口径与
    /// parseWinCommand 一致：去空白/尾标点、剥一层礼貌前缀与语气尾。
    public static func isEnterCommand(_ text: String) -> Bool {
        var normalized = normalize(text)
        guard !normalized.isEmpty, normalized.count <= kVoiceEditMaxCommandChars else {
            return false
        }
        if let prefix = politePrefixes.first(where: { hasPrefix(Array(normalized), $0) }) {
            normalized.removeFirst(prefix.count)
        }
        while let last = normalized.last, trailingParticles.contains(last) {
            normalized.removeLast()
        }
        return enterCommandForms.contains(normalized)
    }

    /// 整句解析：命中返回指令，否则 nil（调用方按原链路当普通文本处理）。
    /// - Parameters:
    ///   - text: ASR final 原文（可含尾部标点/首尾空白/全角数字）。
    ///   - defaultChars: 单独说「删除」时删几个字（配置 default_chars）。
    ///   - maxChars: 显式数量上限（配置 max_chars），越界一律不识别。
    public static func parse(_ text: String, defaultChars: Int = 1, maxChars: Int = 20) -> VoiceEditCommand? {        let limit = max(1, maxChars)
        let defaultCount = min(max(1, defaultChars), limit)
        let normalized = normalize(text)
        guard !normalized.isEmpty, normalized.count <= kVoiceEditMaxCommandChars else { return nil }
        var chars = Array(normalized)

        // 礼貌前缀（「请/帮我/麻烦」，只剥一层，最长匹配优先）。
        if let prefix = politePrefixes.first(where: { hasPrefix(chars, $0) }) {
            chars.removeFirst(prefix.count)
        }
        // 语气尾（「吧/啊/呀/哦/嘛」，可叠加，循环剥离）。
        while let last = chars.last, trailingParticles.contains(last) {
            chars.removeLast()
        }
        guard !chars.isEmpty else { return nil }

        // 1) 单独「删除/删掉/去掉」→ default_chars（D1：默认 1）。
        let bare = String(chars)
        if bareDeleteForms.contains(bare) {
            return VoiceEditCommand(action: .deleteLastChars(defaultCount), source: .defaultCount)
        }
        // 1b) 选区删除短语（2026-12-23）：「删除选中内容」等整句 → 同裸删除 action；
        // 有选区时 selectionDeleteEligible 会在调用方先命中（一次退格删整段选区）。
        if selectionDeleteForms.contains(bare) {
            return VoiceEditCommand(action: .deleteLastChars(defaultCount), source: .defaultCount)
        }
        // 1c) 2026-12-23 整框清空短语（「清空全部」「删除所有内容」等）→ 同 deleteAll；
        // coordinator 用 isWholeFieldClearPhrase 另起确认流程（不在该白名单的 deleteAll 不变）。
        if wholeFieldClearForms.contains(bare) {
            return VoiceEditCommand(action: .deleteAll, source: .all)
        }
        // 2) 整段删除白名单（撤销/撤回/清空/删除本次输入…）。
        if deleteAllForms.contains(bare) {
            return VoiceEditCommand(action: .deleteAll, source: .all)
        }
        // 3) 动宾式：删除最后两个字 / 删除两个字 / 删掉最后一句 / 删除最后这句话。
        if let command = matchLeadingVerb(chars, limit: limit) { return command }
        // 4) 把字句/后置动词式：把最后两个字删掉 / 最后两个字删掉 / 把最后一句删掉。
        if let command = matchTrailingVerb(chars, limit: limit) { return command }
        return nil
    }

    /// 批次 2 交付 E：上下文撤销短语白名单（现属 deleteAllForms 子集）——协调器
    /// 据此在原「删掉刚才整句」语义之前优先尝试还原上一次语音修改（30 秒内、
    /// 同应用、字段与编辑后状态严格一致才执行；不满足则回落原语义）。
    /// 归一化口径与 parse 相同（首尾空白/尾部标点/全角数字/内部空白）。
    public static func isUndoPhrase(_ text: String) -> Bool {
        let normalized = normalize(text)
        return normalized == "撤销" || normalized == "撤回"
            || normalized == "撤销刚才的" || normalized == "撤回刚才的"
    }

    /// 句尾最后 N 句的 grapheme 数（供计划算法使用；无标点时整段算一句）。
    /// 每个句子 = 内容 + 连续句末分隔符；末尾无分隔符的残段也算一句。
    static func trailingSentenceGraphemeCount(_ text: String, sentences: Int) -> Int {
        guard sentences > 0 else { return 0 }
        let chars = Array(text)
        guard !chars.isEmpty else { return 0 }
        var boundaries: [Int] = []   // 每句结束（不含）索引
        var index = 0
        while index < chars.count {
            if sentenceTerminators.contains(chars[index]) {
                var end = index + 1
                while end < chars.count && sentenceTerminators.contains(chars[end]) { end += 1 }
                boundaries.append(end)
                index = end
            } else {
                index += 1
            }
        }
        let lastBoundary = boundaries.last ?? 0
        if lastBoundary < chars.count { boundaries.append(chars.count) }
        guard !boundaries.isEmpty else { return 0 }
        let take = min(sentences, boundaries.count)
        let firstKept = boundaries.count - take
        let start = firstKept == 0 ? 0 : boundaries[firstKept - 1]
        return chars.count - start
    }

    /// 开头 N 句的 grapheme 数（2026-12-23「删除前面三句话」）：从文首逐句消费，
    /// 每句 = 内容 + 连续句末分隔符；句数超出时返回全文长度。
    public static func leadingSentenceGraphemeCount(_ text: String, sentences: Int) -> Int {
        guard sentences > 0 else { return 0 }
        let chars = Array(text)
        guard !chars.isEmpty else { return 0 }
        var index = 0
        var taken = 0
        while index < chars.count, taken < sentences {
            while index < chars.count, !sentenceTerminators.contains(chars[index]) { index += 1 }
            while index < chars.count, sentenceTerminators.contains(chars[index]) { index += 1 }
            taken += 1
        }
        return index
    }

    // ---- 语法组合 ----

    /// 动宾式：VERB [POS] [DEMON] [QTY] [个] UNIT（整句消费完）。
    private static func matchLeadingVerb(_ chars: [Character], limit: Int) -> VoiceEditCommand? {
        for verb in verbs {
            var index = 0
            guard matchToken(chars, &index, verb) else { continue }
            guard let object = parseObject(chars, &index, limit: limit) else { continue }
            guard index == chars.count else { continue }
            // 单独「删」只在带数量时接受（方案 §5.1）。
            if verb == "删" && !object.hadQuantity { continue }
            return VoiceEditCommand(action: object.action, source: object.source)
        }
        return nil
    }

    /// 后置动词式：[把] [POS] [DEMON] [QTY] [个] UNIT VERB（整句消费完）。
    private static func matchTrailingVerb(_ chars: [Character], limit: Int) -> VoiceEditCommand? {
        var index = 0
        _ = matchToken(chars, &index, "把")
        guard let object = parseObject(chars, &index, limit: limit) else { return nil }
        guard let verb = matchAnyVerb(chars, &index) else { return nil }
        guard index == chars.count else { return nil }
        if verb == "删" && !object.hadQuantity { return nil }
        return VoiceEditCommand(action: object.action, source: object.source)
    }

    private struct ObjectMatch {
        let action: VoiceEditAction
        let source: VoiceEditCommandSource
        let hadQuantity: Bool
    }

    /// 解析 [POS] [DEMON] [QTY] [个] UNIT；数量对「字」类单位必填、对「句」类可缺省 1。
    private static func parseObject(_ chars: [Character], _ index: inout Int, limit: Int) -> ObjectMatch? {
        let leading = matchFirstToken(chars, &index, leadingPositionWords) != nil
        if !leading { _ = matchFirstToken(chars, &index, positionWords) }
        _ = matchFirstToken(chars, &index, demonstratives)
        let quantity = parseNumber(chars, &index)
        _ = matchFirstToken(chars, &index, classifiers)
        let hadQuantity = quantity != nil

        if matchFirstToken(chars, &index, charUnits) != nil {
            guard !leading, let quantity, (1...limit).contains(quantity) else { return nil }
            return ObjectMatch(action: .deleteLastChars(quantity), source: .explicitCount,
                               hadQuantity: true)
        }
        if matchFirstToken(chars, &index, sentenceUnits) != nil {
            let count = quantity ?? 1
            guard (1...limit).contains(count) else { return nil }
            return ObjectMatch(action: leading ? .deleteFirstSentences(count) : .deleteLastSentences(count),
                               source: hadQuantity ? .explicitCount : .defaultCount,
                               hadQuantity: hadQuantity)
        }
        return nil
    }

    /// 匹配任一动词（末尾式使用；长度降序，整句消费由调用方保证）。
    private static func matchAnyVerb(_ chars: [Character], _ index: inout Int) -> String? {
        for verb in verbs {
            var probe = index
            if matchToken(chars, &probe, verb) {
                index = probe
                return verb
            }
        }
        return nil
    }

    // ---- 词法工具 ----

    private static func hasPrefix(_ chars: [Character], _ token: String) -> Bool {
        let tokenChars = Array(token)
        guard chars.count >= tokenChars.count else { return false }
        for offset in 0..<tokenChars.count where chars[offset] != tokenChars[offset] { return false }
        return true
    }

    private static func matchToken(_ chars: [Character], _ index: inout Int, _ token: String) -> Bool {
        let tokenChars = Array(token)
        guard chars.count - index >= tokenChars.count else { return false }
        for offset in 0..<tokenChars.count where chars[index + offset] != tokenChars[offset] {
            return false
        }
        index += tokenChars.count
        return true
    }

    /// 依次尝试一组 token，命中即消费并返回（最长匹配由调用方列表顺序保证）。
    private static func matchFirstToken(
        _ chars: [Character], _ index: inout Int, _ tokens: [String]
    ) -> String? {
        for token in tokens {
            var probe = index
            if matchToken(chars, &probe, token) {
                index = probe
                return token
            }
        }
        return nil
    }

    /// 数量解析：阿拉伯数字（连续）或中文数字（一~九十九），返回 nil 表示不是数量。
    private static func parseNumber(_ chars: [Character], _ index: inout Int) -> Int? {
        guard index < chars.count else { return nil }
        // 阿拉伯数字：全角已在 normalize 中转半角。
        if chars[index].isASCII, let digit = chars[index].wholeNumberValue, (0...9).contains(digit) {
            var value = 0
            var count = 0
            while index < chars.count, chars[index].isASCII,
                  let next = chars[index].wholeNumberValue, (0...9).contains(next) {
                value = value * 10 + next
                index += 1
                count += 1
                if value > 999 { return nil }   // 长数字串不识别，防误判
            }
            return count > 0 ? value : nil
        }
        // 中文数字：十 / 十X / X十 / X十Y。
        if chars[index] == "十" {
            index += 1
            var value = 10
            if index < chars.count, let unit = chineseDigits[chars[index]], (1...9).contains(unit) {
                value += unit
                index += 1
            }
            return value
        }
        if let digit = chineseDigits[chars[index]], (1...9).contains(digit) {
            index += 1
            if index < chars.count, chars[index] == "十" {
                index += 1
                var value = digit * 10
                if index < chars.count, let unit = chineseDigits[chars[index]], (1...9).contains(unit) {
                    value += unit
                    index += 1
                }
                return value
            }
            return digit
        }
        return nil
    }

    // ---- 归一化（方案 §5.1：首尾空白、尾部标点、全角数字、内部空白）----

    private static func normalize(_ text: String) -> String {
        var trimmed = text.trimmingCharacters(in: .whitespacesAndNewlines)
        // 尾部标点（可叠加）去掉后再 trim，允许「删掉最后两个字。」「删除，」。
        while let last = trimmed.last, trailingPunctuation.contains(last) {
            trimmed.removeLast()
            trimmed = trimmed.trimmingCharacters(in: .whitespacesAndNewlines)
        }
        let halfWidthDigits = fullWidthDigitsToHalfWidth(trimmed)
        // ASR 可能在中英/数字之间插空格（「最后 2 个字」）：匹配口径忽略内部空白。
        return String(halfWidthDigits.filter { !$0.isWhitespace })
    }

    private static func fullWidthDigitsToHalfWidth(_ text: String) -> String {
        var scalars = String.UnicodeScalarView()
        for scalar in text.unicodeScalars {
            if scalar.value >= 0xFF10 && scalar.value <= 0xFF19,
               let ascii = Unicode.Scalar(scalar.value - 0xFF10 + 0x30) {
                scalars.append(ascii)
            } else {
                scalars.append(scalar)
            }
        }
        return String(scalars)
    }
}

// ---- 删除计划（方案 §6.3 伪码）----

/// 删除计划纯函数：把「剩余注入文本 + 焦点字段/光标状态 + verify_mode」换算成退格
/// 次数与写回记录，或拒绝码。绝不注入、绝不 IO——执行与收尾在协调器。
public enum VoiceEditPlanner {
    /// 选区删除资格（2026-12-10「鼠标选中的内容可以删除 / 不限字数 / 不要时限」）：
    /// 字段可读（state 非 nil）+ 选区非空即合格——选区长度任意，一次退格整段删除，
    /// 不依赖注入记录、不看时间窗。密码/安全输入框在 AX 读取层即返回 nil
    /// （FocusedFieldAXReader.readState），故不进本判定；Windows 侧另有 UIA 只读
    /// 控件守卫（macOS 无对应 AX 只读属性，靠「选区是用户显式动作」兜底）。
    public static func selectionDeleteEligible(_ state: FocusedFieldState?) -> Bool {
        guard let state else { return false }
        return (state.selectionLength ?? 0) > 0
    }

    /// auto 模式盲删窗（2026-12-10 起默认 0 = 关闭：读不到字段一律拒绝，绝不盲删；
    /// >0 为显式开启的兼容逃生舱，按注入后 elapsed 秒开窗）。
    public static func unverifiedWindowOpen(seconds: Int, elapsed: TimeInterval) -> Bool {
        seconds > 0 && elapsed <= TimeInterval(seconds)
    }

    /// 生成删除计划。
    /// - Parameters:
    ///   - remainingText: LastInjection.remainingText（理论上仍在输入框的剩余文本）。
    ///   - pressedEnter: LastInjection.pressedEnter（注入时 auto_enter 的实际值）。
    ///   - action: 解析出的动作。
    ///   - fieldText: AX 读到的焦点字段全文；nil = 不可验证。
    ///   - caretUTF16: kAXSelectedTextRange.location（UTF-16 偏移）；nil = 不可验证。
    ///   - selectionLength: kAXSelectedTextRange.length；>0 表示有选区。
    ///   - maxChars: 配置 max_chars；作为「字」动作的纵深防御上限（句/整段不受字数上限，
    ///     整段删除按方案 §6.4 属例外；sentence 的单位是句不是字）。
    ///   - verifyMode: 配置 verify_mode。
    ///   - unverifiedWindowOpen: auto 模式下 now-injectedAt <= unverified_seconds。
    ///   - fieldScopeEnabled: 批次 2（交付 D）——verified 定位失败（field_mismatch/
    ///     anchor_ambiguous）且选区折叠时降级为删光标前 N 字/句（deleteAll 不降级）。
    ///     false（默认）= 批次 1 行为（定位失败即拒绝）。
    public static func plan(
        remainingText: String,
        pressedEnter: Bool,
        action: VoiceEditAction,
        fieldText: String? = nil,
        caretUTF16: Int? = nil,
        selectionLength: Int? = nil,
        maxChars: Int = 20,
        verifyMode: VoiceEditVerifyMode = .auto,
        unverifiedWindowOpen: Bool = false,
        fieldScopeEnabled: Bool = false
    ) -> VoiceEditPlanResult {
        let remaining = Array(remainingText)
        guard !remaining.isEmpty else { return .failure(.noInjection) }

        if verifyMode == .off {
            return unverifiedPlan(remaining: remaining, pressedEnter: pressedEnter, action: action, maxChars: maxChars)
        }

        // 大文本保护（方案 §6.3）：字段过长按不可验证处理，避免主线程比对开销。
        let field: String? = {
            guard let fieldText, fieldText.utf16.count <= kVoiceEditMaxVerifiableFieldUTF16 else {
                return nil
            }
            return fieldText
        }()
        guard let field, let caret = caretUTF16, let selection = selectionLength else {
            switch verifyMode {
            case .strict:
                return .failure(.verifyUnavailable)
            case .auto:
                guard unverifiedWindowOpen else { return .failure(.verifyUnavailable) }
                return unverifiedPlan(remaining: remaining, pressedEnter: pressedEnter, action: action, maxChars: maxChars)
            case .off:
                return unverifiedPlan(remaining: remaining, pressedEnter: pressedEnter, action: action, maxChars: maxChars)
            }
        }

        // 选区非空先拒绝（方案 §6.4：避免「删 N 字」变成删除选区）。
        if selection > 0 { return .failure(.selectionPresent) }

        // 批次 1（字段内定位）：旧「caret==字段末尾 + 最长前缀容错」升级为多级
        // 锚定（VoiceEditAnchor，零容错——用户改动后偏移不可靠，宁拒勿错）。
        // anchored = remaining（+ 已记录换行）；锚定成功 → 退格基准点 = anchorEnd，
        // 光标不在该点时由协调器先移过去（needsCaretMove）。
        let anchorResult = VoiceEditAnchor.locate(
            remaining: remainingText, pressedEnter: pressedEnter,
            fieldText: field, caretUTF16: caret, selectionLength: selection
        )
        guard case .anchored(let anchor) = anchorResult else {
            let anchorCode: VoiceEditFailureCode
            if case .failure(let code) = anchorResult {
                anchorCode = code == .anchorAmbiguous ? .anchorAmbiguous : .fieldMismatch
            } else {
                anchorCode = .fieldMismatch
            }
            // 批次 2（交付 D）：定位失败且选区折叠且 field_scope 开 → 降级为删
            // 光标前 N 字/句（deleteAll 不降级——不知道该删什么）。降级计划
            // anchorEndUTF16 = 光标、needsCaretMove = false、注入记录不变。
            if fieldScopeEnabled, selection == 0, caret >= 0,
               case .deleteLastChars = action {
                return caretFallbackPlan(
                    remainingText: remainingText, pressedEnter: pressedEnter,
                    action: action, fieldText: field, caretUTF16: caret,
                    maxChars: maxChars, fallbackFailure: anchorCode)
            }
            if fieldScopeEnabled, selection == 0, caret >= 0,
               case .deleteLastSentences = action {
                return caretFallbackPlan(
                    remainingText: remainingText, pressedEnter: pressedEnter,
                    action: action, fieldText: field, caretUTF16: caret,
                    maxChars: maxChars, fallbackFailure: anchorCode)
            }
            return .failure(anchorCode)
        }
        // 已记录换行以「锚段实际覆盖 remaining+1」判定（P1c 裸回落 = 用户已手删
        // 换行 → 0；等价旧「pressedEnter && 字段以 \n 结尾」在锚定成立时的结论）。
        let newlinePresent =
            pressedEnter && anchor.anchorEnd - anchor.anchorStart == remaining.count + 1
        // 零容错：effectiveText 恒为完整 remaining（旧最长前缀容错已移除）。
        let effectiveChars = remaining
        let effectiveText = remainingText

        // 尾随换行存在即需多删 1 次。
        let newlineCount = newlinePresent ? 1 : 0
        let charCap = max(1, maxChars)
        let targetChars: Int
        switch action {
        case .deleteLastChars(let count):
            // 纵深防御：解析器已按 max_chars 拒绝越界指令，planner 再兜一层——
            // 任何调用方都不可能在单条字指令里删超过配置上限的字数。
            targetChars = min(max(0, count), charCap)
        case .deleteLastSentences(let count):
            targetChars = VoiceEditParser.trailingSentenceGraphemeCount(
                effectiveText, sentences: max(0, count))
        case .deleteAll:
            targetChars = effectiveChars.count
        case .deleteFirstSentences:
            // 「删除前面 N 句」是 field_scope 专用（coordinator 已前置路由，按文首算），
            // 不走 remaining 锚定/尾删通道。
            return .failure(.fieldMismatch)
        }
        // 不越过注入边界：N 永远 clamp 到 effectiveText 的 grapheme 数。
        let deleteChars = min(targetChars, effectiveChars.count)
        guard deleteChars > 0, deleteChars + newlineCount > 0 else {
            return .failure(.fieldMismatch)
        }
        // L1 已验证锚定成立：字段里没有尾随换行（或已本次删掉），记录一律置 false，
        // 防止之后降级到 unverified 时重复多发退格（比方案伪码更保守）。
        // P1c 且 caret==anchorEnd 时（= 旧 caret 在字段末尾 + 完整后缀）本计划与
        // 批次 1 之前逐字段等价（回归底线，见 VoiceEditCommandTests T10 向量）。
        return .plan(VoiceEditDeletionPlan(
            count: deleteChars + newlineCount,
            charCount: deleteChars,
            newlineCount: newlineCount,
            newRemainingText: String(effectiveChars.dropLast(deleteChars)),
            newPressedEnter: false,
            verification: .verified,
            anchorEndUTF16: anchor.anchorEnd,
            needsCaretMove: caret != anchor.anchorEnd
        ))
    }

    /// 不可验证分支（strict 拒绝、auto 窗口内允许、off 直接走）：按 remainingText
    /// 估算，pressedEnter 时多发 1 次退格并在执行后置 false（方案 §6.3/§7.3）。
    private static func unverifiedPlan(
        remaining: [Character], pressedEnter: Bool, action: VoiceEditAction, maxChars: Int
    ) -> VoiceEditPlanResult {
        let charCap = max(1, maxChars)
        let targetChars: Int
        switch action {
        case .deleteLastChars(let count):
            targetChars = min(max(0, count), charCap)
        case .deleteLastSentences(let count):
            targetChars = VoiceEditParser.trailingSentenceGraphemeCount(
                String(remaining), sentences: max(0, count))
        case .deleteAll:
            targetChars = remaining.count
        case .deleteFirstSentences:
            return .failure(.fieldMismatch)
        }
        let deleteChars = min(targetChars, remaining.count)
        guard deleteChars > 0 else { return .failure(.noInjection) }
        let newlineCount = pressedEnter ? 1 : 0
        return .plan(VoiceEditDeletionPlan(
            count: deleteChars + newlineCount,
            charCount: deleteChars,
            newlineCount: newlineCount,
            newRemainingText: String(remaining.dropLast(deleteChars)),
            newPressedEnter: false,
            verification: .unverified
        ))
    }

    /// 批次 2（交付 D）光标前降级计划：字段前缀 [0, caret) 上计算删除量——
    /// 「删掉最后N个字」= 删光标前 N 个字（grapheme，clamp 到光标前可用字数，
    /// max_chars 纵深防御不变）；「删掉最后N句」= trailingSentenceGraphemeCount
    /// 对 field[0..<caret] 计算。光标前无可删 → 按原定位失败码拒绝。
    /// newRemainingText/newPressedEnter 保持原值 = 注入记录不变。
    private static func caretFallbackPlan(
        remainingText: String, pressedEnter: Bool, action: VoiceEditAction,
        fieldText: String, caretUTF16: Int, maxChars: Int,
        fallbackFailure: VoiceEditFailureCode
    ) -> VoiceEditPlanResult {
        let fieldUnits = Array(fieldText.utf16)
        let clampedCaret = min(max(0, caretUTF16), fieldUnits.count)
        let prefix = String(decoding: fieldUnits[0..<clampedCaret], as: UTF16.self)
        let targetChars: Int
        switch action {
        case .deleteLastChars(let count):
            targetChars = min(max(0, count), max(1, maxChars))
        case .deleteLastSentences(let count):
            targetChars = VoiceEditParser.trailingSentenceGraphemeCount(
                prefix, sentences: max(0, count))
        case .deleteAll:
            return .failure(fallbackFailure)   // 不降级（调用方已过滤，防御）
        case .deleteFirstSentences:
            return .failure(fallbackFailure)
        }
        let deleteChars = min(targetChars, prefix.count)
        guard deleteChars > 0 else { return .failure(fallbackFailure) }
        return .plan(VoiceEditDeletionPlan(
            count: deleteChars,
            charCount: deleteChars,
            newlineCount: 0,
            newRemainingText: remainingText,   // 注入记录不变
            newPressedEnter: pressedEnter,
            verification: .verified,
            anchorEndUTF16: clampedCaret,
            needsCaretMove: false,
            caretFallback: true
        ))
    }
}

// ---- 2026-12-23 键盘平替：不依赖 LastInjection 的字段级删除计划 ----

/// 字段级删除计划（field_scope 开启 + 字段可读 + 无选区时使用）。
/// 与 VoiceEditDeletionPlan 不同：它不锚定 lastInjection 的 remainingText，素材就是
/// 整个当前字段（`fieldText`）与光标（`caretUTF16`）。
public struct VoiceEditFieldScopePlan: Equatable {
    public let action: VoiceEditAction
    public let charCount: Int
    public let newFieldText: String
    /// >0：可直接在光标前连发 N 次退格（尾删字/句）。
    /// 0：不能用退格（删开头句）→ 协调器整框重写。
    public let backspaceCount: Int

    public init(action: VoiceEditAction, charCount: Int, newFieldText: String, backspaceCount: Int) {
        self.action = action
        self.charCount = charCount
        self.newFieldText = newFieldText
        self.backspaceCount = backspaceCount
    }
}

public enum VoiceEditFieldScopePlanner {
    /// 从字段全文 + 光标计算删除计划；nil = 当前动作不适用/没得删。
    /// - deleteLastChars / deleteLastSentences：删光标前 N 字/句（按 grapheme，
    ///   clamp 到光标前文本；maxChars 由调用方按 field_scope 放宽）。
    /// - deleteFirstSentences：删文首 N 句（`backspaceCount=0`，走整框重写）。
    /// - deleteAll：由确认后的全选删除单独处理，不走此函数。
    public static func plan(action: VoiceEditAction, fieldText: String, caretUTF16: Int, maxChars: Int) -> VoiceEditFieldScopePlan? {
        let utf16 = Array(fieldText.utf16)
        let clamped = min(max(0, caretUTF16), utf16.count)
        let prefix = String(decoding: utf16[0..<clamped], as: UTF16.self)
        let suffix = String(decoding: utf16[clamped...], as: UTF16.self)
        let cap = max(1, maxChars)
        switch action {
        case .deleteLastChars(let count):
            let take = min(min(max(0, count), cap), prefix.count)
            guard take > 0 else { return nil }
            return VoiceEditFieldScopePlan(action: action, charCount: take,
                newFieldText: String(prefix.dropLast(take)) + suffix, backspaceCount: take)
        case .deleteLastSentences(let count):
            let take = VoiceEditParser.trailingSentenceGraphemeCount(prefix, sentences: max(0, count))
            guard take > 0 else { return nil }
            return VoiceEditFieldScopePlan(action: action, charCount: take,
                newFieldText: String(prefix.dropLast(take)) + suffix, backspaceCount: take)
        case .deleteFirstSentences(let count):
            let take = VoiceEditParser.leadingSentenceGraphemeCount(fieldText, sentences: max(0, count))
            guard take > 0 else { return nil }
            return VoiceEditFieldScopePlan(action: action, charCount: take,
                newFieldText: String(fieldText.dropFirst(take)), backspaceCount: 0)
        case .deleteAll:
            return nil
        }
    }
}

extension VoiceEditParser {
    private static let wholeFieldClearForms: Set<String> = [
        "删除全部", "删除全部内容", "全部删除", "全部删掉", "删除所有", "删除所有内容",
        "全部清空", "清空全部", "清空所有", "清空所有内容", "清空内容", "清空",
        "清除全部", "全部清除", "全部清掉", "清除所有内容", "删除全部文字"
    ]

    /// 与 parse 同口径：去尾标点/空白/全角数字，再剥礼貌前缀与语气尾。
    private static func stripPoliteness(_ text: String) -> String {
        var s = normalize(text)
        if let prefix = politePrefixes.first(where: { s.hasPrefix($0) }) {
            s.removeFirst(prefix.count)
        }
        while let last = s.last, trailingParticles.contains(last) { s.removeLast() }
        return s
    }

    /// 「删除全部」→ 清空当前输入框全部内容（2026-12-23，需再说「确认」）。
    public static func isWholeFieldClearPhrase(_ text: String) -> Bool {
        wholeFieldClearForms.contains(stripPoliteness(text))
    }

    /// 清空确认/取消应答（整句）。
    public static func isFieldClearConfirmPhrase(_ text: String) -> Bool {
        ["确认", "确定", "确认删除", "确认删除全部", "确认清空", "确认清除", "是的", "是", "对"].contains(stripPoliteness(text))
    }

    public static func isFieldClearCancelPhrase(_ text: String) -> Bool {
        ["取消", "取消删除", "算了", "不删了", "不要", "不用了"].contains(stripPoliteness(text))
    }
}
