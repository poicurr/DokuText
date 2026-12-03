#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

namespace doku::text::detail {

inline float linearChannel(std::uint8_t value) {
  static const auto table = [] {
    std::array<float, 256> values{};
    for (std::size_t i = 0; i < values.size(); ++i) {
      const float s = static_cast<float>(i) / 255.0F;
      values[i] =
          s <= 0.04045F ? s / 12.92F : std::pow((s + 0.055F) / 1.055F, 2.4F);
    }
    return values;
  }();
  return table[value];
}

inline std::uint8_t unitByte(float value) {
  return static_cast<std::uint8_t>(std::clamp(value, 0.0F, 1.0F) * 255.0F +
                                   0.5F);
}

inline std::uint8_t srgbChannel(float linear) {
  return unitByte(linear <= 0.0031308F
                      ? linear * 12.92F
                      : 1.055F * std::pow(linear, 1.0F / 2.4F) - 0.055F);
}

// Both buffers store straight sRGB. Coverage only modulates source alpha.
template <typename SourceLinear>
inline void sourceOver(std::uint8_t *dst, const std::uint8_t *src,
                       float coverage, SourceLinear sourceLinear) {
  const float alpha = src[3] / 255.0F * coverage;
  if (alpha == 0.0F) {
    return;
  }
  if (dst[3] == 0 || alpha == 1.0F) {
    std::copy_n(src, 3, dst);
    dst[3] = unitByte(alpha);
    return;
  }
  const float remaining = dst[3] / 255.0F * (1.0F - alpha);
  const float out = alpha + remaining;
  for (int c = 0; c < 3; ++c) {
    if (src[c] != dst[c]) {
      dst[c] = srgbChannel(
          (sourceLinear(c) * alpha + linearChannel(dst[c]) * remaining) /
          out);
    }
  }
  dst[3] = unitByte(out);
}

inline void sourceOver(std::uint8_t *dst, const std::uint8_t *src,
                       float coverage = 1.0F) {
  sourceOver(dst, src, coverage, [src](int c) { return linearChannel(src[c]); });
}

} // namespace doku::text::detail
