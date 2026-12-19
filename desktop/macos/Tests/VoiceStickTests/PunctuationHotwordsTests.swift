import Foundation
import VoiceStickCore

// 标点名热词分层注入单测（与 desktop/windows/tests/core_tests_spoken_punctuation.cc
// TestPunctuationHotwordsLayered 同向量钉死——分层顺序/去重/开关语义双端一致）。

func runPunctuationHotwordsTests() {
    // 开关关闭 = 原样返回（零行为变化）。
    let user = ["杜甫", "VoiceStick"]
    checkEqual(PunctuationHotwords.layered(user, enabled: false), user,
               "标点热词：关闭原样返回")

    // 开启：用户热词在前（原序保留），标点名去重垫底。
    let on = PunctuationHotwords.layered(user, enabled: true)
    check(on.count > user.count, "标点热词：开启后数量增加")
    checkEqual(Array(on.prefix(2)), user, "标点热词：用户词在前原序")

    // 用户已含的标点名不重复追加。
    let withDup = PunctuationHotwords.layered(["破折号"], enabled: true)
    checkEqual(withDup.filter { $0 == "破折号" }.count, 1, "标点热词：已有词去重")

    // 关闭时绝不混入标点名。
    let off = PunctuationHotwords.layered(["逗号"], enabled: false)
    checkEqual(off, ["逗号"], "标点热词：关闭不混入标点名")

    // 名字集合与映射表同源同数（单一事实源，表增删自动跟上）。
    checkEqual(PunctuationHotwords.names.count, SpokenPunctuation.allNames.count,
               "标点热词：名字与映射表同数")
    checkEqual(Set(PunctuationHotwords.names), Set(SpokenPunctuation.allNames),
               "标点热词：名字与映射表同集合")

    // 确定性字典序（与 Windows PunctuationHotwordNames 同序口径）。
    let sorted = PunctuationHotwords.names
    checkEqual(sorted, sorted.sorted(), "标点热词：确定性字典序")
    checkEqual(PunctuationHotwords.names, sorted, "标点热词：两次取值同序")

    // 垫底可被预算裁掉的语义前提：标点名一定在用户词之后。
    let layered = PunctuationHotwords.layered(["zzz用户词"], enabled: true)
    if let idx = layered.firstIndex(of: "逗号") {
        check(idx > 0, "标点热词：标点名在用户词之后")
    } else {
        check(false, "标点热词：标点名在垫底段可见")
    }
}
