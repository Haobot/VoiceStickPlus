#pragma once

namespace voicestick {

// 字幕字号（subtitle_font_size，与 macOS SubtitleFontSizing 同值同口径）。
// 配置值是「首选字号」：字幕自动缩到 ≤2 行时从这里往下缩，下限沿用
// 现行 64→44 的等比关系（首选 × 44 / 64，不低于 12）。默认 64 = 既有版式。
inline constexpr int kSubtitleFontSizeMin = 20;
inline constexpr int kSubtitleFontSizeMax = 120;
inline constexpr int kSubtitleFontSizeDefault = 64;
inline constexpr int kSubtitleMinFontSizeFloor = 12;

/// 越界按边界钳位（与 macOS SubtitleFontSizing.clamp 一致）。
inline constexpr int SubtitleFontSizeClamp(int size) {
    return size < kSubtitleFontSizeMin ? kSubtitleFontSizeMin
         : size > kSubtitleFontSizeMax ? kSubtitleFontSizeMax
                                       : size;
}

/// 自动缩小下限：首选字号 × 44 / 64（四舍五入，最低 12）。
inline constexpr int SubtitleMinFontSizeFor(int preferred) {
    const int clamped = SubtitleFontSizeClamp(preferred);
    const int scaled = (clamped * 44 + 32) / 64;
    return scaled < kSubtitleMinFontSizeFloor ? kSubtitleMinFontSizeFloor : scaled;
}

} // namespace voicestick
