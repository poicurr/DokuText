#pragma once

#include "core/ir/ColorMath.hpp"

namespace doku::text::detail {

// The first input rounding to each higher byte, using this build's encoder.
class OpaqueRadialEncoder {
public:
  template <typename Encode = decltype(&srgbChannel)>
  explicit OpaqueRadialEncoder(Encode encode = srgbChannel) {
    for (unsigned byte = 1; byte <= 255; ++byte) {
      const double s = (byte - 0.5) / 255.0;
      float edge = static_cast<float>(
          s <= 0.04045 ? s / 12.92 : std::pow((s + 0.055) / 1.055, 2.4));
      // The inverse only seeds the search. Check both adjacent floats with
      // the original rounded byte conversion to locate the inclusive edge.
      while (encode(edge) < byte)
        edge = std::nextafter(edge, 1.0F);
      float previous = std::nextafter(edge, 0.0F);
      while (encode(previous) >= byte) {
        edge = previous;
        previous = std::nextafter(edge, 0.0F);
      }
      m_edges[byte - 1] = edge;
    }
    m_edges.back() = 2.0F; // Sentinel above every clamped input.
    unsigned byte = 0;
    for (unsigned bucket = 0; bucket < m_first.size(); ++bucket) {
      while (m_edges[byte] <= static_cast<float>(bucket) / 256.0F)
        ++byte;
      m_first[bucket] = static_cast<std::uint8_t>(byte);
    }
  }

  [[nodiscard]] std::uint8_t encode(float value) const {
    const float linear = std::clamp(value, 0.0F, 1.0F);
    const auto bucket = std::min(static_cast<unsigned>(linear * 256.0F), 255U);
    unsigned byte = m_first[bucket];
    while (linear >= m_edges[byte])
      ++byte;
    return static_cast<std::uint8_t>(byte);
  }

private:
  std::array<float, 256> m_edges;
  std::array<std::uint8_t, 256> m_first;
};

} // namespace doku::text::detail
