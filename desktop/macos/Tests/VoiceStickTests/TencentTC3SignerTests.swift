import Foundation
import VoiceStickCore

// 腾讯云 API 3.0（TC3-HMAC-SHA256）签名与请求头回归：X-TC-Action 必须保持原始大小写。
// 背景：双端此前把 X-TC-Action **请求头**转小写发送（小写只属于签名串），腾讯云回
// InvalidAction，热词表自动同步自上线起从未生效且无测试覆盖（2026-12-15 修复）。
// 签名向量由独立 Python 实现（hashlib/hmac）离线算出，与被测代码无共享逻辑；
// Windows 侧同一组向量见 tests/core_tests_tencent.cc。

func runTencentTC3SignerTests() {
    let secretID = "AKIDtest"
    let secretKey = "testkey"
    let timestamp: Int64 = 1_700_000_000  // 2023-11-14T22:13:20Z
    let listPayload = #"{"Limit":30}"#
    let createPayload = #"{"Name":"VoiceStick-Hotwords","WordWeights":[{"Word":"VoiceStick","Weight":10}]}"#
    let updatePayload = #"{"VocabId":"xx","WordWeights":[{"Word":"M5Stack","Weight":10}]}"#

    // 1. 回归主体：请求头里的 Action 保持原始大小写（修复前发的是 action.lowercased()）。
    for action in ["GetAsrVocabList", "CreateAsrVocab", "UpdateAsrVocab"] {
        let headers = TencentTC3Signer.asrHTTPHeaders(
            secretID: secretID, secretKey: secretKey, action: action,
            payload: "{}", timestamp: timestamp)
        checkEqual(
            TencentTC3Signer.value(of: "X-TC-Action", in: headers),
            action,
            "tc3：X-TC-Action 请求头保持原始大小写（\(action)）"
        )
    }
    let headers = TencentTC3Signer.asrHTTPHeaders(
        secretID: secretID, secretKey: secretKey, action: "GetAsrVocabList",
        payload: listPayload, timestamp: timestamp)
    checkEqual(
        headers.map(\.name),
        ["Authorization", "Content-Type", "X-TC-Action", "X-TC-Timestamp", "X-TC-Version", "X-TC-Region"],
        "tc3：请求头全集与顺序"
    )
    checkEqual(
        TencentTC3Signer.value(of: "X-TC-Timestamp", in: headers),
        "1700000000",
        "tc3：X-TC-Timestamp 为秒级 Unix 时间"
    )
    checkEqual(
        TencentTC3Signer.value(of: "X-TC-Version", in: headers),
        "2019-06-14",
        "tc3：ASR 接口版本"
    )
    checkEqual(
        TencentTC3Signer.value(of: "X-TC-Region", in: headers),
        "ap-guangzhou",
        "tc3：ASR 地域"
    )
    checkEqual(
        TencentTC3Signer.value(of: "Content-Type", in: headers),
        "application/json; charset=utf-8",
        "tc3：Content-Type 与签名串一致"
    )

    // 2. 签名向量（独立 Python 实现对拍）。
    let expectedList =
        "TC3-HMAC-SHA256 Credential=AKIDtest/2023-11-14/asr/tc3_request, " +
        "SignedHeaders=content-type;host;x-tc-action, " +
        "Signature=8c4f479acda4b7c818b74fe348117fc7449c4f3d318dbb8410cc2b0048d7ed3b"
    checkEqual(
        TencentTC3Signer.value(of: "Authorization", in: headers),
        expectedList,
        "tc3：GetAsrVocabList 签名向量"
    )
    checkEqual(
        TencentTC3Signer.authorization(
            secretID: secretID, secretKey: secretKey, host: TencentTC3Signer.asrHost,
            service: "asr", action: "CreateAsrVocab", payload: createPayload, timestamp: timestamp),
        "TC3-HMAC-SHA256 Credential=AKIDtest/2023-11-14/asr/tc3_request, " +
            "SignedHeaders=content-type;host;x-tc-action, " +
            "Signature=19f7a96c7ea275fe4e520c9a56ed1745a7416c4cfe305fda721a8d46090fbd55",
        "tc3：CreateAsrVocab 签名向量"
    )
    checkEqual(
        TencentTC3Signer.authorization(
            secretID: secretID, secretKey: secretKey, host: TencentTC3Signer.asrHost,
            service: "asr", action: "UpdateAsrVocab", payload: updatePayload, timestamp: timestamp),
        "TC3-HMAC-SHA256 Credential=AKIDtest/2023-11-14/asr/tc3_request, " +
            "SignedHeaders=content-type;host;x-tc-action, " +
            "Signature=e000c54d84ac0c82159a6c17024783131f73a30080117555a01b08fa346c6671",
        "tc3：UpdateAsrVocab 签名向量"
    )

    // 3. 签名串里 action 小写：Action 大小写不改变签名，只改变请求头。
    let lowercaseAction = TencentTC3Signer.authorization(
        secretID: secretID, secretKey: secretKey, host: TencentTC3Signer.asrHost,
        service: "asr", action: "getasrvocablist", payload: listPayload, timestamp: timestamp)
    checkEqual(lowercaseAction, expectedList, "tc3：签名与 Action 大小写无关")
    checkEqual(
        TencentTC3Signer.value(
            of: "X-TC-Action",
            in: TencentTC3Signer.asrHTTPHeaders(
                secretID: secretID, secretKey: secretKey, action: "getasrvocablist",
                payload: listPayload, timestamp: timestamp)),
        "getasrvocablist",
        "tc3：调用方传什么 Action 头就原样发什么（不再二次改写）"
    )

    // 4. 载荷 / 时间戳 / 密钥任一变化签名都变。
    let changedPayload = TencentTC3Signer.authorization(
        secretID: secretID, secretKey: secretKey, host: TencentTC3Signer.asrHost,
        service: "asr", action: "GetAsrVocabList", payload: #"{"Limit":31}"#, timestamp: timestamp)
    check(changedPayload != expectedList, "tc3：载荷变化改变签名")
    let changedTimestamp = TencentTC3Signer.authorization(
        secretID: secretID, secretKey: secretKey, host: TencentTC3Signer.asrHost,
        service: "asr", action: "GetAsrVocabList", payload: listPayload, timestamp: timestamp + 1)
    check(changedTimestamp != expectedList, "tc3：时间戳变化改变签名")
    let changedKey = TencentTC3Signer.authorization(
        secretID: secretID, secretKey: "otherkey", host: TencentTC3Signer.asrHost,
        service: "asr", action: "GetAsrVocabList", payload: listPayload, timestamp: timestamp)
    check(changedKey != expectedList, "tc3：密钥变化改变签名")

    // 5. 日期必须按 UTC 取（本机 UTC+8：1699992000 = 2023-11-14T20:00:00Z，本地已是 15 日）。
    checkEqual(TencentTC3Signer.utcDateString(from: timestamp), "2023-11-14", "tc3：UTC 日期")
    checkEqual(TencentTC3Signer.utcDateString(from: 1_699_992_000), "2023-11-14", "tc3：跨日边界按 UTC")

    // 6. 哈希标准向量。
    checkEqual(
        TencentTC3Signer.sha256Hex(Data("abc".utf8)),
        "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad",
        "tc3：SHA-256 标准向量"
    )
    checkEqual(
        TencentTC3Signer.hmacSHA256(
            key: Data("key".utf8),
            message: Data("The quick brown fox jumps over the lazy dog".utf8)
        ).map { String(format: "%02x", $0) }.joined(),
        "f7bc83f430538424b13298e6aa6fb143ef4d59a14946175997479dbc2d1a3cd8",
        "tc3：HMAC-SHA256 标准向量"
    )
}
