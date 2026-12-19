import Foundation

/// 语音输入端到端延迟的逐环节埋点（诊断用，默认关闭）。
///
/// 开启：以 `VOICESTICK_LATENCY_TRACE=1` 启动 app（见 README「排障」）。每条事件
/// 以单行 `LT <event> t=<uptime_ms> k=v ...` 写入 `VoiceStickApp.log`
/// （NSLog → stderr → AppFileLog），由 `scripts/local_asr_latency_report.py`
/// 汇总成逐环节「运行时长 / 等待时长」表。
///
/// 设计要点：
/// - 时钟用 `DispatchTime.uptimeNanoseconds`（单调，不受墙钟/NTP 调整影响）；
/// - `emit` 统一附带 `t=`，使跨线程事件（worker 解码 → 主线程渲染）可用同一时间基对齐；
/// - 关闭时所有 `emit` 首行早退，其余调用点只多一次静态 bool 判读，开销可忽略。
enum LatencyTrace {
    /// 静态读一次环境变量（进程生命周期内不变）。
    static let enabled: Bool = {
        let value = ProcessInfo.processInfo.environment["VOICESTICK_LATENCY_TRACE"] ?? ""
        return value == "1" || value.lowercased() == "true"
    }()

    /// 当前会话标记：worker 在会话切换时写入，供主线程侧的 UI 事件关联（诊断用，
    /// 弱一致即可——错配最多影响按会话分组的展示，不影响整体统计）。
    static var currentSession: UInt64 = 0

    @inline(__always)
    static func now() -> UInt64 { DispatchTime.now().uptimeNanoseconds }

    /// 纳秒差换算毫秒（clamp ≥ 0：调用方可能与 0 基准相减）。
    @inline(__always)
    static func ms(_ deltaNanos: UInt64) -> Double { Double(deltaNanos) / 1_000_000.0 }

    /// 两个时间戳之间的毫秒差（to ≥ from 时为正；否则返回 -1 表示无效）。
    @inline(__always)
    static func delta(from: UInt64, to: UInt64) -> Double {
        guard from > 0, to >= from else { return -1 }
        return Double(to - from) / 1_000_000.0
    }

    /// 输出一条事件。`fields` 为已格式化的 `k=v` 片段（调用方拼好，省二次格式化）。
    @inline(__always)
    static func emit(_ event: String, _ fields: String = "") {
        guard enabled else { return }
        NSLog("LT %@ t=%.1f %@", event, ms(now()), fields)
    }

    /// Double 固定 1 位小数（拼接 fields 用）。
    @inline(__always)
    static func f(_ value: Double) -> String { String(format: "%.1f", value) }
}
