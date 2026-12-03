#include "adapter/render/OpaqueRadialEncoder.hpp"

#include <bit>
#include <iostream>
#include <limits>
#include <stdexcept>

using namespace doku::text::detail;

int main() try {
  const OpaqueRadialEncoder encoder;
  auto check = [&](float x) {
    const auto expected = srgbChannel(std::clamp(x, 0.0F, 1.0F));
    if (encoder.encode(x) != expected) {
      std::cerr << "input bits " << std::hex << std::bit_cast<std::uint32_t>(x)
                << ", expected " << +expected << ", got " << +encoder.encode(x) << '\n';
      throw std::runtime_error("opaque radial byte mismatch");
    }
  };
  constexpr auto one = std::bit_cast<std::uint32_t>(1.0F);
  // Locate each transition independently, using only the unchanged reference.
  for (unsigned byte = 1; byte <= 255; ++byte) {
    std::uint32_t lo = 0, hi = one;
    while (lo < hi) {
      const auto mid = lo + (hi - lo) / 2;
      if (srgbChannel(std::bit_cast<float>(mid)) < byte)
        lo = mid + 1;
      else
        hi = mid;
    }
    if (srgbChannel(std::bit_cast<float>(lo - 1)) != byte - 1 ||
        srgbChannel(std::bit_cast<float>(lo)) != byte)
      throw std::runtime_error("reference transition");
    for (auto bits = lo - 16; bits <= lo + 16; ++bits)
      check(std::bit_cast<float>(bits));
  }
  using Limits = std::numeric_limits<float>;
  for (float x : {-Limits::max(), -1.0F, -Limits::min(), -Limits::denorm_min(),
                  -0.0F, 0.0F, Limits::denorm_min(), Limits::min(),
                  std::nextafter(1.0F, 0.0F), 1.0F, std::nextafter(1.0F, 2.0F),
                  2.0F, Limits::max()})
    check(x);
  for (unsigned i = 0; i < 256; ++i) {
    float a = linearChannel(static_cast<std::uint8_t>(i));
    check(a);
    for (unsigned j = 0; j < 256; ++j) {
      float b = linearChannel(static_cast<std::uint8_t>(j));
      for (float t : {0.01F, 0.25F, 0.5F, 0.75F, 0.99F})
        check(std::lerp(a, b, t));
    }
  }
  // The low segment is a composition of monotone rounded operations. For the
  // CRT pow segment check every binary32 input, including the branch join.
  constexpr auto first = std::bit_cast<std::uint32_t>(0.0031308F) - 16;
  for (auto bits = first; bits <= one; ++bits)
    check(std::bit_cast<float>(bits));
  std::cout << "255 transitions +/-16 ULP, " << one - first + 1
            << " consecutive inputs including the nonlinear segment; zero mismatches\n";
} catch (const std::exception &e) {
  std::cerr << e.what() << '\n';
  return 1;
}
