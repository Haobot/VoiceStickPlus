import CryptoKit
import Foundation

/// 腾讯云 API 3.0（TC3-HMAC-SHA256）签名与请求头构造，纯函数、无网络。
///
/// 下沉 Core 的原因：热词表自动同步此前双端都把 `X-TC-Action` **请求头**转成小写再发送
/// （签名串里必须小写，请求头里必须保持 Action 原始大小写），腾讯云回 `InvalidAction`，
/// 功能自上线起静默失效且无测试覆盖。VoiceStickTests 只链 Core，签名/请求头逻辑放在
/// 这里才能被回归测试守住。Windows 侧对应 `TencentAsrVocabClient::BuildRequestHeaders`。
public enum TencentTC3Signer {
    /// 语音识别（ASR）产品的固定接入参数。
    public static let asrHost = "asr.tencentcloudapi.com"
    public static let asrService = "asr"
    public static let asrAPIVersion = "2019-06-14"
    public static let asrRegion = "ap-guangzhou"

    public struct HTTPHeader: Equatable {
        public let name: String
        public let value: String

        public init(name: String, value: String) {
            self.name = name
            self.value = value
        }
    }

    // ============================================================
    // 哈希工具
    // ============================================================

    public static func hmacSHA256(key: Data, message: Data) -> Data {
        Data(HMAC<SHA256>.authenticationCode(for: message, using: SymmetricKey(data: key)))
    }

    public static func sha256Hex(_ data: Data) -> String {
        SHA256.hash(data: data).map { String(format: "%02x", $0) }.joined()
    }

    public static func utcDateString(from timestamp: Int64) -> String {
        let formatter = DateFormatter()
        formatter.locale = Locale(identifier: "en_US_POSIX")
        formatter.timeZone = TimeZone(identifier: "UTC")
        formatter.dateFormat = "yyyy-MM-dd"
        return formatter.string(from: Date(timeIntervalSince1970: TimeInterval(timestamp)))
    }

    // ============================================================
    // 签名
    // ============================================================

    /// 返回完整 Authorization 头值。
    /// 签名原文里的 `x-tc-action` 必须是小写（腾讯云规范请求只认小写头名与小写值）。
    public static func authorization(secretID: String, secretKey: String, host: String, service: String,
                                     action: String, payload: String, timestamp: Int64) -> String {
        let date = utcDateString(from: timestamp)
        let credentialScope = "\(date)/\(service)/tc3_request"

        let canonicalHeaders =
            "content-type:application/json; charset=utf-8\n" +
            "host:\(host)\n" +
            "x-tc-action:\(action.lowercased())\n"
        let signedHeaders = "content-type;host;x-tc-action"
        let hashedPayload = sha256Hex(Data(payload.utf8))
        let canonicalRequest =
            "POST\n/\n\n" +
            canonicalHeaders + "\n" +
            signedHeaders + "\n" +
            hashedPayload

        let stringToSign =
            "TC3-HMAC-SHA256\n" +
            "\(timestamp)\n" +
            credentialScope + "\n" +
            sha256Hex(Data(canonicalRequest.utf8))

        let secretDate = hmacSHA256(key: Data("TC3\(secretKey)".utf8), message: Data(date.utf8))
        let secretService = hmacSHA256(key: secretDate, message: Data(service.utf8))
        let secretSigning = hmacSHA256(key: secretService, message: Data("tc3_request".utf8))
        let signature = hmacSHA256(key: secretSigning, message: Data(stringToSign.utf8))
            .map { String(format: "%02x", $0) }.joined()

        return "TC3-HMAC-SHA256 Credential=\(secretID)/\(credentialScope), " +
            "SignedHeaders=\(signedHeaders), Signature=\(signature)"
    }

    // ============================================================
    // 请求头
    // ============================================================

    /// 腾讯云 API 3.0 请求头全集（名称按实际发送原样大小写）。
    ///
    /// `X-TC-Action` 的值必须是 Action 的**原始大小写**（如 `GetAsrVocabList`）：腾讯云对
    /// Action 大小写敏感，发小写会得到 `InvalidAction`。小写只属于签名串，见 `authorization`。
    public static func httpHeaders(secretID: String, secretKey: String, host: String, service: String,
                                   action: String, payload: String, timestamp: Int64,
                                   version: String, region: String) -> [HTTPHeader] {
        let authorizationValue = authorization(
            secretID: secretID, secretKey: secretKey, host: host, service: service,
            action: action, payload: payload, timestamp: timestamp)
        return [
            HTTPHeader(name: "Authorization", value: authorizationValue),
            HTTPHeader(name: "Content-Type", value: "application/json; charset=utf-8"),
            HTTPHeader(name: "X-TC-Action", value: action),
            HTTPHeader(name: "X-TC-Timestamp", value: "\(timestamp)"),
            HTTPHeader(name: "X-TC-Version", value: version),
            HTTPHeader(name: "X-TC-Region", value: region)
        ]
    }

    /// ASR 产品便捷入口（固定 host/service/version/region）。
    public static func asrHTTPHeaders(secretID: String, secretKey: String, action: String,
                                      payload: String, timestamp: Int64) -> [HTTPHeader] {
        httpHeaders(
            secretID: secretID, secretKey: secretKey,
            host: asrHost, service: asrService,
            action: action, payload: payload, timestamp: timestamp,
            version: asrAPIVersion, region: asrRegion)
    }

    /// 按头名取值（大小写不敏感），测试与诊断用。
    public static func value(of name: String, in headers: [HTTPHeader]) -> String? {
        headers.first { $0.name.caseInsensitiveCompare(name) == .orderedSame }?.value
    }
}
