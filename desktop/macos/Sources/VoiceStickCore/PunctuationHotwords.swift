import Foundation

/// 标点名热词注入（分层；2026-12-18 用户拍板，F1/F12）：ASR 会话热词 =
/// 用户热词在前（原序）+ 标点名去重垫底——装不下时先丢标点、用户热词
/// 永不因此被挤出（火山 80-token corpus 预算由协议层裁剪，Windows
/// AsrProtocol::FitHotwordsToCorpusBudget 同口径）。开关
/// `punctuation_hotwords_enabled`（默认开）关闭时原样返回。
///
/// 动机（2026-12-18 双 Provider 基线采样，scripts/e2e_test/
/// probe_spoken_punctuation.py）：标点名进热词后火山「破折号→或者好」
///「左引号→锁影号」「右双引号→双叒叕」、腾讯「逗点→豆点」「句点→据点」
/// 全部纠正——热词是治 ASR 语言模型漂移的主杠杆（同音归一只能兜首字
/// 精确同音，多字漂移枚举不了）。
public enum PunctuationHotwords {
    /// 全量标点名，确定性字典序（双端排序口径一致：纯 CJK 名按码点序，
    /// UTF-8 字节序与 Swift 码点序同向）。
    public static let names: [String] = SpokenPunctuation.allNames.sorted()

    /// 分层合并：用户热词在前（原序保留），标点名去重垫底。
    public static func layered(_ userHotwords: [String], enabled: Bool) -> [String] {
        guard enabled else { return userHotwords }
        var seen = Set(userHotwords)
        var out = userHotwords
        for name in names where !seen.contains(name) {
            seen.insert(name)
            out.append(name)
        }
        return out
    }
}
