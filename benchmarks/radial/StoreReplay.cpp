// Input records are the four pre-store floats and the production RGBA bytes.
#include "adapter/render/OpaqueRadialEncoder.hpp"
#include <bit>
#include <chrono>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string_view>
#include <vector>

namespace {
using namespace doku::text::detail;
using Pixel = std::array<std::uint8_t, 4>;
using Color = std::array<float, 4>;
using Clock = std::chrono::steady_clock;

Pixel referenceStore(Color color) {
  for (float &c : color)
    c = std::clamp(c, 0.0F, 1.0F);
  if (color[3] <= 1e-6F)
    return {};
  return {srgbChannel(color[0] / color[3]), srgbChannel(color[1] / color[3]),
          srgbChannel(color[2] / color[3]), unitByte(color[3])};
}

struct BinaryEncoder {
  std::array<float, 255> edges;
  explicit BinaryEncoder(unsigned &calls) {
    for (unsigned byte = 1; byte <= edges.size(); ++byte) {
      std::uint32_t lo = 0, hi = std::bit_cast<std::uint32_t>(1.0F);
      while (lo < hi) {
        auto mid = lo + (hi - lo) / 2;
        ++calls;
        if (srgbChannel(std::bit_cast<float>(mid)) < byte)
          lo = mid + 1;
        else
          hi = mid;
      }
      edges[byte - 1] = std::bit_cast<float>(hi);
    }
  }
  std::uint8_t encode(float x) const {
    return static_cast<std::uint8_t>(
        std::upper_bound(edges.begin(), edges.end(), std::clamp(x, 0.0F, 1.0F)) - edges.begin());
  }
};

long long elapsed(Clock::time_point start) {
  return std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - start).count();
}
} // namespace

int main(int argc, char **argv) try {
  if (argc != 3)
    throw std::runtime_error("usage: StoreReplay inputs.bin forward|reverse");
  const bool reverse = std::string_view(argv[2]) == "reverse";
  std::ifstream input(argv[1], std::ios::binary);
  input.exceptions(std::ios::failbit | std::ios::badbit);
  std::vector<Color> colors(10437);
  std::vector<Pixel> expected(colors.size()), output(colors.size());
  for (std::size_t i = 0; i < colors.size(); ++i) {
    input.read(reinterpret_cast<char *>(colors[i].data()), sizeof(Color));
    input.read(reinterpret_cast<char *>(expected[i].data()), sizeof(Pixel));
    if (colors[i][3] != 1.0F || expected[i][3] != 255)
      throw std::runtime_error("expected opaque interpolation");
  }
  if (input.peek() != std::ifstream::traits_type::eof())
    throw std::runtime_error("unexpected input after 10437 colors");
  unsigned calls = 0;
  OpaqueRadialEncoder counted([&](float x) { ++calls; return srgbChannel(x); });
  if (counted.encode(colors.front()[0]) != expected.front()[0])
    throw std::runtime_error("counted table differs from capture");
  for (int i = -3; i < 41; ++i) {
    unsigned binaryCalls = 0;
    auto start = Clock::now();
    OpaqueRadialEncoder encoder;
    auto init = elapsed(start);
    start = Clock::now();
    BinaryEncoder binary(binaryCalls);
    auto binaryInit = elapsed(start);
    auto replay = [&](auto store) {
      auto begin = Clock::now();
      std::transform(colors.begin(), colors.end(), output.begin(), store);
      auto ns = elapsed(begin);
      if (output != expected)
        throw std::runtime_error("store differs from captured bytes");
      return ns;
    };
    auto opaque = [](const auto &map) {
      return [&map](const Color &c) -> Pixel {
        return {map.encode(c[0]), map.encode(c[1]), map.encode(c[2]), 255};
      };
    };
    long long ref, bucket, search;
    if (reverse) {
      bucket = replay(opaque(encoder));
      search = replay(opaque(binary));
      ref = replay(referenceStore);
    } else {
      ref = replay(referenceStore);
      search = replay(opaque(binary));
      bucket = replay(opaque(encoder));
    }
    if (i >= 0)
      std::cout << i << ',' << ref << ',' << search << ',' << bucket << ',' << init
                << ',' << binaryInit << ',' << calls << ',' << binaryCalls << '\n';
  }
} catch (const std::exception &e) {
  std::cerr << e.what() << '\n';
  return 1;
}
