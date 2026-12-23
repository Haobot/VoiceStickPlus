#pragma once

namespace voicestick {

// 字幕字号（subtitle_font_size，与 macOS SubtitleFontSizing 同值同口径）。
// 配置值是字幕实际字号；文本超宽时换行，不缩小字号。默认 64。
inline constexpr int kSubtitleFontSizeMin = 20;
inline constexpr int kSubtitleFontSizeMax = 120;
inline constexpr int kSubtitleFontSizeDefault = 64;

/// 越界按边界钳位（与 macOS SubtitleFontSizing.clamp 一致）。
inline constexpr int SubtitleFontSizeClamp(int size) {
    return size < kSubtitleFontSizeMin ? kSubtitleFontSizeMin
         : size > kSubtitleFontSizeMax ? kSubtitleFontSizeMax
                                       : size;
}

/// 字幕窗口（含左右 window padding）占屏幕可用宽度的上限；到上限才换行，
/// 高度随实际行数自适应（与 macOS SubtitleLayoutPolicy.maxWidthRatio 一致）。
inline constexpr double kSubtitleMaxWindowWidthRatio = 0.90;

} // namespace voicestick
