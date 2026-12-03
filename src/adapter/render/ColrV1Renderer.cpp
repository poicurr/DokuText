#include "ColrV1Renderer.hpp"
#include "OpaqueRadialEncoder.hpp"
#include "core/RasterProfile.hpp"
#include "core/ir/ColorMath.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <iomanip>
#include <iostream>
#include <limits>
#include <memory>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#include FT_COLOR_H
#include FT_OUTLINE_H

namespace {
using doku::text::detail::linearChannel;
using doku::text::detail::srgbChannel;

constexpr int kMaxRecursionDepth = 8;
constexpr float kPi = 3.14159265358979323846F;

struct Bounds {
  int minX = 0;
  int maxX = 0;
  int minY = 0;
  int maxY = 0;
};

struct AffineTransform {
  float xx = 1.0F;
  float xy = 0.0F;
  float yx = 0.0F;
  float yy = 1.0F;
  float dx = 0.0F;
  float dy = 0.0F;
};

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

struct AlphaMask {
  int width = 0;
  int height = 0;
  MaskRect bounds; // All coverage outside this rectangle is zero.
  std::vector<uint8_t> data;
};

struct Vec2 {
  float x = 0.0F;
  float y = 0.0F;
};

struct PremulRgba {
  float r = 0.0F;
  float g = 0.0F;
  float b = 0.0F;
  float a = 0.0F;
};

struct GradientStop {
  float offset = 0.0F;
  std::array<uint8_t, 4> color{};
  PremulRgba linear;
};

[[nodiscard]] int roundFrom26Dot6(FT_Pos value) {
  return static_cast<int>(std::lround(static_cast<double>(value) / 64.0));
}

[[nodiscard]] int floorFrom26Dot6(FT_Pos value) {
  return static_cast<int>(std::floor(static_cast<double>(value) / 64.0));
}

[[nodiscard]] int ceilFrom26Dot6(FT_Pos value) {
  return static_cast<int>(std::ceil(static_cast<double>(value) / 64.0));
}

[[nodiscard]] float fixed16Dot16ToFloat(FT_Fixed value) {
  return static_cast<float>(value) / 65536.0F;
}

[[nodiscard]] float fixed2Dot14ToFloat(FT_F2Dot14 value) {
  return static_cast<float>(value) / 16384.0F;
}

[[nodiscard]] AffineTransform identityTransform() { return {}; }

[[nodiscard]] AffineTransform compose(const AffineTransform &parent,
                                      const AffineTransform &child) {
  AffineTransform result;
  result.xx = parent.xx * child.xx + parent.xy * child.yx;
  result.xy = parent.xx * child.xy + parent.xy * child.yy;
  result.yx = parent.yx * child.xx + parent.yy * child.yx;
  result.yy = parent.yx * child.xy + parent.yy * child.yy;
  result.dx = parent.xx * child.dx + parent.xy * child.dy + parent.dx;
  result.dy = parent.yx * child.dx + parent.yy * child.dy + parent.dy;
  return result;
}

[[nodiscard]] AffineTransform translateTransform(float dx, float dy) {
  AffineTransform transform;
  transform.dx = dx;
  transform.dy = dy;
  return transform;
}

[[nodiscard]] AffineTransform scaleTransform(float sx, float sy, float cx,
                                             float cy) {
  AffineTransform transform;
  transform.xx = sx;
  transform.yy = sy;
  transform.dx = cx - sx * cx;
  transform.dy = cy - sy * cy;
  return transform;
}

[[nodiscard]] AffineTransform rotateTransform(float angleRadians, float cx,
                                              float cy) {
  const float s = std::sin(angleRadians);
  const float c = std::cos(angleRadians);
  AffineTransform transform;
  transform.xx = c;
  transform.xy = -s;
  transform.yx = s;
  transform.yy = c;
  transform.dx = cx - c * cx + s * cy;
  transform.dy = cy - s * cx - c * cy;
  return transform;
}

[[nodiscard]] AffineTransform
skewTransform(float xAngleRadians, float yAngleRadians, float cx, float cy) {
  const float tanX = std::tan(xAngleRadians);
  const float tanY = std::tan(yAngleRadians);
  AffineTransform transform;
  transform.xx = 1.0F;
  transform.xy = -tanX;
  transform.yx = tanY;
  transform.dx = tanX * cy;
  transform.dy = -tanY * cx;
  return transform;
}

[[nodiscard]] FT_Matrix toFTMatrix(const AffineTransform &transform) {
  FT_Matrix matrix;
  matrix.xx = static_cast<FT_Fixed>(transform.xx * 65536.0F);
  matrix.xy = static_cast<FT_Fixed>(transform.xy * 65536.0F);
  matrix.yx = static_cast<FT_Fixed>(transform.yx * 65536.0F);
  matrix.yy = static_cast<FT_Fixed>(transform.yy * 65536.0F);
  return matrix;
}

[[nodiscard]] FT_Vector toFTVector(const AffineTransform &transform) {
  FT_Vector vector;
  vector.x = static_cast<FT_Pos>(std::lround(transform.dx * 64.0F));
  vector.y = static_cast<FT_Pos>(std::lround(transform.dy * 64.0F));
  return vector;
}

[[nodiscard]] AffineTransform invert(const AffineTransform &transform) {
  const float det = transform.xx * transform.yy - transform.xy * transform.yx;
  if (std::fabs(det) <= 1e-8F) {
    return identityTransform();
  }
  const float invDet = 1.0F / det;
  AffineTransform result;
  result.xx = transform.yy * invDet;
  result.xy = -transform.xy * invDet;
  result.yx = -transform.yx * invDet;
  result.yy = transform.xx * invDet;
  result.dx = -(result.xx * transform.dx + result.xy * transform.dy);
  result.dy = -(result.yx * transform.dx + result.yy * transform.dy);
  return result;
}

[[nodiscard]] Vec2 apply(const AffineTransform &transform, Vec2 point) {
  Vec2 result;
  result.x = transform.xx * point.x + transform.xy * point.y + transform.dx;
  result.y = transform.yx * point.x + transform.yy * point.y + transform.dy;
  return result;
}

[[nodiscard]] float dot(Vec2 a, Vec2 b) { return a.x * b.x + a.y * b.y; }

[[nodiscard]] float lengthSquared(Vec2 value) { return dot(value, value); }

[[nodiscard]] Vec2 subtract(Vec2 a, Vec2 b) { return {a.x - b.x, a.y - b.y}; }

[[nodiscard]] float cross(Vec2 a, Vec2 b) { return a.x * b.y - a.y * b.x; }

struct FloatRgb {
  float r = 0.0F;
  float g = 0.0F;
  float b = 0.0F;
};

[[nodiscard]] Vec2 pixelToDevice(int x, int y, const Bounds &bounds) {
  const float deviceX =
      static_cast<float>(bounds.minX) + static_cast<float>(x) + 0.5F;
  const float deviceY =
      static_cast<float>(bounds.maxY) - (static_cast<float>(y) + 0.5F);
  return {deviceX, deviceY};
}

[[nodiscard]] PremulRgba toPremul(const uint8_t *rgba) {
  const float alpha = static_cast<float>(rgba[3]) / 255.0F;
  return {linearChannel(rgba[0]) * alpha, linearChannel(rgba[1]) * alpha,
          linearChannel(rgba[2]) * alpha, alpha};
}

[[nodiscard]] PremulRgba clampPremul(PremulRgba color) {
  color.r = std::clamp(color.r, 0.0F, 1.0F);
  color.g = std::clamp(color.g, 0.0F, 1.0F);
  color.b = std::clamp(color.b, 0.0F, 1.0F);
  color.a = std::clamp(color.a, 0.0F, 1.0F);
  return color;
}

void storePremul(uint8_t *dst, PremulRgba color) {
  color = clampPremul(color);
  if (color.a <= 1e-6F) {
    dst[0] = dst[1] = dst[2] = dst[3] = 0U;
    return;
  }
  dst[0] = srgbChannel(color.r / color.a);
  dst[1] = srgbChannel(color.g / color.a);
  dst[2] = srgbChannel(color.b / color.a);
  dst[3] =
      static_cast<uint8_t>(std::clamp(color.a, 0.0F, 1.0F) * 255.0F + 0.5F);
}

[[nodiscard]] PremulRgba composePremul(PremulRgba src, PremulRgba dst,
                                       FT_Composite_Mode mode) {
  const auto luminance = [](FloatRgb color) {
    return 0.3F * color.r + 0.59F * color.g + 0.11F * color.b;
  };
  const auto clipColor = [&](FloatRgb color) {
    const float lum = luminance(color);
    const float minValue = std::min({color.r, color.g, color.b});
    const float maxValue = std::max({color.r, color.g, color.b});
    if (minValue < 0.0F) {
      color.r = lum + (color.r - lum) * lum / (lum - minValue);
      color.g = lum + (color.g - lum) * lum / (lum - minValue);
      color.b = lum + (color.b - lum) * lum / (lum - minValue);
    }
    if (maxValue > 1.0F) {
      color.r = lum + (color.r - lum) * (1.0F - lum) / (maxValue - lum);
      color.g = lum + (color.g - lum) * (1.0F - lum) / (maxValue - lum);
      color.b = lum + (color.b - lum) * (1.0F - lum) / (maxValue - lum);
    }
    color.r = std::clamp(color.r, 0.0F, 1.0F);
    color.g = std::clamp(color.g, 0.0F, 1.0F);
    color.b = std::clamp(color.b, 0.0F, 1.0F);
    return color;
  };
  const auto saturation = [](FloatRgb color) {
    return std::max({color.r, color.g, color.b}) -
           std::min({color.r, color.g, color.b});
  };
  const auto setLuminance = [&](FloatRgb color, float targetLuminance) {
    const float delta = targetLuminance - luminance(color);
    color.r += delta;
    color.g += delta;
    color.b += delta;
    return clipColor(color);
  };
  const auto setSaturation = [](FloatRgb color, float targetSaturation) {
    float *components[3] = {&color.r, &color.g, &color.b};
    std::sort(std::begin(components), std::end(components),
              [](const float *lhs, const float *rhs) { return *lhs < *rhs; });
    float &minComponent = *components[0];
    float &midComponent = *components[1];
    float &maxComponent = *components[2];
    if (maxComponent > minComponent) {
      midComponent = ((midComponent - minComponent) * targetSaturation) /
                     (maxComponent - minComponent);
      maxComponent = targetSaturation;
    } else {
      midComponent = 0.0F;
      maxComponent = 0.0F;
    }
    minComponent = 0.0F;
    return color;
  };
  const auto unpremul = [](float component, float alpha) {
    if (alpha <= 1e-6F) {
      return 0.0F;
    }
    return std::clamp(component / alpha, 0.0F, 1.0F);
  };
  const auto overlay = [](float backdrop, float source) {
    if (backdrop <= 0.5F) {
      return 2.0F * backdrop * source;
    }
    return 1.0F - 2.0F * (1.0F - backdrop) * (1.0F - source);
  };
  const auto hardLight = [&overlay](float backdrop, float source) {
    return overlay(source, backdrop);
  };
  const auto colorDodge = [](float backdrop, float source) {
    if (backdrop <= 1e-6F) {
      return 0.0F;
    }
    if (source >= 1.0F - 1e-6F) {
      return 1.0F;
    }
    return std::min(1.0F, backdrop / (1.0F - source));
  };
  const auto colorBurn = [](float backdrop, float source) {
    if (backdrop >= 1.0F - 1e-6F) {
      return 1.0F;
    }
    if (source <= 1e-6F) {
      return 0.0F;
    }
    return 1.0F - std::min(1.0F, (1.0F - backdrop) / source);
  };
  const auto softLight = [](float backdrop, float source) {
    if (source <= 0.5F) {
      return backdrop - (1.0F - 2.0F * source) * backdrop * (1.0F - backdrop);
    }
    const auto d = [](float value) {
      if (value <= 0.25F) {
        return ((16.0F * value - 12.0F) * value + 4.0F) * value;
      }
      return std::sqrt(value);
    };
    return backdrop + (2.0F * source - 1.0F) * (d(backdrop) - backdrop);
  };
  const auto blendSeparable = [&](auto blendChannel) {
    const float srcR = unpremul(src.r, src.a);
    const float srcG = unpremul(src.g, src.a);
    const float srcB = unpremul(src.b, src.a);
    const float dstR = unpremul(dst.r, dst.a);
    const float dstG = unpremul(dst.g, dst.a);
    const float dstB = unpremul(dst.b, dst.a);
    return PremulRgba{src.r * (1.0F - dst.a) + dst.r * (1.0F - src.a) +
                          src.a * dst.a * blendChannel(dstR, srcR),
                      src.g * (1.0F - dst.a) + dst.g * (1.0F - src.a) +
                          src.a * dst.a * blendChannel(dstG, srcG),
                      src.b * (1.0F - dst.a) + dst.b * (1.0F - src.a) +
                          src.a * dst.a * blendChannel(dstB, srcB),
                      src.a + dst.a - src.a * dst.a};
  };
  const auto blendNonSeparable = [&](auto blendColor) {
    const FloatRgb source{unpremul(src.r, src.a), unpremul(src.g, src.a),
                          unpremul(src.b, src.a)};
    const FloatRgb backdrop{unpremul(dst.r, dst.a), unpremul(dst.g, dst.a),
                            unpremul(dst.b, dst.a)};
    const FloatRgb blended = blendColor(backdrop, source);
    return PremulRgba{src.r * (1.0F - dst.a) + dst.r * (1.0F - src.a) +
                          src.a * dst.a * blended.r,
                      src.g * (1.0F - dst.a) + dst.g * (1.0F - src.a) +
                          src.a * dst.a * blended.g,
                      src.b * (1.0F - dst.a) + dst.b * (1.0F - src.a) +
                          src.a * dst.a * blended.b,
                      src.a + dst.a - src.a * dst.a};
  };
  switch (mode) {
    case FT_COLR_COMPOSITE_CLEAR:
      return {};
    case FT_COLR_COMPOSITE_SRC:
      return src;
    case FT_COLR_COMPOSITE_DEST:
      return dst;
    case FT_COLR_COMPOSITE_SRC_OVER:
      return {src.r + dst.r * (1.0F - src.a), src.g + dst.g * (1.0F - src.a),
              src.b + dst.b * (1.0F - src.a), src.a + dst.a * (1.0F - src.a)};
    case FT_COLR_COMPOSITE_DEST_OVER:
      return {dst.r + src.r * (1.0F - dst.a), dst.g + src.g * (1.0F - dst.a),
              dst.b + src.b * (1.0F - dst.a), dst.a + src.a * (1.0F - dst.a)};
    case FT_COLR_COMPOSITE_SRC_IN:
      return {src.r * dst.a, src.g * dst.a, src.b * dst.a, src.a * dst.a};
    case FT_COLR_COMPOSITE_DEST_IN:
      return {dst.r * src.a, dst.g * src.a, dst.b * src.a, dst.a * src.a};
    case FT_COLR_COMPOSITE_SRC_OUT:
      return {src.r * (1.0F - dst.a), src.g * (1.0F - dst.a),
              src.b * (1.0F - dst.a), src.a * (1.0F - dst.a)};
    case FT_COLR_COMPOSITE_DEST_OUT:
      return {dst.r * (1.0F - src.a), dst.g * (1.0F - src.a),
              dst.b * (1.0F - src.a), dst.a * (1.0F - src.a)};
    case FT_COLR_COMPOSITE_SRC_ATOP:
      return {src.r * dst.a + dst.r * (1.0F - src.a),
              src.g * dst.a + dst.g * (1.0F - src.a),
              src.b * dst.a + dst.b * (1.0F - src.a), dst.a};
    case FT_COLR_COMPOSITE_DEST_ATOP:
      return {dst.r * src.a + src.r * (1.0F - dst.a),
              dst.g * src.a + src.g * (1.0F - dst.a),
              dst.b * src.a + src.b * (1.0F - dst.a), src.a};
    case FT_COLR_COMPOSITE_XOR:
      return {src.r * (1.0F - dst.a) + dst.r * (1.0F - src.a),
              src.g * (1.0F - dst.a) + dst.g * (1.0F - src.a),
              src.b * (1.0F - dst.a) + dst.b * (1.0F - src.a),
              src.a * (1.0F - dst.a) + dst.a * (1.0F - src.a)};
    case FT_COLR_COMPOSITE_PLUS:
      return {std::min(1.0F, src.r + dst.r), std::min(1.0F, src.g + dst.g),
              std::min(1.0F, src.b + dst.b), std::min(1.0F, src.a + dst.a)};
    case FT_COLR_COMPOSITE_SCREEN:
      return blendSeparable([](float backdrop, float source) {
        return backdrop + source - backdrop * source;
      });
    case FT_COLR_COMPOSITE_OVERLAY:
      return blendSeparable(overlay);
    case FT_COLR_COMPOSITE_DARKEN:
      return blendSeparable([](float backdrop, float source) {
        return std::min(backdrop, source);
      });
    case FT_COLR_COMPOSITE_LIGHTEN:
      return blendSeparable([](float backdrop, float source) {
        return std::max(backdrop, source);
      });
    case FT_COLR_COMPOSITE_COLOR_DODGE:
      return blendSeparable(colorDodge);
    case FT_COLR_COMPOSITE_COLOR_BURN:
      return blendSeparable(colorBurn);
    case FT_COLR_COMPOSITE_HARD_LIGHT:
      return blendSeparable(hardLight);
    case FT_COLR_COMPOSITE_SOFT_LIGHT:
      return blendSeparable(softLight);
    case FT_COLR_COMPOSITE_DIFFERENCE:
      return blendSeparable([](float backdrop, float source) {
        return std::fabs(backdrop - source);
      });
    case FT_COLR_COMPOSITE_EXCLUSION:
      return blendSeparable([](float backdrop, float source) {
        return backdrop + source - 2.0F * backdrop * source;
      });
    case FT_COLR_COMPOSITE_MULTIPLY:
      return blendSeparable(
          [](float backdrop, float source) { return backdrop * source; });
    case FT_COLR_COMPOSITE_HSL_HUE:
      return blendNonSeparable([&](FloatRgb backdrop, FloatRgb source) {
        return setLuminance(setSaturation(source, saturation(backdrop)),
                            luminance(backdrop));
      });
    case FT_COLR_COMPOSITE_HSL_SATURATION:
      return blendNonSeparable([&](FloatRgb backdrop, FloatRgb source) {
        return setLuminance(setSaturation(backdrop, saturation(source)),
                            luminance(backdrop));
      });
    case FT_COLR_COMPOSITE_HSL_COLOR:
      return blendNonSeparable([&](FloatRgb backdrop, FloatRgb source) {
        return setLuminance(source, luminance(backdrop));
      });
    case FT_COLR_COMPOSITE_HSL_LUMINOSITY:
      return blendNonSeparable([&](FloatRgb backdrop, FloatRgb source) {
        return setLuminance(backdrop, luminance(source));
      });
    default:
      throw std::runtime_error("未対応のCOLRv1コンポジットモードです");
  }
}

[[nodiscard]] std::array<uint8_t, 4>
resolveColor(const ColorPalette &palette, const FT_ColorIndex &colorIndex) {
  std::array<uint8_t, 4> color{};
  if (colorIndex.palette_index == 0xFFFF) {
    color = palette.m_foregroundColor;
  } else if (colorIndex.palette_index < palette.m_colors.size()) {
    color = palette.m_colors[colorIndex.palette_index];
  } else {
    throw std::runtime_error("カラーパレットインデックスが範囲外です");
  }
  const float alphaFactor =
      std::clamp(fixed2Dot14ToFloat(colorIndex.alpha), 0.0F, 1.0F);
  const float baseAlpha = static_cast<float>(color[3]) / 255.0F;
  color[3] = static_cast<uint8_t>(
      std::clamp(baseAlpha * alphaFactor, 0.0F, 1.0F) * 255.0F + 0.5F);
  return color;
}

[[nodiscard]] AlphaMask makeFullMask(int width, int height, uint8_t value) {
  AlphaMask mask;
  mask.width = width;
  mask.height = height;
  mask.bounds = {0, 0, width, height};
  mask.data.assign(static_cast<std::size_t>(width) *
                       static_cast<std::size_t>(height),
                   value);
  return mask;
}

[[nodiscard]] const uint8_t *bitmapRow(const FT_Bitmap &bitmap, int y) {
  if (bitmap.pitch >= 0) {
    return bitmap.buffer +
           static_cast<std::size_t>(y) * static_cast<std::size_t>(bitmap.pitch);
  }
  const int invertedRow = static_cast<int>(bitmap.rows) - 1 - y;
  return bitmap.buffer + static_cast<std::size_t>(invertedRow) *
                             static_cast<std::size_t>(-bitmap.pitch);
}

[[nodiscard]] std::vector<GradientStop>
collectGradientStops(FT_Face face, const FT_ColorLine &colorLine,
                     const ColorPalette &palette) {
  std::vector<GradientStop> stops;
  FT_ColorStopIterator iterator = colorLine.color_stop_iterator;
  FT_ColorStop stop{};
  while (FT_Get_Colorline_Stops(face, &stop, &iterator)) {
    GradientStop gradientStop;
    gradientStop.offset = static_cast<float>(stop.stop_offset) / 65536.0F;
    gradientStop.color = resolveColor(palette, stop.color);
    gradientStop.linear = toPremul(gradientStop.color.data());
    stops.push_back(gradientStop);
  }
  std::stable_sort(stops.begin(), stops.end(),
                   [](const GradientStop &lhs, const GradientStop &rhs) {
                     return lhs.offset < rhs.offset;
                   });
  return stops;
}

[[nodiscard]] float applyExtend(float value, float minOffset, float maxOffset,
                                FT_PaintExtend extend) {
  const float length = maxOffset - minOffset;
  if (length <= 1e-6F) {
    return minOffset;
  }
  switch (extend) {
    case FT_COLR_PAINT_EXTEND_PAD:
      return std::clamp(value, minOffset, maxOffset);
    case FT_COLR_PAINT_EXTEND_REPEAT: {
      float wrapped = std::fmod(value - minOffset, length);
      if (wrapped < 0.0F) {
        wrapped += length;
      }
      if (wrapped == 0.0F && value > maxOffset) {
        return maxOffset;
      }
      return minOffset + wrapped;
    }
    case FT_COLR_PAINT_EXTEND_REFLECT: {
      const float period = length * 2.0F;
      float wrapped = std::fmod(value - minOffset, period);
      if (wrapped < 0.0F) {
        wrapped += period;
      }
      if (wrapped > length) {
        wrapped = period - wrapped;
      }
      return minOffset + wrapped;
    }
    default:
      return value;
  }
}

template <bool radial = false>
[[nodiscard]] std::array<uint8_t, 4>
sampleColorLine(float value, const std::vector<GradientStop> &stops,
                FT_PaintExtend extend) {
  if (stops.empty()) {
    return {0U, 0U, 0U, 0U};
  }
  const float minOffset = stops.front().offset;
  const float maxOffset = stops.back().offset;
  if (minOffset == maxOffset) {
    if (stops.size() > 1 && extend != FT_COLR_PAINT_EXTEND_PAD) {
      return {};
    }
    return value < minOffset ? stops.front().color : stops.back().color;
  }
  if (value < minOffset || value > maxOffset) {
    if (extend == FT_COLR_PAINT_EXTEND_PAD) {
      return value < minOffset ? stops.front().color : stops.back().color;
    }
    value = applyExtend(value, minOffset, maxOffset, extend);
  }
  if (value >= stops.back().offset) {
    return stops.back().color;
  }
  auto upper = std::upper_bound(
      stops.begin(), stops.end(), value,
      [](float lhs, const GradientStop &rhs) { return lhs < rhs.offset; });
  const GradientStop &stopB = *upper;
  const GradientStop &stopA = *(upper - 1);
  const float span = stopB.offset - stopA.offset;
  if (span <= 1e-6F) {
    return stopB.color;
  }
  const float factor = (value - stopA.offset) / span;
  std::array<uint8_t, 4> result{};
  const auto &a = stopA.linear;
  const auto &b = stopB.linear;
  const float red = std::lerp(a.r, b.r, factor);
  const float green = std::lerp(a.g, b.g, factor);
  const float blue = std::lerp(a.b, b.b, factor);
  if constexpr (radial) {
    RASTER_RECORD(RadialInterpolated, calls, 1);
    if (stopA.color[3] == 255 && stopB.color[3] == 255) {
      RASTER_RECORD(RadialOpaque, calls, 1);
      static const doku::text::detail::OpaqueRadialEncoder encoder;
      return {encoder.encode(red), encoder.encode(green), encoder.encode(blue), 255};
    }
  }
  storePremul(result.data(), {red, green, blue, std::lerp(a.a, b.a, factor)});
  return result;
}

[[nodiscard]] std::optional<float>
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

[[nodiscard]] float normalizeAngle(float angle) {
  const float twoPi = 2.0F * kPi;
  float normalized = std::fmod(angle, twoPi);
  if (normalized < 0.0F) {
    normalized += twoPi;
  }
  return normalized;
}

[[nodiscard]] Bounds clipBounds(const FT_ClipBox &box) {
  const auto xs = {box.bottom_left.x, box.top_left.x, box.top_right.x,
                   box.bottom_right.x};
  const auto ys = {box.bottom_left.y, box.top_left.y, box.top_right.y,
                   box.bottom_right.y};
  return {floorFrom26Dot6(std::min(xs)), ceilFrom26Dot6(std::max(xs)),
          floorFrom26Dot6(std::min(ys)), ceilFrom26Dot6(std::max(ys))};
}

// A missing bound represents an unbounded paint. An empty box paints no pixels.
using PaintBounds = std::optional<Bounds>;

PaintBounds unionBounds(PaintBounds a, PaintBounds b) {
  if (!a || !b) {
    return std::nullopt;
  }
  if (a->minX >= a->maxX || a->minY >= a->maxY) {
    return b;
  }
  if (b->minX >= b->maxX || b->minY >= b->maxY) {
    return a;
  }
  return Bounds{std::min(a->minX, b->minX), std::max(a->maxX, b->maxX),
                std::min(a->minY, b->minY), std::max(a->maxY, b->maxY)};
}

PaintBounds compositeBounds(FT_Composite_Mode mode, PaintBounds src,
                            PaintBounds dst) {
  switch (mode) {
    case FT_COLR_COMPOSITE_CLEAR:
      return Bounds{};
    case FT_COLR_COMPOSITE_SRC:
    case FT_COLR_COMPOSITE_SRC_OUT:
      return src;
    case FT_COLR_COMPOSITE_DEST:
    case FT_COLR_COMPOSITE_DEST_OUT:
      return dst;
    case FT_COLR_COMPOSITE_SRC_IN:
    case FT_COLR_COMPOSITE_DEST_IN:
      if (!src) {
        return dst;
      }
      if (!dst) {
        return src;
      }
      return Bounds{
          std::max(src->minX, dst->minX), std::min(src->maxX, dst->maxX),
          std::max(src->minY, dst->minY), std::min(src->maxY, dst->maxY)};
    default:
      return unionBounds(src, dst);
  }
}

[[nodiscard]] const char *paintFormatName(FT_PaintFormat format) {
  switch (format) {
    case FT_COLR_PAINTFORMAT_COLR_LAYERS:
      return "ColrLayers";
    case FT_COLR_PAINTFORMAT_SOLID:
      return "Solid";
    case FT_COLR_PAINTFORMAT_LINEAR_GRADIENT:
      return "LinearGradient";
    case FT_COLR_PAINTFORMAT_RADIAL_GRADIENT:
      return "RadialGradient";
    case FT_COLR_PAINTFORMAT_SWEEP_GRADIENT:
      return "SweepGradient";
    case FT_COLR_PAINTFORMAT_GLYPH:
      return "Glyph";
    case FT_COLR_PAINTFORMAT_COLR_GLYPH:
      return "ColrGlyph";
    case FT_COLR_PAINTFORMAT_TRANSFORM:
      return "Transform";
    case FT_COLR_PAINTFORMAT_TRANSLATE:
      return "Translate";
    case FT_COLR_PAINTFORMAT_SCALE:
      return "Scale";
    case FT_COLR_PAINTFORMAT_ROTATE:
      return "Rotate";
    case FT_COLR_PAINTFORMAT_SKEW:
      return "Skew";
    case FT_COLR_PAINTFORMAT_COMPOSITE:
      return "Composite";
    default:
      return "Unknown";
  }
}

[[nodiscard]] const char *compositeModeName(FT_Composite_Mode mode) {
  switch (mode) {
    case FT_COLR_COMPOSITE_CLEAR:
      return "CLEAR";
    case FT_COLR_COMPOSITE_SRC:
      return "SRC";
    case FT_COLR_COMPOSITE_DEST:
      return "DEST";
    case FT_COLR_COMPOSITE_SRC_OVER:
      return "SRC_OVER";
    case FT_COLR_COMPOSITE_DEST_OVER:
      return "DEST_OVER";
    case FT_COLR_COMPOSITE_SRC_IN:
      return "SRC_IN";
    case FT_COLR_COMPOSITE_DEST_IN:
      return "DEST_IN";
    case FT_COLR_COMPOSITE_SRC_OUT:
      return "SRC_OUT";
    case FT_COLR_COMPOSITE_DEST_OUT:
      return "DEST_OUT";
    case FT_COLR_COMPOSITE_SRC_ATOP:
      return "SRC_ATOP";
    case FT_COLR_COMPOSITE_DEST_ATOP:
      return "DEST_ATOP";
    case FT_COLR_COMPOSITE_XOR:
      return "XOR";
    case FT_COLR_COMPOSITE_PLUS:
      return "PLUS";
    case FT_COLR_COMPOSITE_SCREEN:
      return "SCREEN";
    case FT_COLR_COMPOSITE_OVERLAY:
      return "OVERLAY";
    case FT_COLR_COMPOSITE_DARKEN:
      return "DARKEN";
    case FT_COLR_COMPOSITE_LIGHTEN:
      return "LIGHTEN";
    case FT_COLR_COMPOSITE_COLOR_DODGE:
      return "COLOR_DODGE";
    case FT_COLR_COMPOSITE_COLOR_BURN:
      return "COLOR_BURN";
    case FT_COLR_COMPOSITE_HARD_LIGHT:
      return "HARD_LIGHT";
    case FT_COLR_COMPOSITE_SOFT_LIGHT:
      return "SOFT_LIGHT";
    case FT_COLR_COMPOSITE_DIFFERENCE:
      return "DIFFERENCE";
    case FT_COLR_COMPOSITE_EXCLUSION:
      return "EXCLUSION";
    case FT_COLR_COMPOSITE_MULTIPLY:
      return "MULTIPLY";
    case FT_COLR_COMPOSITE_HSL_HUE:
      return "HSL_HUE";
    case FT_COLR_COMPOSITE_HSL_SATURATION:
      return "HSL_SATURATION";
    case FT_COLR_COMPOSITE_HSL_COLOR:
      return "HSL_COLOR";
    case FT_COLR_COMPOSITE_HSL_LUMINOSITY:
      return "HSL_LUMINOSITY";
    default:
      return "UNKNOWN";
  }
}

class FaceTransformGuard {
public:
  FaceTransformGuard(FT_Face face, const FT_Matrix &matrix,
                     const FT_Vector &vector)
      : m_face(face), m_matrix(matrix), m_vector(vector) {
    FT_Set_Transform(face, &m_matrix, &m_vector);
  }
  ~FaceTransformGuard() { FT_Set_Transform(m_face, nullptr, nullptr); }

private:
  FT_Face m_face;
  FT_Matrix m_matrix;
  FT_Vector m_vector;
};

class PaintPathScope {
public:
  PaintPathScope(std::vector<const FT_Byte *> &path,
                 const FT_OpaquePaint &paint)
      : m_path(path) {
    if (std::find(path.begin(), path.end(), paint.p) != path.end()) {
      throw std::runtime_error("Cyclic COLRv1 paint graph");
    }
    path.push_back(paint.p);
  }
  ~PaintPathScope() { m_path.pop_back(); }

private:
  std::vector<const FT_Byte *> &m_path;
};

class ColrV1Renderer {
public:
  ColrV1Renderer(FT_Face face, const ColorPalette &palette,
                 const ColrV1RenderOptions &options, ColrV1RenderStats *stats)
      : m_face(face), m_palette(palette), m_options(options), m_stats(stats) {
    m_fontScaleX = fixed16Dot16ToFloat(face->size->metrics.x_scale) / 64.0F;
    m_fontScaleY = fixed16Dot16ToFloat(face->size->metrics.y_scale) / 64.0F;
  }

  GlyphSurface render(FT_UInt glyphId, const FT_OpaquePaint &opaque,
                      int advance) {
    FT_ClipBox clip{};
    const bool hasClip = FT_Get_Color_Glyph_ClipBox(m_face, glyphId, &clip);
    const auto bounds =
        hasClip ? PaintBounds{clipBounds(clip)}
                : RASTER_TIME(GraphBounds,
                              graphBounds(opaque, identityTransform()));
    if (!bounds) {
      throw std::runtime_error("Unbounded COLRv1 paint graph");
    }
    m_bounds = *bounds;
    const auto width =
        std::max<std::int64_t>(std::int64_t{m_bounds.maxX} - m_bounds.minX, 1);
    const auto height =
        std::max<std::int64_t>(std::int64_t{m_bounds.maxY} - m_bounds.minY, 1);
    if (width > std::numeric_limits<int>::max() / height) {
      throw std::runtime_error("COLRv1 bitmap exceeds addressable pixel count");
    }
    m_width = static_cast<int>(width);
    m_height = static_cast<int>(height);

    {
      RASTER_SCOPE(RootImage, m_width, m_height, 4);
      m_target.resize(m_width, m_height);
      m_target.clear(0U, 0U, 0U, 0U);
    }
    m_clipMask = RASTER_TIME(RootMask, makeFullMask(m_width, m_height, 255U));
    RASTER_RECORD(RootMask, bytes, m_clipMask.data.size());
    m_transformStack.push_back(identityTransform());
    m_currentTargetPtr = &m_target;

    log("render begin");
    if (m_bounds.maxX > m_bounds.minX && m_bounds.maxY > m_bounds.minY) {
      paint(opaque);
      if (hasClip) {
        applyClipBox(m_target, clip);
      }
    }
    log("render end");
    GlyphSurface surface;
    surface.m_image = std::move(m_target);
    surface.m_bearingX = m_bounds.minX;
    surface.m_bearingY = m_bounds.maxY;
    surface.m_advance = advance;
    return surface;
  }

private:
  void paint(const FT_OpaquePaint &opaque) {
    RASTER_RECORD(Paint, calls, 1);
    PaintPathScope path(m_paintPath, opaque);
    FT_COLR_Paint paint{};
    if (!FT_Get_Paint(m_face, opaque, &paint)) {
      throw std::runtime_error("COLRv1ペイントの取得に失敗しました");
    }
    bump(m_stats ? &m_stats->m_totalPaints : nullptr);
    TraceScope scope(*this, paint.format);
    switch (paint.format) {
      case FT_COLR_PAINTFORMAT_COLR_LAYERS:
        paintLayers(paint.u.colr_layers);
        break;
      case FT_COLR_PAINTFORMAT_SOLID:
        paintSolid(paint.u.solid);
        break;
      case FT_COLR_PAINTFORMAT_GLYPH:
        paintGlyph(paint.u.glyph);
        break;
      case FT_COLR_PAINTFORMAT_COLR_GLYPH:
        paintColrGlyph(paint.u.colr_glyph);
        break;
      case FT_COLR_PAINTFORMAT_TRANSFORM:
      case FT_COLR_PAINTFORMAT_TRANSLATE:
      case FT_COLR_PAINTFORMAT_SCALE:
      case FT_COLR_PAINTFORMAT_ROTATE:
      case FT_COLR_PAINTFORMAT_SKEW: {
        const auto [child, transform] = childTransform(paint);
        pushTransform(transform);
        this->paint(child);
        popTransform();
        break;
      }
      case FT_COLR_PAINTFORMAT_COMPOSITE:
        paintComposite(paint.u.composite);
        break;
      case FT_COLR_PAINTFORMAT_LINEAR_GRADIENT:
        paintLinearGradient(paint.u.linear_gradient);
        break;
      case FT_COLR_PAINTFORMAT_RADIAL_GRADIENT:
        paintRadialGradient(paint.u.radial_gradient);
        break;
      case FT_COLR_PAINTFORMAT_SWEEP_GRADIENT:
        paintSweepGradient(paint.u.sweep_gradient);
        break;
      default:
        throw std::runtime_error("未対応のCOLRv1ペイントフォーマットです");
    }
  }

  void paintLayers(const FT_PaintColrLayers &layers) {
    bump(m_stats ? &m_stats->m_layerPaints : nullptr);
    FT_LayerIterator iterator = layers.layer_iterator;
    FT_OpaquePaint layerPaint{};
    log("paint layers");
    while (FT_Get_Paint_Layers(m_face, &iterator, &layerPaint)) {
      paint(layerPaint);
    }
  }

  void paintSolid(const FT_PaintSolid &solid) {
    const auto color = resolveColor(m_palette, solid.color);
    blendSolid(color);
  }

  void paintGlyph(const FT_PaintGlyph &glyph) {
    bump(m_stats ? &m_stats->m_glyphPaints : nullptr);
    logValue("paint glyph", static_cast<unsigned int>(glyph.glyphID));
    pushGlyphClip(glyph.glyphID);
    paint(glyph.paint);
    popGlyphClip();
  }

  void paintColrGlyph(const FT_PaintColrGlyph &glyph) {
    bump(m_stats ? &m_stats->m_colrGlyphPaints : nullptr);
    if (m_recursionDepth >= kMaxRecursionDepth) {
      throw std::runtime_error("COLRv1グリフの再帰が深すぎます");
    }
    logValue("paint colr glyph", static_cast<unsigned int>(glyph.glyphID));
    FT_ClipBox clip{};
    const bool clipped =
        transformedClipBox(glyph.glyphID, m_transformStack.back(), clip);
    ++m_recursionDepth;
    const auto root = rootPaint(glyph.glyphID);
    if (clipped) {
      Bitmap group = evaluateToBitmap(root);
      applyClipBox(group, clip);
      RASTER_SCOPE(GroupBlit, group.width(), group.height());
      currentTarget().blit(group, 0, 0);
    } else {
      paint(root);
    }
    --m_recursionDepth;
  }

  // Convert all five transform forms from design space to the same pixel space.
  std::pair<FT_OpaquePaint, AffineTransform>
  childTransform(const FT_COLR_Paint &paint) const {
    FT_OpaquePaint child{};
    AffineTransform matrix;
    switch (paint.format) {
      case FT_COLR_PAINTFORMAT_TRANSFORM: {
        const auto &t = paint.u.transform;
        child = t.paint;
        matrix = {
            fixed16Dot16ToFloat(t.affine.xx), fixed16Dot16ToFloat(t.affine.xy),
            fixed16Dot16ToFloat(t.affine.yx), fixed16Dot16ToFloat(t.affine.yy),
            fixed16Dot16ToFloat(t.affine.dx), fixed16Dot16ToFloat(t.affine.dy)};
        break;
      }
      case FT_COLR_PAINTFORMAT_TRANSLATE: {
        const auto &t = paint.u.translate;
        child = t.paint;
        matrix = translateTransform(fixed16Dot16ToFloat(t.dx),
                                    fixed16Dot16ToFloat(t.dy));
        break;
      }
      case FT_COLR_PAINTFORMAT_SCALE: {
        const auto &t = paint.u.scale;
        child = t.paint;
        matrix = scaleTransform(
            fixed16Dot16ToFloat(t.scale_x), fixed16Dot16ToFloat(t.scale_y),
            fixed16Dot16ToFloat(t.center_x), fixed16Dot16ToFloat(t.center_y));
        break;
      }
      case FT_COLR_PAINTFORMAT_ROTATE: {
        const auto &t = paint.u.rotate;
        child = t.paint;
        matrix = rotateTransform(fixed16Dot16ToFloat(t.angle) * kPi,
                                 fixed16Dot16ToFloat(t.center_x),
                                 fixed16Dot16ToFloat(t.center_y));
        break;
      }
      case FT_COLR_PAINTFORMAT_SKEW: {
        const auto &t = paint.u.skew;
        child = t.paint;
        matrix = skewTransform(fixed16Dot16ToFloat(t.x_skew_angle) * kPi,
                               fixed16Dot16ToFloat(t.y_skew_angle) * kPi,
                               fixed16Dot16ToFloat(t.center_x),
                               fixed16Dot16ToFloat(t.center_y));
        break;
      }
      default:
        throw std::runtime_error("Expected COLRv1 transform");
    }
    matrix.xy *= m_fontScaleX / m_fontScaleY;
    matrix.yx *= m_fontScaleY / m_fontScaleX;
    matrix.dx *= m_fontScaleX;
    matrix.dy *= m_fontScaleY;
    return {child, matrix};
  }

  PaintBounds graphBounds(const FT_OpaquePaint &opaque,
                          const AffineTransform &transform) {
    PaintPathScope path(m_paintPath, opaque);
    FT_COLR_Paint paint{};
    if (!FT_Get_Paint(m_face, opaque, &paint)) {
      throw std::runtime_error("Invalid COLRv1 paint");
    }
    switch (paint.format) {
      case FT_COLR_PAINTFORMAT_GLYPH: {
        FaceTransformGuard guard(m_face, toFTMatrix(transform),
                                 toFTVector(transform));
        if (RASTER_TIME(BoundsLoad,
                        FT_Load_Glyph(m_face, paint.u.glyph.glyphID,
                                      FT_LOAD_DEFAULT | FT_LOAD_NO_BITMAP)) !=
            0) {
          throw std::runtime_error("Cannot measure COLRv1 glyph outline");
        }
        FT_BBox box{};
        FT_Outline_Get_CBox(&m_face->glyph->outline, &box);
        return Bounds{floorFrom26Dot6(box.xMin), ceilFrom26Dot6(box.xMax),
                      floorFrom26Dot6(box.yMin), ceilFrom26Dot6(box.yMax)};
      }
      case FT_COLR_PAINTFORMAT_COLR_GLYPH: {
        const FT_UInt id = paint.u.colr_glyph.glyphID;
        FT_ClipBox clip{};
        if (transformedClipBox(id, transform, clip)) {
          return clipBounds(clip);
        }
        return graphBounds(rootPaint(id), transform);
      }
      case FT_COLR_PAINTFORMAT_COLR_LAYERS: {
        PaintBounds bounds = Bounds{};
        auto iterator = paint.u.colr_layers.layer_iterator;
        FT_OpaquePaint layer{};
        while (bounds && FT_Get_Paint_Layers(m_face, &iterator, &layer)) {
          bounds = unionBounds(bounds, graphBounds(layer, transform));
        }
        return bounds;
      }
      case FT_COLR_PAINTFORMAT_COMPOSITE: {
        const auto &c = paint.u.composite;
        return compositeBounds(c.composite_mode,
                               graphBounds(c.source_paint, transform),
                               graphBounds(c.backdrop_paint, transform));
      }
      case FT_COLR_PAINTFORMAT_SOLID:
      case FT_COLR_PAINTFORMAT_LINEAR_GRADIENT:
      case FT_COLR_PAINTFORMAT_RADIAL_GRADIENT:
      case FT_COLR_PAINTFORMAT_SWEEP_GRADIENT:
        return std::nullopt;
      default: {
        const auto [child, matrix] = childTransform(paint);
        return graphBounds(child, compose(transform, matrix));
      }
    }
  }

  FT_OpaquePaint rootPaint(FT_UInt id) const {
    FT_OpaquePaint child{};
    if (!FT_Get_Color_Glyph_Paint(m_face, id, FT_COLOR_NO_ROOT_TRANSFORM,
                                  &child)) {
      throw std::runtime_error("Missing referenced COLRv1 glyph");
    }
    return child;
  }

  bool transformedClipBox(FT_UInt id, const AffineTransform &transform,
                          FT_ClipBox &box) const {
    FaceTransformGuard guard(m_face, toFTMatrix(transform),
                             toFTVector(transform));
    return FT_Get_Color_Glyph_ClipBox(m_face, id, &box) != 0;
  }

  void paintComposite(const FT_PaintComposite &composite) {
    bump(m_stats ? &m_stats->m_composites : nullptr);
    if (traceEnabled()) {
      log(std::string("paint composite ") +
          compositeModeName(composite.composite_mode));
    }
    Bitmap backdrop = evaluateToBitmap(composite.backdrop_paint);
    Bitmap source = evaluateToBitmap(composite.source_paint);
    Bitmap combined =
        composeBitmaps(backdrop, source, composite.composite_mode);
    blendBitmap(combined, /*applyClip=*/false);
  }

  void paintLinearGradient(const FT_PaintLinearGradient &gradient) {
    bump(m_stats ? &m_stats->m_gradients : nullptr);
    const auto stops = RASTER_TIME(
        LinearStops,
        collectGradientStops(m_face, gradient.colorline, m_palette));
    if (stops.empty()) {
      return;
    }
    const AffineTransform inverse = deviceToDesign();
    const Vec2 p0 = fixedVec(gradient.p0);
    const Vec2 p1 = fixedVec(gradient.p1);
    const Vec2 p2 = fixedVec(gradient.p2);
    const Vec2 axis = subtract(p1, p0);
    const Vec2 projection = subtract(p2, p0);
    const float determinant = cross(axis, projection);
    if (lengthSquared(axis) <= 1e-6F || lengthSquared(projection) <= 1e-6F ||
        std::fabs(determinant) <= 1e-6F) {
      return;
    }
    RASTER_SCOPE(LinearPixels, m_width, m_height);
    for (int y = 0; y < m_height; ++y) {
      for (int x = 0; x < m_width; ++x) {
        const std::size_t idx = static_cast<std::size_t>(y * m_width + x);
        const float coverage =
            static_cast<float>(m_clipMask.data[idx]) / 255.0F;
        if (coverage <= 0.0F) {
          continue;
        }
        const Vec2 devicePoint = pixelToDevice(x, y, m_bounds);
        const Vec2 localPoint = apply(inverse, devicePoint);
        const float position =
            cross(subtract(localPoint, p0), projection) / determinant;
        const auto color =
            sampleColorLine(position, stops, gradient.colorline.extend);
        accumulateColor(idx, coverage, color);
      }
    }
  }

  void paintRadialGradient(const FT_PaintRadialGradient &gradient) {
    bump(m_stats ? &m_stats->m_gradients : nullptr);
    const auto stops = RASTER_TIME(
        RadialStops,
        collectGradientStops(m_face, gradient.colorline, m_palette));
    if (stops.empty()) {
      return;
    }
    const AffineTransform inverse = deviceToDesign();
    const Vec2 c0 = fixedVec(gradient.c0);
    const Vec2 c1 = fixedVec(gradient.c1);
    const float r0 = fixed16Dot16ToFloat(gradient.r0);
    const float r1 = fixed16Dot16ToFloat(gradient.r1);
    RASTER_SCOPE(RadialPixels, m_width, m_height);
    for (int y = 0; y < m_height; ++y) {
      for (int x = 0; x < m_width; ++x) {
        const std::size_t idx = static_cast<std::size_t>(y * m_width + x);
        const float coverage =
            static_cast<float>(m_clipMask.data[idx]) / 255.0F;
        if (coverage <= 0.0F) {
          continue;
        }
        const Vec2 devicePoint = pixelToDevice(x, y, m_bounds);
        const Vec2 localPoint = apply(inverse, devicePoint);
        const auto position = solveRadialParameter(localPoint, c0, c1, r0, r1);
        if (!position) {
          continue;
        }
        const auto color =
            sampleColorLine<true>(*position, stops, gradient.colorline.extend);
        accumulateColor(idx, coverage, color);
      }
    }
  }

  void paintSweepGradient(const FT_PaintSweepGradient &gradient) {
    bump(m_stats ? &m_stats->m_gradients : nullptr);
    const auto stops =
        RASTER_TIME(SweepStops, collectGradientStops(m_face, gradient.colorline,
                                                     m_palette));
    if (stops.empty()) {
      return;
    }
    const AffineTransform inverse = deviceToDesign();
    const Vec2 center = fixedVec(gradient.center);
    // FreeType exposes the stored (angle / 180 - 1) value.
    const float startAngle =
        (fixed16Dot16ToFloat(gradient.start_angle) + 1.0F) * kPi;
    const float span =
        fixed16Dot16ToFloat(gradient.end_angle - gradient.start_angle) * kPi;
    if (span == 0.0F && gradient.colorline.extend != FT_COLR_PAINT_EXTEND_PAD) {
      return;
    }
    RASTER_SCOPE(SweepPixels, m_width, m_height);
    for (int y = 0; y < m_height; ++y) {
      for (int x = 0; x < m_width; ++x) {
        const std::size_t idx = static_cast<std::size_t>(y * m_width + x);
        const float coverage =
            static_cast<float>(m_clipMask.data[idx]) / 255.0F;
        if (coverage <= 0.0F) {
          continue;
        }
        const Vec2 devicePoint = pixelToDevice(x, y, m_bounds);
        const Vec2 localPoint = apply(inverse, devicePoint);
        const float dx = localPoint.x - center.x;
        const float dy = localPoint.y - center.y;
        const float angle = normalizeAngle(std::atan2(dy, dx));
        const auto color =
            span == 0.0F ? (angle < startAngle ? stops.front().color
                                               : stops.back().color)
                         : sampleColorLine((angle - startAngle) / span, stops,
                                           gradient.colorline.extend);
        accumulateColor(idx, coverage, color);
      }
    }
  }

  Bitmap evaluateToBitmap(const FT_OpaquePaint &opaque) {
    pushGroup();
    paint(opaque);
    return popGroup();
  }

  Bitmap composeBitmaps(const Bitmap &backdrop, const Bitmap &source,
                        FT_Composite_Mode mode) {
    Bitmap result;
    {
      RASTER_SCOPE(CompositeInit, m_width, m_height, 4);
      result.resize(m_width, m_height);
      result.clear(0U, 0U, 0U, 0U);
    }
    const auto &src = source.rgba();
    const auto &back = backdrop.rgba();
    auto &dst = result.rgba();
    RASTER_SCOPE(ComposePixels, m_width, m_height);
    for (int y = 0; y < m_height; ++y) {
      for (int x = 0; x < m_width; ++x) {
        const std::size_t idx = static_cast<std::size_t>(y * m_width + x) * 4U;
        const PremulRgba srcColor = toPremul(src.data() + idx);
        const PremulRgba dstColor = toPremul(back.data() + idx);
        storePremul(dst.data() + idx, composePremul(srcColor, dstColor, mode));
      }
    }
    return result;
  }

  void blendSolid(const std::array<uint8_t, 4> &color) {
    const auto &bounds = m_clipMask.bounds;
    RASTER_SCOPE(SolidPixels, bounds.x1 - bounds.x0, bounds.y1 - bounds.y0);
    const std::array sourceLinear{linearChannel(color[0]), linearChannel(color[1]),
                                  linearChannel(color[2])};
    RASTER_RECORD(SolidSourceDecode, calls, sourceLinear.size());
    for (int y = bounds.y0; y < bounds.y1; ++y) {
      for (int x = bounds.x0; x < bounds.x1; ++x) {
        const std::size_t idx = static_cast<std::size_t>(y) * m_width + x;
        const float coverage =
            static_cast<float>(m_clipMask.data[idx]) / 255.0F;
        if (coverage <= 0.0F) {
          continue;
        }
        doku::text::detail::sourceOver(currentTarget().rgba().data() + 4U * idx,
                                       color.data(), coverage,
                                       [&](int c) { return sourceLinear[c]; });
      }
    }
  }

  void blendBitmap(const Bitmap &source, bool applyClip) {
    RASTER_SCOPE(BlendPixels, m_width, m_height);

    const auto &src = source.rgba();
    for (int y = 0; y < m_height; ++y) {
      for (int x = 0; x < m_width; ++x) {
        const std::size_t idx = static_cast<std::size_t>(y * m_width + x);
        float coverage = applyClip
                             ? static_cast<float>(m_clipMask.data[idx]) / 255.0F
                             : 1.0F;
        if (coverage <= 0.0F) {
          continue;
        }
        const std::size_t pixelIndex = idx * 4U;
        std::array<uint8_t, 4> color{src[pixelIndex + 0], src[pixelIndex + 1],
                                     src[pixelIndex + 2], src[pixelIndex + 3]};
        accumulateColor(idx, coverage, color);
      }
    }
  }

  void pushTransform(const AffineTransform &transform) {
    bump(m_stats ? &m_stats->m_transformPushes : nullptr);
    const AffineTransform combined =
        compose(m_transformStack.back(), transform);
    m_transformStack.push_back(combined);
    log("push transform");
  }

  void popTransform() {
    if (m_transformStack.size() <= 1) {
      throw std::runtime_error("変換スタックの整合性が崩れています");
    }
    m_transformStack.pop_back();
    log("pop transform");
  }

  void pushClipMask(const AlphaMask &mask) {
    bump(m_stats ? &m_stats->m_clipPushes : nullptr);
    {
      RASTER_SCOPE(ClipSave, m_clipMask.width, m_clipMask.height, 1);
      m_clipStack.push_back(m_clipMask);
    }
    const auto &child = mask.bounds;
    const MaskRect overlap =
        m_clipMask.bounds.intersect(child.x0, child.y0, child.x1, child.y1);
    RASTER_SCOPE(ClipMultiply, overlap.x1 - overlap.x0,
                 overlap.y1 - overlap.y0);
    // Gradients read the full mask, including zeros outside the overlap.
    AlphaMask combined = makeFullMask(mask.width, mask.height, 0U);
    RASTER_RECORD(ClipMultiply, bytes, combined.data.size());
    combined.bounds = overlap;
    for (int y = overlap.y0; y < overlap.y1; ++y) {
      for (int x = overlap.x0; x < overlap.x1; ++x) {
        const std::size_t i = static_cast<std::size_t>(y) * mask.width + x;
        combined.data[i] = static_cast<uint8_t>(
            (m_clipMask.data[i] * mask.data[i] + 127) / 255);
      }
    }
    m_clipMask = std::move(combined);
    log("push clip mask");
  }

  void popClipMask() {
    if (m_clipStack.empty()) {
      throw std::runtime_error("クリップスタックの整合性が崩れています");
    }
    m_clipMask = std::move(m_clipStack.back());
    m_clipStack.pop_back();
    log("pop clip mask");
  }

  void pushGlyphClip(FT_UInt glyphId) {
    AlphaMask mask = rasterizeGlyphMask(glyphId);
    pushClipMask(mask);
  }

  void popGlyphClip() { popClipMask(); }

  // Clip the painted glyph as a whole so overlapping layers share one edge.
  void applyClipBox(Bitmap &image, const FT_ClipBox &box) const {
    const auto mask = clipBoxMask(box);
    RASTER_SCOPE(ClipBoxAlpha, m_width, m_height);
    auto &rgba = image.rgba();
    for (std::size_t i = 0; i < mask.data.size(); ++i) {
      const auto coverage = mask.data[i];
      if (coverage == 255) {
        continue;
      }
      auto *pixel = rgba.data() + i * 4U;
      pixel[3] = static_cast<uint8_t>((pixel[3] * coverage + 127) / 255);
      if (pixel[3] == 0) {
        std::fill_n(pixel, 3, 0U);
      }
    }
  }

  AlphaMask clipBoxMask(const FT_ClipBox &box) const {
    RASTER_SCOPE(ClipBoxMask, m_width, m_height, 1);
    FT_Vector points[] = {box.bottom_left, box.top_left, box.top_right,
                          box.bottom_right};
    for (auto &p : points) {
      p.x -= static_cast<FT_Pos>(m_bounds.minX) * 64;
      p.y -= static_cast<FT_Pos>(m_bounds.maxY - m_height) * 64;
    }
    std::remove_pointer_t<decltype(FT_Outline::tags)> tags[4] = {
        FT_CURVE_TAG_ON, FT_CURVE_TAG_ON, FT_CURVE_TAG_ON, FT_CURVE_TAG_ON};
    std::remove_pointer_t<decltype(FT_Outline::contours)> end = 3;
    FT_Outline outline{};
    outline.n_contours = 1;
    outline.n_points = 4;
    outline.points = points;
    outline.tags = tags;
    outline.contours = &end;
    auto mask = makeFullMask(m_width, m_height, 0);
    FT_Bitmap bitmap{};
    bitmap.rows = m_height;
    bitmap.width = m_width;
    bitmap.pitch = m_width;
    bitmap.buffer = mask.data.data();
    bitmap.num_grays = 256;
    bitmap.pixel_mode = FT_PIXEL_MODE_GRAY;
    if (RASTER_TIME(ClipBoxFT, FT_Outline_Get_Bitmap(m_face->glyph->library,
                                                     &outline, &bitmap)) != 0) {
      throw std::runtime_error("Cannot rasterize COLRv1 clip box");
    }
    return mask;
  }

  AlphaMask rasterizeGlyphMask(FT_UInt glyphId) {
    AlphaMask mask = RASTER_TIME(MaskInit, makeFullMask(m_width, m_height, 0U));
    RASTER_RECORD(MaskInit, bytes, mask.data.size());
    const AffineTransform &transform = m_transformStack.back();
    FT_Matrix matrix = toFTMatrix(transform);
    FT_Vector delta = toFTVector(transform);
    FaceTransformGuard guard(m_face, matrix, delta);

    if (RASTER_TIME(MaskLoad,
                    FT_Load_Glyph(m_face, glyphId,
                                  FT_LOAD_DEFAULT | FT_LOAD_NO_BITMAP)) != 0) {
      throw std::runtime_error(
          "COLRv1クリップ用のグリフ読み込みに失敗しました");
    }
    if (RASTER_TIME(MaskRender, FT_Render_Glyph(m_face->glyph,
                                                FT_RENDER_MODE_NORMAL)) != 0) {
      throw std::runtime_error("COLRv1クリップ用のラスタライズに失敗しました");
    }

    const FT_GlyphSlot slot = m_face->glyph;
    const FT_Bitmap &bitmap = slot->bitmap;
    const std::int64_t destX = std::int64_t{slot->bitmap_left} - m_bounds.minX;
    const std::int64_t destY = std::int64_t{m_bounds.maxY} - slot->bitmap_top;
    mask.bounds = mask.bounds.intersect(destX, destY, destX + bitmap.width,
                                        destY + bitmap.rows);
    RASTER_SCOPE(MaskCopy, bitmap.width, bitmap.rows, 1);
    for (int y = 0; y < static_cast<int>(bitmap.rows); ++y) {
      const auto targetY = destY + y;
      if (targetY < 0 || targetY >= m_height) {
        continue;
      }
      const uint8_t *srcRow = bitmapRow(bitmap, y);
      for (int x = 0; x < static_cast<int>(bitmap.width); ++x) {
        const auto targetX = destX + x;
        if (targetX < 0 || targetX >= m_width) {
          continue;
        }
        const std::size_t index =
            static_cast<std::size_t>(targetY * m_width + targetX);
        mask.data[index] = std::max(mask.data[index], srcRow[x]);
      }
    }
    return mask;
  }

  void pushGroup() {
    bump(m_stats ? &m_stats->m_groupPushes : nullptr);
    m_targetStack.push_back(m_currentTargetPtr);
    m_groupStack.push_back(std::make_unique<Bitmap>());
    Bitmap &bitmap = *m_groupStack.back();
    {
      RASTER_SCOPE(GroupInit, m_width, m_height, 4);
      bitmap.resize(m_width, m_height);
      bitmap.clear(0U, 0U, 0U, 0U);
    }
    m_currentTargetPtr = &bitmap;
    log("push group");
  }

  Bitmap popGroup() {
    if (m_groupStack.empty() || m_targetStack.empty()) {
      throw std::runtime_error("グループスタックの整合性が崩れています");
    }
    Bitmap result = std::move(*m_groupStack.back());
    m_groupStack.pop_back();
    m_currentTargetPtr = m_targetStack.back();
    m_targetStack.pop_back();
    log("pop group");
    return result;
  }

  Bitmap &currentTarget() { return *m_currentTargetPtr; }
  const Bitmap &currentTarget() const { return *m_currentTargetPtr; }

private:
  class TraceScope {
  public:
    TraceScope(ColrV1Renderer &renderer, FT_PaintFormat format)
        : m_renderer(renderer) {
      m_renderer.traceEnter(format);
    }

    ~TraceScope() { m_renderer.traceLeave(); }

  private:
    ColrV1Renderer &m_renderer;
  };

  [[nodiscard]] bool traceEnabled() const {
    return m_options.m_enableTrace && m_options.m_traceStream != nullptr;
  }

  void traceEnter(FT_PaintFormat format) {
    if (!traceEnabled()) {
      return;
    }
    std::ostringstream stream;
    stream << "enter " << paintFormatName(format)
           << " format=" << static_cast<int>(format);
    log(stream.str());
    ++m_traceDepth;
  }

  void traceLeave() {
    if (m_traceDepth > 0) {
      --m_traceDepth;
    }
    log("leave");
  }

  void logValue(std::string_view label, unsigned int value) {
    if (!traceEnabled()) {
      return;
    }
    std::ostringstream stream;
    stream << label << "=" << value;
    log(stream.str());
  }

  void log(std::string_view message) {
    if (!traceEnabled()) {
      return;
    }
    (*m_options.m_traceStream)
        << "[COLRv1] "
        << std::string(static_cast<std::size_t>(m_traceDepth) * 2U, ' ')
        << message << " clipDepth=" << m_clipStack.size() << " transformDepth="
        << (m_transformStack.empty() ? 0U : m_transformStack.size() - 1U)
        << " groupDepth=" << m_groupStack.size() << '\n';
  }

  static void bump(std::size_t *counter) {
    if (counter != nullptr) {
      ++(*counter);
    }
  }

  [[nodiscard]] AffineTransform deviceToDesign() const {
    // The transform stack maps sized outline coordinates to device pixels.
    const auto fromDevice = invert(m_transformStack.back());
    return compose(
        scaleTransform(1.0F / m_fontScaleX, 1.0F / m_fontScaleY, 0, 0),
        fromDevice);
  }

  [[nodiscard]] static Vec2 fixedVec(const FT_Vector &vector) {
    return {fixed16Dot16ToFloat(vector.x), fixed16Dot16ToFloat(vector.y)};
  }

  void accumulateColor(std::size_t pixelIndex, float coverage,
                       const std::array<uint8_t, 4> &color) {
    doku::text::detail::sourceOver(currentTarget().rgba().data() +
                                       pixelIndex * 4U,
                                   color.data(), coverage);
  }

  FT_Face m_face = nullptr;
  const ColorPalette &m_palette;
  Bounds m_bounds{};

  int m_width = 0;
  int m_height = 0;
  int m_recursionDepth = 0;
  int m_traceDepth = 0;
  float m_fontScaleX = 1.0F;
  float m_fontScaleY = 1.0F;

  Bitmap m_target;
  AlphaMask m_clipMask;
  std::vector<AlphaMask> m_clipStack;
  std::vector<const FT_Byte *> m_paintPath;
  std::vector<AffineTransform> m_transformStack;
  std::vector<std::unique_ptr<Bitmap>> m_groupStack;
  std::vector<Bitmap *> m_targetStack;
  Bitmap *m_currentTargetPtr = nullptr;
  ColrV1RenderOptions m_options;
  ColrV1RenderStats *m_stats = nullptr;
};

} // namespace

GlyphSurface renderColrV1Glyph(FT_Face face, std::uint32_t glyphId,
                               const ColorPalette &palette,
                               const ColrV1RenderOptions &options,
                               ColrV1RenderStats *stats) {
  if (!face) {
    throw std::invalid_argument("FT_Face is null");
  }
  FT_OpaquePaint opaque{};
  if (!FT_Get_Color_Glyph_Paint(face, glyphId, FT_COLOR_NO_ROOT_TRANSFORM,
                                &opaque)) {
    throw std::runtime_error("COLRv1ペイントが見つかりません");
  }

  if (RASTER_TIME(OutlineLoad,
                  FT_Load_Glyph(face, glyphId,
                                FT_LOAD_DEFAULT | FT_LOAD_NO_BITMAP)) != 0) {
    throw std::runtime_error("COLRv1グリフメトリクスの取得に失敗しました");
  }

  const FT_GlyphSlot slot = face->glyph;
  const int advance = roundFrom26Dot6(slot->advance.x);

  if (stats != nullptr) {
    *stats = {};
  }
  ColrV1Renderer renderer(face, palette, options, stats);
  return renderer.render(glyphId, opaque, advance);
}
