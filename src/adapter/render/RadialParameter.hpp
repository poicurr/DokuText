#pragma once

#include <algorithm>
#include <cmath>
#include <optional>

#include <ft2build.h>
#include FT_FREETYPE_H
#include FT_COLOR_H

namespace doku::text::detail {

struct Vec2 {
  float x = 0.0F;
  float y = 0.0F;
};

[[nodiscard]] inline Vec2 subtract(Vec2 a, Vec2 b) { return {a.x - b.x, a.y - b.y}; }

[[nodiscard]] inline std::optional<float>
solveRadialParameter(Vec2 point, Vec2 c0, Vec2 c1, float r0, float r1) {
  const Vec2 g = subtract(c1, c0);
  const Vec2 q = subtract(point, c0);
  const double dr = static_cast<double>(r1) - r0;
  const auto product = [](Vec2 x, Vec2 y) {
    return static_cast<double>(x.x) * y.x + static_cast<double>(x.y) * y.y;
  };
  const double a = product(g, g) - dr * dr;
  const double b = -2.0 * (product(q, g) + r0 * dr);
  const double c = product(q, q) - static_cast<double>(r0) * r0;
  const auto valid = [&](double t) -> std::optional<float> {
    if (r0 + t * dr > 0.0) {
      return static_cast<float>(t);
    }
    return std::nullopt;
  };
  if (a == 0.0) {
    return b == 0.0 ? std::nullopt : valid(-c / b);
  }
  const double discriminant = b * b - 4.0 * a * c;
  if (discriminant < 0.0) {
    return std::nullopt;
  }
  const double root = -0.5 * (b + std::copysign(std::sqrt(discriminant), b));
  if (root == 0.0) {
    return valid(0.0);
  }
  const double first = root / a;
  const double second = c / root;
  if (auto t = valid(std::max(first, second))) {
    return t;
  }
  return valid(std::min(first, second));
}

[[nodiscard]] inline bool useConcentricRadialSolver(
    const FT_PaintRadialGradient &gradient) {
  return gradient.c0.x == gradient.c1.x && gradient.c0.y == gradient.c1.y &&
         gradient.r0 == 0 && gradient.r1 > 0;
}

class ConcentricRadialSolver {
public:
  ConcentricRadialSolver(Vec2 center, float radius)
      : m_center(center), m_quadratic(-static_cast<double>(radius) * radius) {}

  [[nodiscard]] std::optional<float> operator()(Vec2 point) const {
    const Vec2 q = subtract(point, m_center);
    const double c =
        static_cast<double>(q.x) * q.x + static_cast<double>(q.y) * q.y;
    if (c == 0.0) {
      return std::nullopt;
    }
    // For b = -0, c/root is the positive root of the unchanged quadratic.
    const double root = 0.5 * std::sqrt(0.0 - 4.0 * m_quadratic * c);
    return static_cast<float>(c / root);
  }

private:
  Vec2 m_center;
  double m_quadratic;
};

} // namespace doku::text::detail
