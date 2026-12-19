import Foundation
import VoiceStickCore

/// 腾讯云 ASR 热词表管理 REST API 客户端（逐行移植 Windows tencent_asr_vocab_client）。
///
/// 通过 CreateAsrVocab / UpdateAsrVocab / GetAsrVocabList 接口自动管理名为
/// "VoiceStick-Hotwords" 的热词表，返回 VocabId 供 WebSocket ASR 引用。
/// 签名与请求头构造在 Core `TencentTC3Signer`（TC3-HMAC-SHA256，腾讯云 API 3.0 标准），
/// 与 Windows `TencentAsrVocabClient::BuildRequestHeaders` 同口径。
///
/// 所有公共方法同步阻塞（内部 semaphore 等待 URLSession），调用方必须在后台线程调用。
final class TencentASRVocabClient {
    private struct HotwordEntry {
        let word: String
        let weight: Int
    }

    private let config: AppConfig

    private static let defaultVocabName = "VoiceStick-Hotwords"
    private static let requestTimeout: TimeInterval = 10

    init(config: AppConfig) {
        self.config = config
    }

    /// 同步热词表：用给定的热词列表创建或更新默认热词表，返回 VocabId；失败返回空串。
    func syncHotwords(_ hotwords: [String]) -> String {
        guard !hotwords.isEmpty else { return "" }
        guard !config.activeTencentSecretID.isEmpty, !config.activeTencentSecretKey.isEmpty else { return "" }

        // 过滤：去首尾空白、词长 <= 30 字节、字符白名单（一个非法词会让整表同步被拒，
        // 见 Windows 端 2026-08-01 热词评测实测 InvalidParameterValue.InvalidWordWeight）。
        let entries = hotwords.compactMap { raw -> HotwordEntry? in
            let trimmed = raw.trimmingCharacters(in: .whitespacesAndNewlines)
            guard !trimmed.isEmpty, trimmed.utf8.count <= 30,
                  Self.isValidHotwordChars(trimmed) else { return nil }
            return HotwordEntry(word: trimmed, weight: 10)
        }
        guard !entries.isEmpty else { return "" }

        // 1. 查找已有热词表；2. 存在则更新，否则新建
        var vocabID = findVocabID(name: Self.defaultVocabName)
        let response: String
        if vocabID.isEmpty {
            response = createVocab(name: Self.defaultVocabName, words: entries,
                                   description: "Voice Stick 自动管理热词表")
        } else {
            response = updateVocab(vocabID: vocabID, words: entries)
        }

        // CreateAsrVocab 返回 Response.VocabId；UpdateAsrVocab 不返回，沿用请求中的 id。
        if let responseVocabID = Self.extractResponseVocabID(from: response), !responseVocabID.isEmpty {
            vocabID = responseVocabID
        }
        return vocabID
    }

    /// 腾讯热词词表 API 只接受中英文/数字/连字符/下划线：ASCII 字母数字与 '_' '-' 放行，
    /// 所有 >= 0x80 的 UTF-8 多字节序列（CJK 等）放行，其余（'.'、空格、ASCII 标点）拒绝。
    static func isValidHotwordChars(_ word: String) -> Bool {
        guard !word.isEmpty else { return false }
        for byte in word.utf8 {
            if byte >= 0x80 { continue }
            let isAllowed = (byte >= UInt8(ascii: "0") && byte <= UInt8(ascii: "9"))
                || (byte >= UInt8(ascii: "a") && byte <= UInt8(ascii: "z"))
                || (byte >= UInt8(ascii: "A") && byte <= UInt8(ascii: "Z"))
                || byte == UInt8(ascii: "_") || byte == UInt8(ascii: "-")
            if !isAllowed { return false }
        }
        return true
    }

    // ============================================================
    // REST API 调用（同步）
    // ============================================================

    private func callAPI(_ action: String, payload: String) -> String {
        let timestamp = Int64(Date().timeIntervalSince1970)

        var request = URLRequest(url: URL(string: "https://\(TencentTC3Signer.asrHost)/")!)
        request.httpMethod = "POST"
        request.timeoutInterval = Self.requestTimeout
        // X-TC-Action 必须保持 Action 原始大小写（腾讯云大小写敏感，小写回 InvalidAction）。
        // 修复前这里发的是 action.lowercased()，热词表自动同步因此从未生效。
        for header in TencentTC3Signer.asrHTTPHeaders(
            secretID: config.activeTencentSecretID,
            secretKey: config.activeTencentSecretKey,
            action: action,
            payload: payload,
            timestamp: timestamp
        ) {
            request.setValue(header.value, forHTTPHeaderField: header.name)
        }
        request.httpBody = Data(payload.utf8)

        let semaphore = DispatchSemaphore(value: 0)
        var responseBody = ""
        URLSession.shared.dataTask(with: request) { data, response, error in
            defer { semaphore.signal() }
            if let error {
                NSLog("Tencent vocab API \(action) failed: \(error.localizedDescription)")
                return
            }
            if let http = response as? HTTPURLResponse, !(200..<300).contains(http.statusCode) {
                NSLog("Tencent vocab API \(action) failed: HTTP \(http.statusCode)")
            }
            if let data {
                responseBody = String(data: data, encoding: .utf8) ?? ""
            }
        }.resume()
        semaphore.wait()
        Self.logAPIError(action: action, body: responseBody)
        return responseBody
    }

    /// 业务错误（Response.Error）落日志：此前失败完全静默（InvalidAction 被吞成「没查到词表」），
    /// 热词同步失效数月无人察觉。只记日志，不改变调用方语义。
    private static func logAPIError(action: String, body: String) {
        guard let data = body.data(using: .utf8),
              let root = try? JSONSerialization.jsonObject(with: data) as? [String: Any],
              let responseObject = root["Response"] as? [String: Any],
              let errorObject = responseObject["Error"] as? [String: Any] else { return }
        let code = errorObject["Code"] as? String ?? ""
        // 腾讯云部分鉴权类错误消息会回显 SecretId，落日志前抹掉。
        let message = (errorObject["Message"] as? String ?? "")
            .replacingOccurrences(of: "AKID[A-Za-z0-9]+", with: "AKID***", options: .regularExpression)
        NSLog("Tencent vocab API \(action) error: \(code) \(message)")
    }

    private func createVocab(name: String, words: [HotwordEntry], description: String) -> String {
        var payload: [String: Any] = ["Name": name]
        if !description.isEmpty {
            payload["Description"] = description
        }
        if !words.isEmpty {
            payload["WordWeights"] = words.map { ["Word": $0.word, "Weight": $0.weight] }
        }
        return callAPI("CreateAsrVocab", payload: jsonString(payload))
    }

    private func updateVocab(vocabID: String, words: [HotwordEntry]) -> String {
        var payload: [String: Any] = ["VocabId": vocabID]
        if !words.isEmpty {
            payload["WordWeights"] = words.map { ["Word": $0.word, "Weight": $0.weight] }
        }
        return callAPI("UpdateAsrVocab", payload: jsonString(payload))
    }

    private func findVocabID(name: String) -> String {
        let response = callAPI("GetAsrVocabList", payload: #"{"Limit":30}"#)
        guard let data = response.data(using: .utf8),
              let root = try? JSONSerialization.jsonObject(with: data) as? [String: Any],
              let responseObject = root["Response"] as? [String: Any],
              let list = responseObject["VocabList"] as? [[String: Any]] else {
            return ""
        }
        for item in list where (item["Name"] as? String) == name {
            if let vocabID = item["VocabId"] as? String {
                return vocabID
            }
        }
        return ""
    }

    private static func extractResponseVocabID(from response: String) -> String? {
        guard let data = response.data(using: .utf8),
              let root = try? JSONSerialization.jsonObject(with: data) as? [String: Any],
              let responseObject = root["Response"] as? [String: Any] else {
            return nil
        }
        return responseObject["VocabId"] as? String
    }

    private func jsonString(_ object: [String: Any]) -> String {
        guard let data = try? JSONSerialization.data(withJSONObject: object),
              let text = String(data: data, encoding: .utf8) else {
            return "{}"
        }
        return text
    }
}
