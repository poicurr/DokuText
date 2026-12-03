#include "adapter/render/GlyphMaskCopy.hpp"

#include <array>
#include <iostream>
#include <stdexcept>
#include <vector>

namespace {
using doku::text::detail::MaskRect;
using Byte = std::uint8_t;
constexpr std::size_t GUARD = 13;

void check(const FT_Bitmap &source, std::span<const Byte> logical, int width,
           int height, std::int64_t dx, std::int64_t dy) {
  const auto size = static_cast<std::size_t>(width) * height;
  std::vector<Byte> memory(size + 2 * GUARD, 0xa7);
  auto mask = std::span(memory).subspan(GUARD, size);
  std::fill(mask.begin(), mask.end(), 0);
  auto expected = memory;
  MaskRect want{width, height, 0, 0};
  bool overlap = false;
  // Scalar reference in logical top-to-bottom order, independent of pitch and
  // of the renderer's rectangle intersection. Zero samples still occupy bounds.
  for (unsigned y = 0; y < source.rows; ++y) {
    for (unsigned x = 0; x < source.width; ++x) {
      const auto tx = dx + x;
      const auto ty = dy + y;
      if (tx < 0 || tx >= width || ty < 0 || ty >= height)
        continue;
      overlap = true;
      const int mx = static_cast<int>(tx), my = static_cast<int>(ty);
      want.x0 = std::min(want.x0, mx);
      want.y0 = std::min(want.y0, my);
      want.x1 = std::max(want.x1, mx + 1);
      want.y1 = std::max(want.y1, my + 1);
      auto &dst = expected[GUARD + static_cast<std::size_t>(my) * width + mx];
      dst = std::max(dst, logical[y * source.width + x]);
    }
  }
  if (!overlap)
    want = {};

  // An empty intersection has no readable source, even for nonempty dimensions.
  auto bitmap = source;
  if (!overlap)
    bitmap.buffer = nullptr;
  const auto got = doku::text::detail::copyGlyphMask(
      bitmap, dx, dy, {0, 0, width, height}, width, mask);
  if (got.x0 != want.x0 || got.x1 != want.x1 || got.y0 != want.y0 ||
      got.y1 != want.y1 || memory != expected) {
    std::cerr << "source " << bitmap.width << 'x' << bitmap.rows << ", pitch "
              << bitmap.pitch << ", destination " << width << 'x' << height
              << ", offset " << dx << ',' << dy << '\n';
    throw std::runtime_error("mask bytes, guard or bounds mismatch");
  }
}

unsigned exercise(int w, int h, int padding, bool negative) {
  std::vector<Byte> logical(w * h);
  for (std::size_t i = 0; i < logical.size(); ++i)
    logical[i] = static_cast<Byte>(i * 73 + 19); // 16x16 spans every byte once.
  const int pitch = w + padding;
  std::vector<Byte> storage(GUARD, 0xcd);
  for (int row = 0; row < h; ++row) {
    const int logicalRow = negative ? h - 1 - row : row;
    const auto first = logical.begin() + logicalRow * w;
    storage.insert(storage.end(), first, first + w);
    storage.insert(storage.end(), padding, 0xf1);
  }
  storage.insert(storage.end(), GUARD, 0xcd);
  const auto original = storage;
  FT_Bitmap bitmap{};
  bitmap.rows = static_cast<unsigned>(h);
  bitmap.width = static_cast<unsigned>(w);
  bitmap.pitch = negative ? -pitch : pitch;
  bitmap.buffer = logical.empty() ? nullptr : storage.data() + GUARD;
  bitmap.pixel_mode = FT_PIXEL_MODE_GRAY;
  bitmap.num_grays = 256;

  unsigned cases = 0;
  for (int y = -h - 1; y <= 19; ++y)
    for (int x = -w - 1; x <= 20; ++x) {
      check(bitmap, logical, 19, 18, x, y);
      ++cases;
    }
  constexpr std::int64_t FAR = std::int64_t{1} << 32;
  check(bitmap, logical, 19, 18, FAR, 0);
  check(bitmap, logical, 19, 18, 0, -FAR);
  check(bitmap, logical, 0, 18, 0, 0);
  check(bitmap, logical, 19, 0, 0, 0);
  if (storage != original)
    throw std::runtime_error("modified source or its padding");
  return cases + 4;
}
} // namespace

int main() {
  unsigned cases = 0;
  for (auto [w, h] : {std::array{16, 16}, {7, 3}, {1, 9}, {8, 1},
                      {1, 1}, {0, 3}, {4, 0}, {0, 0}})
    for (const int padding : {0, 5})
      for (const bool negative : {false, true})
        cases += exercise(w, h, padding, negative);
  std::cout << cases << " placements, zero mask, bounds, guard or source mismatches\n";
}
