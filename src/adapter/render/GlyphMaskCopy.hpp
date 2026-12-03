#pragma once

#include <algorithm>
#include <cstdint>
#include <span>

#include <ft2build.h>
#include FT_FREETYPE_H

namespace doku::text::detail {

// Half-open pixel coordinates relative to the top-left of the mask.
struct MaskRect {
  int x0 = 0, y0 = 0, x1 = 0, y1 = 0;

  [[nodiscard]] MaskRect intersect(std::int64_t left, std::int64_t top,
                                   std::int64_t right,
                                   std::int64_t bottom) const {
    left = std::max<std::int64_t>(left, x0);
    top = std::max<std::int64_t>(top, y0);
    right = std::min<std::int64_t>(right, x1);
    bottom = std::min<std::int64_t>(bottom, y1);
    if (left >= right || top >= bottom)
      return {};
    return {static_cast<int>(left), static_cast<int>(top),
            static_cast<int>(right), static_cast<int>(bottom)};
  }
};

// Copy into a zero-initialized mask, returning its clipped coverage bounds.
[[nodiscard]] MaskRect copyGlyphMask(const FT_Bitmap &bitmap, std::int64_t destX,
                                     std::int64_t destY, MaskRect maskBounds,
                                     int maskWidth, std::span<std::uint8_t> mask);

} // namespace doku::text::detail
