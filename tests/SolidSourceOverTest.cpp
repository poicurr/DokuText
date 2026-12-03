#include "core/ir/ColorMath.hpp"

#include <iostream>

namespace {
using namespace doku::text::detail;
using Pixel = std::array<std::uint8_t, 4>;

// The pre-optimization sourceOver from 0babfe7 is the independent oracle.
void referenceOver(std::uint8_t *dst, const std::uint8_t *src,
                       float coverage = 1.0F) {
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
          (linearChannel(src[c]) * alpha + linearChannel(dst[c]) * remaining) /
          out);
    }
  }
  dst[3] = unitByte(out);
}

} // namespace

int main() {
  const Pixel sourceRgb{19, 71, 233, 0};
  const std::array decoded{linearChannel(sourceRgb[0]), linearChannel(sourceRgb[1]),
                           linearChannel(sourceRgb[2])};
  unsigned checked = 0;
  for (unsigned same = 0; same < 8; ++same) {
    for (unsigned sa : {0, 1, 2, 127, 128, 254, 255}) {
      auto src = sourceRgb;
      src[3] = static_cast<std::uint8_t>(sa);
      for (unsigned da : {0, 1, 2, 127, 128, 254, 255}) {
        for (unsigned mask = 0; mask <= 255; ++mask) {
          Pixel actual{247, 95, 3, static_cast<std::uint8_t>(da)};
          for (int c = 0; c < 3; ++c)
            if (same & (1U << c))
              actual[c] = src[c];
          Pixel expected = actual, ordinary = actual;
          const float coverage = mask / 255.0F;
          referenceOver(expected.data(), src.data(), coverage);
          sourceOver(ordinary.data(), src.data(), coverage);
          sourceOver(actual.data(), src.data(), coverage, [&](int c) { return decoded[c]; });
          if (actual != expected || ordinary != expected) {
            std::cerr << "sourceOver mismatch at " << same << ' ' << sa << ' ' << da << ' ' << mask << '\n';
            return 1;
          }
          ++checked;
        }
      }
    }
  }
  std::cout << checked << " RGBA inputs, zero mismatches in both paths\n";
}
