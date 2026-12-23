import Foundation

/// 字幕字号配置（与 Windows `subtitle_font_size.h` 同值同口径）。
/// `subtitle_font_size` 是字幕实际字号；文本超宽时换行而不缩小字号。
public enum SubtitleFontSizing {
    public static let range: ClosedRange<Int> = 20...120
    public static let defaultSize = 64

    /// 越界按边界钳位（与 Windows `SubtitleFontSizeClamp` 一致）。
    public static func clamp(_ size: Int) -> Int {
        min(max(size, range.lowerBound), range.upperBound)
    }
}

/// 字幕窗口宽度策略（与 Windows `subtitle_font_size.h` 同值同口径）。
/// 窗口（含左右 window padding）最多占屏幕可用宽度的 90%；到上限才换行，
/// 高度随实际行数自适应。
public enum SubtitleLayoutPolicy {
    public static let maxWidthRatio: Double = 0.90
}
