import Foundation

/// 字幕字号配置（与 Windows `subtitle_font_size.h` 同值同口径）。
/// `subtitle_font_size` 是「首选字号」：字幕自动缩到 ≤2 行时从这里往下缩，
/// 下限沿用现行 64→44 的等比关系（首选 × 44 / 64，不低于 12）。
public enum SubtitleFontSizing {
    public static let range: ClosedRange<Int> = 20...120
    public static let defaultSize = 64
    /// 现行默认版式的最低下限（64 默认字号对 44）。
    public static let defaultMinimumSize = 44
    /// 首选字号再小也要留出的最小下限（防极端配置缩到不可读）。
    public static let minimumSizeFloor = 12

    /// 越界按边界钳位（与 Windows `SubtitleFontSizeClamp` 一致）。
    public static func clamp(_ size: Int) -> Int {
        min(max(size, range.lowerBound), range.upperBound)
    }

    /// 自动缩小下限：首选字号 × 44 / 64（四舍五入，最低 12）。
    public static func minimumSize(for size: Int) -> Int {
        let clamped = clamp(size)
        let scaled = Int((Double(clamped) * Double(defaultMinimumSize) / Double(defaultSize)).rounded())
        return max(minimumSizeFloor, scaled)
    }
}
