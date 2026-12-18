import Foundation
import VoiceStickCore

// 标点独词输入单测（与 desktop/windows/tests/core_tests_spoken_punctuation.cc
// 同向量钉死——映射表、首尾噪声剥离、非独词直通语义双端一致）。

func runSpokenPunctuationTests() {
    // ---- 基础映射表 ----
    checkEqual(SpokenPunctuation.symbolIfSoleUtterance("逗号"), "，", "标点独词：逗号")
    checkEqual(SpokenPunctuation.symbolIfSoleUtterance("逗点"), "，", "标点独词：逗点同义")
    checkEqual(SpokenPunctuation.symbolIfSoleUtterance("句号"), "。", "标点独词：句号")
    checkEqual(SpokenPunctuation.symbolIfSoleUtterance("句点"), "。", "标点独词：句点同义")
    checkEqual(SpokenPunctuation.symbolIfSoleUtterance("问号"), "？", "标点独词：问号")
    checkEqual(SpokenPunctuation.symbolIfSoleUtterance("叹号"), "！", "标点独词：叹号")
    checkEqual(SpokenPunctuation.symbolIfSoleUtterance("感叹号"), "！", "标点独词：感叹号同义")
    checkEqual(SpokenPunctuation.symbolIfSoleUtterance("惊叹号"), "！", "标点独词：惊叹号同义")
    checkEqual(SpokenPunctuation.symbolIfSoleUtterance("顿号"), "、", "标点独词：顿号")
    checkEqual(SpokenPunctuation.symbolIfSoleUtterance("冒号"), "：", "标点独词：冒号")
    checkEqual(SpokenPunctuation.symbolIfSoleUtterance("分号"), "；", "标点独词：分号")
    checkEqual(SpokenPunctuation.symbolIfSoleUtterance("省略号"), "……", "标点独词：省略号两字符")
    checkEqual(SpokenPunctuation.symbolIfSoleUtterance("破折号"), "——", "标点独词：破折号两字符")
    checkEqual(SpokenPunctuation.symbolIfSoleUtterance("波浪号"), "～", "标点独词：波浪号")
    checkEqual(SpokenPunctuation.symbolIfSoleUtterance("间隔号"), "·", "标点独词：间隔号")
    // 成对符号：仅左/右显式说法映射，方向不同符号不同。
    checkEqual(SpokenPunctuation.symbolIfSoleUtterance("左引号"), "“", "标点独词：左引号")
    checkEqual(SpokenPunctuation.symbolIfSoleUtterance("右引号"), "”", "标点独词：右引号")
    checkEqual(SpokenPunctuation.symbolIfSoleUtterance("左双引号"), "“", "标点独词：左双引号同义")
    checkEqual(SpokenPunctuation.symbolIfSoleUtterance("右双引号"), "”", "标点独词：右双引号同义")
    checkEqual(SpokenPunctuation.symbolIfSoleUtterance("左单引号"), "‘", "标点独词：左单引号")
    checkEqual(SpokenPunctuation.symbolIfSoleUtterance("右单引号"), "’", "标点独词：右单引号")
    checkEqual(SpokenPunctuation.symbolIfSoleUtterance("左括号"), "（", "标点独词：左括号")
    checkEqual(SpokenPunctuation.symbolIfSoleUtterance("右括号"), "）", "标点独词：右括号")
    checkEqual(SpokenPunctuation.symbolIfSoleUtterance("左书名号"), "《", "标点独词：左书名号")
    checkEqual(SpokenPunctuation.symbolIfSoleUtterance("右书名号"), "》", "标点独词：右书名号")
    // 数学/技术符号名（2026-12-18 晚真人首测：百分号/等于号/圆括号/方括号/
    // 大括号表缺失原样注入中文词；同场景最小集一并补）。
    checkEqual(SpokenPunctuation.symbolIfSoleUtterance("百分号"), "%", "标点独词：百分号")
    checkEqual(SpokenPunctuation.symbolIfSoleUtterance("等号"), "=", "标点独词：等号")
    checkEqual(SpokenPunctuation.symbolIfSoleUtterance("等于号"), "=", "标点独词：等于号")
    checkEqual(SpokenPunctuation.symbolIfSoleUtterance("圆括号"), "（）", "标点独词：圆括号成对")
    checkEqual(SpokenPunctuation.symbolIfSoleUtterance("方括号"), "[]", "标点独词：方括号成对")
    checkEqual(SpokenPunctuation.symbolIfSoleUtterance("大括号"), "{}", "标点独词：大括号成对")
    checkEqual(SpokenPunctuation.symbolIfSoleUtterance("加号"), "+", "标点独词：加号")
    checkEqual(SpokenPunctuation.symbolIfSoleUtterance("减号"), "-", "标点独词：减号")
    checkEqual(SpokenPunctuation.symbolIfSoleUtterance("乘号"), "×", "标点独词：乘号")
    checkEqual(SpokenPunctuation.symbolIfSoleUtterance("除号"), "÷", "标点独词：除号")
    checkEqual(SpokenPunctuation.symbolIfSoleUtterance("大于号"), ">", "标点独词：大于号")
    checkEqual(SpokenPunctuation.symbolIfSoleUtterance("小于号"), "<", "标点独词：小于号")
    // 空格（2026-12-10 需求 F12）。
    checkEqual(SpokenPunctuation.symbolIfSoleUtterance("空格"), " ", "标点独词：空格")
    // 裸词 → 成对符号（2026-12-18 用户拍板，F1/F12：裸说书名号被原样注入
    // 中文词，报「没法直接输入」）。
    checkEqual(SpokenPunctuation.symbolIfSoleUtterance("书名号"), "《》", "标点独词：裸书名号成对")
    checkEqual(SpokenPunctuation.symbolIfSoleUtterance("引号"), "“”", "标点独词：裸引号成对")
    checkEqual(SpokenPunctuation.symbolIfSoleUtterance("双引号"), "“”", "标点独词：裸双引号成对")
    checkEqual(SpokenPunctuation.symbolIfSoleUtterance("单引号"), "‘’", "标点独词：裸单引号成对")
    checkEqual(SpokenPunctuation.symbolIfSoleUtterance("括号"), "（）", "标点独词：裸括号成对")
    checkEqual(SpokenPunctuation.symbolIfSoleUtterance("书名号。"), "《》", "标点独词：裸书名号带尾句号")
    // 成对符号判据（光标回移用）。
    check(SpokenPunctuation.isPairSymbol("《》"), "成对判据：书名号对")
    check(SpokenPunctuation.isPairSymbol("“”"), "成对判据：双引号对")
    check(SpokenPunctuation.isPairSymbol("‘’"), "成对判据：单引号对")
    check(SpokenPunctuation.isPairSymbol("（）"), "成对判据：括号对")
    check(SpokenPunctuation.isPairSymbol("[]"), "成对判据：方括号对")
    check(SpokenPunctuation.isPairSymbol("{}"), "成对判据：大括号对")
    check(!SpokenPunctuation.isPairSymbol("，"), "成对判据：单符号非成对")
    check(!SpokenPunctuation.isPairSymbol("……"), "成对判据：省略号非成对结构")
    check(!SpokenPunctuation.isPairSymbol("《"), "成对判据：左书名号单符号非成对")
    check(!SpokenPunctuation.isPairSymbol("%"), "成对判据：百分号非成对")
    // 方向词同音归一（2026-12-10 采样：ASR 把「左括号」听成「做括号」）。
    checkEqual(SpokenPunctuation.symbolIfSoleUtterance("做括号"), "（", "标点独词：左同音归一")
    checkEqual(SpokenPunctuation.symbolIfSoleUtterance("佐书名号"), "《", "标点独词：左同音归一（书名号）")
    checkEqual(SpokenPunctuation.symbolIfSoleUtterance("又括号"), "）", "标点独词：右同音归一")
    checkEqual(SpokenPunctuation.symbolIfSoleUtterance("幼引号"), "”", "标点独词：右同音归一（引号）")
    // 非方向词同音归一（2026-12-18 基线：「逗点」→「豆点」腾讯、「句点」→
    // 「据点」双端，精确同音）。注意「做书名号」走归一到显式左键 → 单《，
    // 不是裸词成对——显式方向优先。
    checkEqual(SpokenPunctuation.symbolIfSoleUtterance("豆点"), "，", "标点独词：逗同音归一（豆）")
    checkEqual(SpokenPunctuation.symbolIfSoleUtterance("据点"), "。", "标点独词：句同音归一（据）")
    checkEqual(SpokenPunctuation.symbolIfSoleUtterance("做书名号"), "《", "标点独词：同音归一优先于裸词成对")
    // 声调漂移归一（2026-12-18 晚真人首测：「乘号」→「称号」，热词未兜住）。
    checkEqual(SpokenPunctuation.symbolIfSoleUtterance("称号"), "×", "标点独词：乘同音归一（称）")
    // 整词近音别名（2026-12-18 晚真人：乘号 6 次被听成人名 陈浩/程浩/陈宇浩，
    // 小于号首试听成小雨后，除号丢尾字成除——首字归一兜不住，热词也拦不住）。
    checkEqual(SpokenPunctuation.symbolIfSoleUtterance("陈浩"), "×", "标点别名：陈浩→乘号")
    checkEqual(SpokenPunctuation.symbolIfSoleUtterance("程浩"), "×", "标点别名：程浩→乘号（完全同音）")
    checkEqual(SpokenPunctuation.symbolIfSoleUtterance("陈宇浩"), "×", "标点别名：陈宇浩→乘号（中间多字）")
    checkEqual(SpokenPunctuation.symbolIfSoleUtterance("小雨后"), "<", "标点别名：小雨后→小于号")
    checkEqual(SpokenPunctuation.symbolIfSoleUtterance("除"), "÷", "标点别名：除→除号（丢尾字）")
    checkEqual(SpokenPunctuation.symbolIfSoleUtterance("除。"), "÷", "标点别名：除带尾句号")
    // 别名只收采样实证写法：带上下文/变体不改写（「陈浩你好」直通；
    // 「大雨后」是真实短语、未实证，绝不生成式扩表）。
    check(SpokenPunctuation.symbolIfSoleUtterance("陈浩你好") == nil, "标点别名：带上下文不改写")
    check(SpokenPunctuation.symbolIfSoleUtterance("大雨后") == nil, "标点别名：未实证写法不扩表")
    check(SpokenPunctuation.symbolIfSoleUtterance("陈浩浩") == nil, "标点别名：变体不精确命中不改写")

    // ---- 首尾噪声剥离（ASR 常在词后补句号/带首尾空白）----
    checkEqual(SpokenPunctuation.symbolIfSoleUtterance("逗号。"), "，", "标点独词：尾句号剥离")
    checkEqual(SpokenPunctuation.symbolIfSoleUtterance("问号？"), "？", "标点独词：尾同符号剥离")
    checkEqual(SpokenPunctuation.symbolIfSoleUtterance(" 逗号 "), "，", "标点独词：首尾空白剥离")
    checkEqual(SpokenPunctuation.symbolIfSoleUtterance("，逗号，"), "，", "标点独词：首尾标点剥离")
    checkEqual(SpokenPunctuation.symbolIfSoleUtterance("省略号……"), "……", "标点独词：尾省略号剥离")
    checkEqual(SpokenPunctuation.symbolIfSoleUtterance("波浪号～"), "～", "标点独词：尾波浪号剥离（符号类）")

    // ---- 非独词 / 不转换语义 ----
    check(
        SpokenPunctuation.symbolIfSoleUtterance("你好逗号") == nil,
        "标点独词：句中嵌入不转换"
    )
    check(
        SpokenPunctuation.symbolIfSoleUtterance("逗号你好") == nil,
        "标点独词：后接文字不转换"
    )
    check(
        SpokenPunctuation.symbolIfSoleUtterance("逗号句号") == nil,
        "标点独词：两个标点名并列不转换"
    )
    check(
        SpokenPunctuation.symbolIfSoleUtterance("问号吗") == nil,
        "标点独词：带语气词不转换"
    )
    // 已是纯符号（ASR 直接上符号）：剥完为空 → 直通。
    check(SpokenPunctuation.symbolIfSoleUtterance("，") == nil, "标点独词：已是符号直通")
    check(SpokenPunctuation.symbolIfSoleUtterance("。") == nil, "标点独词：已是句号直通")
    check(SpokenPunctuation.symbolIfSoleUtterance("……") == nil, "标点独词：已是省略号直通")
    check(
        SpokenPunctuation.symbolIfSoleUtterance("你好，世界。") == nil,
        "标点独词：普通句子直通"
    )
    // 同音归一只作用于「整轮恰好是一个标点名」：句中/前后带字仍直通。
    check(SpokenPunctuation.symbolIfSoleUtterance("做括号你好") == nil, "标点独词：同音字句中不转换")
    check(SpokenPunctuation.symbolIfSoleUtterance("又括号吗") == nil, "标点独词：同音字带语气词不转换")
    // 非同音误听不归一：「六点」（火山把「逗点」听成「六点」）是常用词，
    // 归一会把「六点」独词误杀成逗号。
    check(SpokenPunctuation.symbolIfSoleUtterance("六点") == nil, "标点独词：非同音误听不归一")
    // 归一后必须仍是表内标点名：「豆沙包」→「逗沙包」不在表 → 直通。
    check(SpokenPunctuation.symbolIfSoleUtterance("豆沙包") == nil, "标点独词：归一后不成名直通")
    // 空文本/纯空白/单字不成名。
    check(SpokenPunctuation.symbolIfSoleUtterance("") == nil, "标点独词：空文本直通")
    check(SpokenPunctuation.symbolIfSoleUtterance("   ") == nil, "标点独词：纯空白直通")
    check(SpokenPunctuation.symbolIfSoleUtterance("逗") == nil, "标点独词：单字不成名")
}
