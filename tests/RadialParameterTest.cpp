#include "adapter/render/RadialParameter.hpp"

#include <array>
#include <bit>
#include <cstdint>
#include <iostream>
#include <limits>
#include <stdexcept>

namespace {
using namespace doku::text::detail;

void check(bool matches, const char *message) {
  if (!matches) {
    throw std::runtime_error(message);
  }
}

void checkSelection() {
  FT_PaintRadialGradient gradient{};
  gradient.c0 = gradient.c1 = {630 * 65536L, 360 * 65536L};
  gradient.r1 = 534 * 65536L;
  check(useConcentricRadialSolver(gradient), "expected concentric solver");
  // A single fixed-point unit here disappears when converted to float.
  ++gradient.c1.x;
  check(!useConcentricRadialSolver(gradient), "distinct x centers select general solver");
  gradient.c1 = gradient.c0;
  ++gradient.c1.y;
  check(!useConcentricRadialSolver(gradient), "distinct y centers select general solver");
  gradient.c1 = gradient.c0;
  gradient.r0 = 1;
  check(!useConcentricRadialSolver(gradient), "nonzero start radius selects general solver");
  gradient.r0 = 0;
  gradient.r1 = 0;
  check(!useConcentricRadialSolver(gradient), "zero end radius selects general solver");
  gradient.r1 = -1;
  check(!useConcentricRadialSolver(gradient), "negative end radius selects general solver");
}

void checkParameters(Vec2 center, float radius) {
  const ConcentricRadialSolver solve(center, radius);
  const auto compare = [&](Vec2 point) {
    const auto general = solveRadialParameter(point, center, center, 0.0F, radius);
    const auto dedicated = solve(point);
    check(general.has_value() == dedicated.has_value(), "radial validity mismatch");
    if (general) {
      check(std::bit_cast<std::uint32_t>(*general) ==
                std::bit_cast<std::uint32_t>(*dedicated),
            "radial parameter bits differ");
    }
  };
  check(!solve(center), "the center has no valid solution");
  compare(center);
  constexpr float infinity = std::numeric_limits<float>::infinity();
  for (float factor : {0.0F, 0.15F, 0.42F, 0.5F, 0.68F, 0.85F, 1.0F, 2.0F}) {
    const float distance = factor * radius;
    for (float offset : {std::nextafter(distance, -infinity), distance,
                         std::nextafter(distance, infinity)}) {
      for (Vec2 point : std::array{
               Vec2{center.x + offset, center.y},
               Vec2{center.x, center.y - offset},
               Vec2{center.x + 0.6F * offset, center.y + 0.8F * offset}}) {
        compare(point);
      }
    }
  }
  compare({std::nextafter(center.x, infinity), center.y});
  compare({center.x, std::nextafter(center.y, -infinity)});
}
} // namespace

int main() try {
  checkSelection();
  for (Vec2 center : std::array{Vec2{}, Vec2{630, 360}, Vec2{-250.25F, 300.5F}}) {
    for (float radius : {1.0F / 65536.0F, 1.0F, 240.0F, 534.0F, 32767.0F}) {
      checkParameters(center, radius);
    }
  }
} catch (const std::exception &e) {
  std::cerr << e.what() << '\n';
  return 1;
}
