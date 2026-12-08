#include "core/GlyphRender.hpp"
#include "core/RasterProfile.hpp"

#include "adapter/render/ColrV0Renderer.hpp"
#include <DokuText/DokuText.hpp>
#include FT_GLYPH_H
#include <SheenBidi/SheenBidi.h>
#include <utf8proc.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <iostream>
#include <iterator>
#include <limits>
#include <memory>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace doku::text::detail {
void accumulateColrV1Stats(ColrV1RenderStats &dst,
                           const ColrV1RenderStats &src) {
  dst.m_totalPaints += src.m_totalPaints;
  dst.m_layerPaints += src.m_layerPaints;
  dst.m_glyphPaints += src.m_glyphPaints;
  dst.m_colrGlyphPaints += src.m_colrGlyphPaints;
  dst.m_composites += src.m_composites;
  dst.m_gradients += src.m_gradients;
  dst.m_clipPushes += src.m_clipPushes;
  dst.m_transformPushes += src.m_transformPushes;
  dst.m_groupPushes += src.m_groupPushes;
}

[[nodiscard]] unsigned int clampPaletteIndex(hb_face_t *hbFace,
                                             unsigned int paletteIndex) {
  const unsigned int paletteCount = hb_ot_color_palette_get_count(hbFace);
  if (paletteCount == 0U) {
    return 0U;
  }
  if (paletteIndex >= paletteCount) {
    std::cerr << "Warning: palette index " << paletteIndex
              << " is out of range, falling back to 0\n";
    return 0U;
  }
  return paletteIndex;
}

[[nodiscard]] ColorPalette loadPalette(FT_Face face, hb_face_t *hbFace,
                                       unsigned int paletteIndex) {
  ColorPalette palette;
  unsigned int colorCount = hb_ot_color_palette_get_colors(
      hbFace, paletteIndex, 0U, nullptr, nullptr);
  if (colorCount > 0U) {
    std::vector<hb_color_t> hbColors(colorCount);
    hb_ot_color_palette_get_colors(hbFace, paletteIndex, 0U, &colorCount,
                                   hbColors.data());
    palette.m_colors.reserve(colorCount);
    for (const hb_color_t color : hbColors) {
      palette.m_colors.push_back(
          {static_cast<uint8_t>(hb_color_get_red(color)),
           static_cast<uint8_t>(hb_color_get_green(color)),
           static_cast<uint8_t>(hb_color_get_blue(color)),
           static_cast<uint8_t>(hb_color_get_alpha(color))});
    }
    const auto paletteFlags =
        hb_ot_color_palette_get_flags(hbFace, paletteIndex);
    if ((paletteFlags & HB_OT_COLOR_PALETTE_FLAG_USABLE_WITH_DARK_BACKGROUND) !=
        0U) {
      palette.m_foregroundColor = {255U, 255U, 255U, 255U};
    } else {
      palette.m_foregroundColor = {0U, 0U, 0U, 255U};
    }
    return palette;
  }

  if (face != nullptr) {
    FT_Palette_Data paletteData{};
    if (FT_Palette_Data_Get(face, &paletteData) == 0 &&
        paletteData.num_palette_entries > 0) {
      FT_Color *ftColors = nullptr;
      FT_UShort paletteCount = paletteData.num_palettes;
      FT_UShort selectedIndex = 0U;
      if (paletteCount > 0U) {
        selectedIndex = static_cast<FT_UShort>(std::min(
            paletteIndex, static_cast<unsigned int>(paletteCount - 1U)));
      }
      if (FT_Palette_Select(face, selectedIndex, &ftColors) == 0 &&
          ftColors != nullptr) {
        palette.m_colors.reserve(paletteData.num_palette_entries);
        for (FT_UShort i = 0; i < paletteData.num_palette_entries; ++i) {
          const FT_Color &entry = ftColors[i];
          palette.m_colors.push_back(
              {entry.red, entry.green, entry.blue, entry.alpha});
        }
        if (paletteData.palette_flags != nullptr &&
            selectedIndex < paletteCount &&
            (paletteData.palette_flags[selectedIndex] &
             FT_PALETTE_FOR_DARK_BACKGROUND) != 0) {
          palette.m_foregroundColor = {255U, 255U, 255U, 255U};
        } else {
          palette.m_foregroundColor = {0U, 0U, 0U, 255U};
        }
      }
    }
  }

  return palette;
}

[[nodiscard]] bool fileExists(const std::string &path) {
  std::error_code error;
  return std::filesystem::is_regular_file(std::filesystem::path(path), error);
}

[[nodiscard]] std::string
resolveExistingPath(std::initializer_list<std::string> candidates) {
  for (const std::string &candidate : candidates) {
    if (fileExists(candidate)) {
      return candidate;
    }
  }
  std::ostringstream stream;
  bool first = true;
  for (const std::string &candidate : candidates) {
    if (!first) {
      stream << ", ";
    }
    stream << candidate;
    first = false;
  }
  throw std::runtime_error("Font not found: " + stream.str());
}

[[nodiscard]] std::vector<std::uint32_t> decodeUtf8(std::string_view text) {
  std::vector<std::uint32_t> codePoints;
  // Even four-byte sequences produce at least this many code points.
  codePoints.reserve(text.size() / 4);
  const auto *bytes = reinterpret_cast<const unsigned char *>(text.data());
  const auto continuation = [](unsigned char byte) -> std::uint32_t {
    if ((byte & 0xc0U) != 0x80U) {
      throw std::runtime_error("Invalid UTF-8 continuation byte");
    }
    return byte & 0x3fU;
  };
  std::size_t index = 0;
  while (index < text.size()) {
    const unsigned char lead = bytes[index];
    if (lead < 0x80) {
      const std::size_t begin = index;
      do {
        ++index;
      } while (index < text.size() && bytes[index] < 0x80);
      codePoints.insert(codePoints.end(), bytes + begin, bytes + index);
      continue;
    }

    if (lead < 0xc2 || lead > 0xf4) {
      throw std::runtime_error("Failed to decode UTF-8");
    }
    const unsigned int length = lead < 0xe0 ? 2 : (lead < 0xf0 ? 3 : 4);
    if (text.size() - index < length) {
      throw std::runtime_error("UTF-8 sequence was truncated");
    }
    const std::uint32_t second = continuation(bytes[index + 1]);
    std::uint32_t codePoint;
    if (length == 2) {
      codePoint = ((lead & 0x1fU) << 6U) | second;
    } else if (length == 3) {
      codePoint = ((lead & 0x0fU) << 12U) | (second << 6U) |
                  continuation(bytes[index + 2]);
      if (codePoint < 0x800 || (codePoint >= 0xd800 && codePoint <= 0xdfff)) {
        throw std::runtime_error("Invalid UTF-8 scalar value");
      }
    } else {
      codePoint = ((lead & 0x07U) << 18U) | (second << 12U) |
                  (continuation(bytes[index + 2]) << 6U) |
                  continuation(bytes[index + 3]);
      if (codePoint < 0x10000 || codePoint > 0x10ffff) {
        throw std::runtime_error("Invalid UTF-8 scalar value");
      }
    }
    codePoints.push_back(codePoint);
    index += length;
  }
  return codePoints;
}

[[nodiscard]] std::string encodeUtf8(std::uint32_t codePoint) {
  std::string text;
  if (codePoint <= 0x7FU) {
    text.push_back(static_cast<char>(codePoint));
  } else if (codePoint <= 0x7FFU) {
    text.push_back(static_cast<char>(0xC0U | (codePoint >> 6U)));
    text.push_back(static_cast<char>(0x80U | (codePoint & 0x3FU)));
  } else if (codePoint <= 0xFFFFU) {
    text.push_back(static_cast<char>(0xE0U | (codePoint >> 12U)));
    text.push_back(static_cast<char>(0x80U | ((codePoint >> 6U) & 0x3FU)));
    text.push_back(static_cast<char>(0x80U | (codePoint & 0x3FU)));
  } else {
    text.push_back(static_cast<char>(0xF0U | (codePoint >> 18U)));
    text.push_back(static_cast<char>(0x80U | ((codePoint >> 12U) & 0x3FU)));
    text.push_back(static_cast<char>(0x80U | ((codePoint >> 6U) & 0x3FU)));
    text.push_back(static_cast<char>(0x80U | (codePoint & 0x3FU)));
  }
  return text;
}

[[nodiscard]] std::string
encodeUtf8(const std::vector<std::uint32_t> &codePoints) {
  std::string text;
  for (std::uint32_t codePoint : codePoints) {
    text += encodeUtf8(codePoint);
  }
  return text;
}

[[nodiscard]] std::string describeCluster(const TextCluster &cluster) {
  std::ostringstream stream;
  bool first = true;
  for (std::uint32_t codePoint : cluster.m_codePoints) {
    if (!first) {
      stream << ' ';
    }
    stream << "U+" << std::uppercase << std::hex << codePoint;
    first = false;
  }
  return stream.str();
}

[[nodiscard]] bool isInRange(std::uint32_t codePoint, std::uint32_t first,
                             std::uint32_t last) {
  return first <= codePoint && codePoint <= last;
}

[[nodiscard]] bool isEmojiCodePoint(std::uint32_t codePoint) {
  return isInRange(codePoint, 0x1F300U, 0x1FAFFU) ||
         isInRange(codePoint, 0x2600U, 0x27BFU) ||
         isInRange(codePoint, 0xFE00U, 0xFE0FU) ||
         isInRange(codePoint, 0x1F1E6U, 0x1F1FFU) ||
         isInRange(codePoint, 0x1F900U, 0x1F9FFU);
}

[[nodiscard]] bool isVariationSelector(std::uint32_t codePoint) {
  return isInRange(codePoint, 0xFE00U, 0xFE0FU) ||
         isInRange(codePoint, 0xE0100U, 0xE01EFU);
}

[[nodiscard]] bool isEmojiModifier(std::uint32_t codePoint) {
  return isInRange(codePoint, 0x1F3FBU, 0x1F3FFU);
}

[[nodiscard]] bool isRegionalIndicator(std::uint32_t codePoint) {
  return isInRange(codePoint, 0x1F1E6U, 0x1F1FFU);
}

[[nodiscard]] bool isTagCodePoint(std::uint32_t codePoint) {
  return isInRange(codePoint, 0xE0020U, 0xE007FU);
}

[[nodiscard]] bool isEmojiJoiner(std::uint32_t codePoint) {
  return codePoint == 0x200DU;
}

[[nodiscard]] bool isKeycapCombiner(std::uint32_t codePoint) {
  return codePoint == 0x20E3U;
}

[[nodiscard]] bool shouldUseEmojiFont(const TextCluster &cluster) {
  for (std::uint32_t codePoint : cluster.m_codePoints) {
    if (isEmojiCodePoint(codePoint) || isVariationSelector(codePoint) ||
        isEmojiModifier(codePoint) || isRegionalIndicator(codePoint) ||
        isEmojiJoiner(codePoint) || isKeycapCombiner(codePoint) ||
        isTagCodePoint(codePoint)) {
      return true;
    }
  }
  return false;
}

[[nodiscard]] FontContext makeFontContext(FT_Library library,
                                          const std::string &fontPath,
                                          unsigned int pixelSize) {
  FT_Face faceRaw = nullptr;
  if (FT_New_Face(library, fontPath.c_str(), 0, &faceRaw) != 0) {
    throw std::runtime_error("Failed to load font: " + fontPath);
  }
  FreeTypeFaceHandle face(faceRaw);
  if (FT_Set_Pixel_Sizes(face.get(), 0, pixelSize) != 0) {
    throw std::runtime_error("Failed to set pixel size: " + fontPath);
  }

  hb_face_t *hbFaceRaw = hb_ft_face_create_referenced(face.get());
  if (hbFaceRaw == nullptr) {
    throw std::runtime_error("Failed to create hb_face_t: " + fontPath);
  }
  HbFaceHandle hbFace(hbFaceRaw);

  hb_font_t *hbFontRaw = hb_ft_font_create_referenced(face.get());
  if (hbFontRaw == nullptr) {
    throw std::runtime_error("Failed to create hb_font_t: " + fontPath);
  }
  HbFontHandle hbFont(hbFontRaw);

  return FontContext{fontPath, std::move(face), std::move(hbFace),
                     std::move(hbFont)};
}

[[nodiscard]] bool hasColrV1RootPaint(FontContext &font,
                                      hb_codepoint_t glyphId) {
  if (!hb_ot_color_has_paint(font.m_hbFace.get()) ||
      !hb_ot_color_glyph_has_paint(font.m_hbFace.get(), glyphId)) {
    return false;
  }
  FT_OpaquePaint opaquePaint{};
  return FT_Get_Color_Glyph_Paint(font.m_face.get(), glyphId,
                                  FT_COLOR_NO_ROOT_TRANSFORM,
                                  &opaquePaint) != 0;
}

[[nodiscard]] std::size_t utf8Length(std::uint32_t codePoint) {
  if (codePoint <= 0x7FU) {
    return 1;
  }
  if (codePoint <= 0x7FFU) {
    return 2;
  }
  if (codePoint <= 0xFFFFU) {
    return 3;
  }
  return 4;
}

[[nodiscard]] std::vector<TextCluster>
clusterText(const std::vector<std::uint32_t> &codePoints) {
  std::vector<TextCluster> clusters;
  std::size_t byteOffset = 0;
  utf8proc_int32_t previous = 0;
  utf8proc_int32_t graphemeState = 0;
  for (const std::uint32_t codePoint : codePoints) {
    const auto scalar = static_cast<utf8proc_int32_t>(codePoint);
    if (clusters.empty() ||
        utf8proc_grapheme_break_stateful(previous, scalar, &graphemeState)) {
      auto &cluster = clusters.emplace_back();
      cluster.m_beginByteOffset = byteOffset;
    }
    auto &cluster = clusters.back();
    cluster.m_codePoints.push_back(codePoint);
    byteOffset += utf8Length(codePoint);
    cluster.m_endByteOffset = byteOffset;
    previous = scalar;
  }
  return clusters;
}

[[nodiscard]] std::vector<ShapedGlyph>
shapeTextCluster(FontContext &font, const TextCluster &cluster,
                 hb_direction_t direction = HB_DIRECTION_INVALID) {
  hb_buffer_t *hbBufferRaw = hb_buffer_create();
  if (hbBufferRaw == nullptr) {
    throw std::runtime_error("Failed to create hb_buffer_t");
  }
  HbBufferHandle hbBuffer(hbBufferRaw);
  if (cluster.m_codePoints.size() > std::numeric_limits<int>::max()) {
    throw std::length_error("Text cluster is too long for HarfBuzz");
  }
  const int count = static_cast<int>(cluster.m_codePoints.size());
  hb_buffer_add_codepoints(hbBuffer.get(), cluster.m_codePoints.data(), count,
                           0, count);
  hb_buffer_guess_segment_properties(hbBuffer.get());
  if (direction != HB_DIRECTION_INVALID &&
      hb_buffer_get_direction(hbBuffer.get()) != direction) {
    hb_buffer_set_direction(hbBuffer.get(), direction);
  }
  hb_shape(font.m_hbFont.get(), hbBuffer.get(), nullptr, 0);

  const unsigned int glyphCount = hb_buffer_get_length(hbBuffer.get());
  if (glyphCount == 0U) {
    throw std::runtime_error("Failed to obtain glyph for rendering");
  }
  const hb_glyph_info_t *glyphInfos =
      hb_buffer_get_glyph_infos(hbBuffer.get(), nullptr);
  const hb_glyph_position_t *glyphPositions =
      hb_buffer_get_glyph_positions(hbBuffer.get(), nullptr);
  std::vector<ShapedGlyph> shapedGlyphs;
  shapedGlyphs.reserve(glyphCount);
  const auto round26dot6 = [](hb_position_t value) {
    return static_cast<int>(std::lround(static_cast<double>(value) / 64.0));
  };
  for (unsigned int i = 0; i < glyphCount; ++i) {
    shapedGlyphs.push_back({glyphInfos[i].codepoint,
                            round26dot6(glyphPositions[i].x_advance),
                            round26dot6(glyphPositions[i].y_advance),
                            round26dot6(glyphPositions[i].x_offset),
                            round26dot6(glyphPositions[i].y_offset)});
  }
  return shapedGlyphs;
}

[[nodiscard]] GlyphSurface renderMonochromeGlyph(FT_Face face,
                                                 hb_codepoint_t glyphId) {
  if (RASTER_TIME(OutlineLoad, FT_Load_Glyph(face, glyphId, FT_LOAD_DEFAULT)) !=
      0) {
    throw std::runtime_error("FT_Load_Glyph failed");
  }
  RASTER_RECORD(EmbeddedBitmap, calls,
                face->glyph->format == FT_GLYPH_FORMAT_BITMAP);
  RASTER_RECORD(Ordinary, calls, face->glyph->format != FT_GLYPH_FORMAT_BITMAP);
  if (RASTER_TIME(OutlineRender,
                  FT_Render_Glyph(face->glyph, FT_RENDER_MODE_NORMAL)) != 0) {
    throw std::runtime_error("FT_Render_Glyph failed");
  }

  const FT_GlyphSlot slot = face->glyph;
  GlyphSurface surface;
  const int width = static_cast<int>(slot->bitmap.width);
  const int height = static_cast<int>(slot->bitmap.rows);
  RASTER_SCOPE(BitmapExpand, width, height, 4);
  surface.m_image.resize(width, height);
  surface.m_image.clear(0, 0, 0, 0);
  surface.m_bearingX = slot->bitmap_left;
  surface.m_bearingY = slot->bitmap_top;
  surface.m_advance = static_cast<int>(
      std::lround(static_cast<double>(slot->advance.x) / 64.0));

  auto &rgba = surface.m_image.rgba();
  for (int y = 0; y < height; ++y) {
    const auto *srcRow =
        slot->bitmap.buffer + static_cast<std::size_t>(y) * slot->bitmap.pitch;
    for (int x = 0; x < width; ++x) {
      const uint8_t alpha = srcRow[x];
      const std::size_t pixelIndex =
          (static_cast<std::size_t>(y) * static_cast<std::size_t>(width) +
           static_cast<std::size_t>(x)) *
          4U;
      rgba[pixelIndex + 0U] = 255U;
      rgba[pixelIndex + 1U] = 255U;
      rgba[pixelIndex + 2U] = 255U;
      rgba[pixelIndex + 3U] = alpha;
    }
  }
  return surface;
}

[[nodiscard]] GlyphSurface renderBitmapSlot(const FT_GlyphSlot slot) {
  GlyphSurface surface;
  const int width = static_cast<int>(slot->bitmap.width);
  const int height = static_cast<int>(slot->bitmap.rows);
  RASTER_SCOPE(BitmapExpand, width, height, 4);
  surface.m_image.resize(width, height);
  surface.m_image.clear(0U, 0U, 0U, 0U);
  surface.m_bearingX = slot->bitmap_left;
  surface.m_bearingY = slot->bitmap_top;
  surface.m_advance = static_cast<int>(
      std::lround(static_cast<double>(slot->advance.x) / 64.0));

  auto &rgba = surface.m_image.rgba();
  const FT_Bitmap &bitmap = slot->bitmap;
  for (int y = 0; y < height; ++y) {
    const auto *srcRow =
        bitmap.buffer + static_cast<std::size_t>(y) * bitmap.pitch;
    for (int x = 0; x < width; ++x) {
      const std::size_t pixelIndex =
          (static_cast<std::size_t>(y) * static_cast<std::size_t>(width) +
           static_cast<std::size_t>(x)) *
          4U;
      switch (bitmap.pixel_mode) {
        case FT_PIXEL_MODE_BGRA: {
          const std::size_t srcIndex = static_cast<std::size_t>(x) * 4U;
          const unsigned int alpha = srcRow[srcIndex + 3U];
          for (unsigned int c = 0; c < 3; ++c) {
            const unsigned int premul = srcRow[srcIndex + 2U - c];
            rgba[pixelIndex + c] = static_cast<uint8_t>(
                alpha == 0
                    ? 0
                    : std::min(255U, (premul * 255U + alpha / 2U) / alpha));
          }
          rgba[pixelIndex + 3U] = static_cast<uint8_t>(alpha);
          break;
        }
        case FT_PIXEL_MODE_GRAY: {
          const uint8_t alpha = srcRow[x];
          rgba[pixelIndex + 0U] = 255U;
          rgba[pixelIndex + 1U] = 255U;
          rgba[pixelIndex + 2U] = 255U;
          rgba[pixelIndex + 3U] = alpha;
          break;
        }
        case FT_PIXEL_MODE_MONO: {
          const uint8_t alpha = (srcRow[static_cast<std::size_t>(x) / 8U] &
                                 (0x80U >> (static_cast<unsigned int>(x) & 7U)))
                                    ? 255U
                                    : 0U;
          rgba[pixelIndex + 0U] = 255U;
          rgba[pixelIndex + 1U] = 255U;
          rgba[pixelIndex + 2U] = 255U;
          rgba[pixelIndex + 3U] = alpha;
          break;
        }
        default:
          throw std::runtime_error("Unsupported FT_Bitmap pixel_mode");
      }
    }
  }
  return surface;
}

[[nodiscard]] GlyphSurface renderEmbeddedGlyph(FT_Face face,
                                               hb_codepoint_t glyphId) {
  if (RASTER_TIME(
          ColorSlotLoad,
          FT_Load_Glyph(face, glyphId, FT_LOAD_COLOR | FT_LOAD_DEFAULT)) != 0) {
    throw std::runtime_error("FT_Load_Glyph(FT_LOAD_COLOR) failed");
  }
  const FT_GlyphSlot slot = face->glyph;
  if (slot->format == FT_GLYPH_FORMAT_BITMAP) {
    RASTER_RECORD(EmbeddedBitmap, calls, 1);
    return renderBitmapSlot(slot);
  }
  if (slot->format == FT_GLYPH_FORMAT_SVG) {
    throw std::runtime_error(
        "SVG glyphs are not supported. An SVG renderer is required.");
  }
  if (RASTER_TIME(OutlineRender,
                  FT_Render_Glyph(slot, FT_RENDER_MODE_NORMAL)) != 0) {
    throw std::runtime_error("FT_Render_Glyph failed");
  }
  RASTER_RECORD(Ordinary, calls, 1);
  return renderBitmapSlot(slot);
}

[[nodiscard]] GlyphSurface
renderSingleGlyph(FontContext &font, hb_codepoint_t glyphId,
                  unsigned int paletteIndex, const ColrV1RenderOptions &options,
                  ColrV1RenderStats *stats,
                  const std::optional<ForegroundColor> &foreground) {
  RASTER_SCOPE(SingleGlyph, 0, 0, 0, glyphId);
  FT_Face face = font.m_face.get();
  hb_face_t *hbFace = font.m_hbFace.get();
  if (stats != nullptr) {
    *stats = {};
  }
  const bool hasV1 = hasColrV1RootPaint(font, glyphId);
  if (hasV1 ||
      hb_ot_color_glyph_get_layers(hbFace, glyphId, 0, nullptr, nullptr) > 0) {
    ColorPalette palette =
        loadPalette(face, hbFace, clampPaletteIndex(hbFace, paletteIndex));
    if (foreground) {
      palette.m_foregroundColor = *foreground;
    }
    if (hasV1) {
      RASTER_RECORD(ColrV1, calls, 1);
      return renderColrV1Glyph(face, glyphId, palette, options, stats);
    }
    RASTER_RECORD(ColrV0, calls, 1);
    return renderColrV0Glyph(face, hbFace, glyphId, palette);
  }
  if (FT_HAS_COLOR(face)) {
    try {
      return renderEmbeddedGlyph(face, glyphId);
    } catch (const std::exception &ex) {
      if (std::string_view(ex.what()).find("SVG glyph") !=
          std::string_view::npos) {
        throw;
      }
    }
  }
  return renderMonochromeGlyph(face, glyphId);
}

[[nodiscard]] ClusterRenderResult
renderGlyphCluster(FontContext &font, const TextCluster &cluster,
                   const std::vector<ShapedGlyph> &shapedGlyphs,
                   unsigned int paletteIndex, GlyphRenderCache &glyphCache,
                   CacheStats &cacheStats, const ColrV1RenderOptions &options,
                   const std::optional<ForegroundColor> &foreground) {
  if (shapedGlyphs.empty()) {
    throw std::runtime_error("Shaping result for the cluster is empty");
  }
  ClusterRenderResult result;

  struct PositionedGlyph {
    const GlyphSurface *m_surface = nullptr;
    int m_left = 0;
    int m_top = 0;
  };

  std::vector<PositionedGlyph> positionedGlyphs;
  positionedGlyphs.reserve(shapedGlyphs.size());

  int penX = 0;
  int penY = 0;
  bool hasBounds = false;
  int minX = 0;
  int maxX = 0;
  int minY = 0;
  int maxY = 0;

  for (const ShapedGlyph &glyph : shapedGlyphs) {
    const GlyphCacheKey cacheKey{&font, glyph.m_glyphId, paletteIndex,
                                 foreground};
    auto cacheIt = RASTER_TIME(GlyphLookup, glyphCache.find(cacheKey));
    if (cacheIt == glyphCache.end()) {
      RASTER_RECORD(GlyphMiss, calls, 1);
      ++cacheStats.m_glyphMisses;
      CachedGlyphRender cachedGlyph;
      ColrV1RenderStats glyphStats;
      try {
        cachedGlyph.m_surface =
            renderSingleGlyph(font, glyph.m_glyphId, paletteIndex, options,
                              &glyphStats, foreground);
      } catch (const std::exception &ex) {
        throw std::runtime_error(
            "glyph render failure glyph=" + std::to_string(glyph.m_glyphId) +
            " cluster=[" + describeCluster(cluster) + "] reason=" + ex.what());
      }
      cachedGlyph.m_colrV1Stats = glyphStats;
      cacheIt = glyphCache.emplace(cacheKey, std::move(cachedGlyph)).first;
    } else {
      RASTER_RECORD(GlyphHit, calls, 1);
      ++cacheStats.m_glyphHits;
    }
    if (cacheIt->second.m_colrV1Stats.m_totalPaints > 0) {
      accumulateColrV1Stats(result.m_colrV1Stats,
                            cacheIt->second.m_colrV1Stats);
      ++result.m_colrV1GlyphCount;
    }
    PositionedGlyph positioned;
    positioned.m_left =
        penX + glyph.m_xOffset + cacheIt->second.m_surface.m_bearingX;
    positioned.m_top =
        penY + glyph.m_yOffset + cacheIt->second.m_surface.m_bearingY;
    positioned.m_surface = &cacheIt->second.m_surface;

    if (positioned.m_surface->m_image.width() > 0 &&
        positioned.m_surface->m_image.height() > 0) {
      const int left = positioned.m_left;
      const int right = left + positioned.m_surface->m_image.width();
      const int top = positioned.m_top;
      const int bottom = top - positioned.m_surface->m_image.height();
      if (!hasBounds) {
        minX = left;
        maxX = right;
        minY = bottom;
        maxY = top;
        hasBounds = true;
      } else {
        minX = std::min(minX, left);
        maxX = std::max(maxX, right);
        minY = std::min(minY, bottom);
        maxY = std::max(maxY, top);
      }
    }

    penX += glyph.m_xAdvance;
    penY += glyph.m_yAdvance;
    positionedGlyphs.push_back(std::move(positioned));
  }
  result.m_shapedGlyphs = shapedGlyphs;
  GlyphSurface &clusterSurface = result.m_surface;
  clusterSurface.m_advance = penX;
  clusterSurface.m_bearingX = hasBounds ? minX : 0;
  clusterSurface.m_bearingY = hasBounds ? maxY : 0;

  if (!hasBounds) {
    RASTER_SCOPE(ClusterInit, 1, 1, 4);
    clusterSurface.m_image.resize(1, 1);
    return result;
  }

  if (shapedGlyphs.size() == 1) {
    const Bitmap &source = positionedGlyphs.front().m_surface->m_image;
    {
      RASTER_SCOPE(ClusterCopy, source.width(), source.height(), 4);
      clusterSurface.m_image = source;
    }
    // Blitting onto transparent black preserves every nonzero-alpha pixel.
    // Keep the cache intact and canonicalize transparent pixels in the copy.
    RASTER_SCOPE(ClusterNormalize, source.width(), source.height());
    auto &rgba = clusterSurface.m_image.rgba();
    for (std::size_t i = 0; i < rgba.size(); i += 4) {
      if (rgba[i + 3] == 0)
        rgba[i] = rgba[i + 1] = rgba[i + 2] = 0;
    }
    return result;
  }

  {
    RASTER_SCOPE(ClusterInit, maxX - minX, maxY - minY, 4);
    clusterSurface.m_image.resize(maxX - minX, maxY - minY);
  }
  for (const PositionedGlyph &glyph : positionedGlyphs) {
    if (glyph.m_surface->m_image.width() <= 0 ||
        glyph.m_surface->m_image.height() <= 0) {
      continue;
    }
    const int offsetX = glyph.m_left - minX;
    const int offsetY = maxY - glyph.m_top;
    RASTER_SCOPE(ClusterBlit, glyph.m_surface->m_image.width(),
                 glyph.m_surface->m_image.height());
    clusterSurface.m_image.blit(glyph.m_surface->m_image, offsetX, offsetY);
  }

  return result;
}

[[nodiscard]] ClusterRenderResult
renderGlyphCluster(FontContext &font, const TextCluster &cluster,
                   unsigned int paletteIndex, GlyphRenderCache &glyphCache,
                   CacheStats &cacheStats, const ColrV1RenderOptions &options) {
  const std::vector<ShapedGlyph> shapedGlyphs = shapeTextCluster(font, cluster);
  return renderGlyphCluster(font, cluster, shapedGlyphs, paletteIndex,
                            glyphCache, cacheStats, options, {});
}

[[nodiscard]] bool
verifyClusterMetrics(int actualAdvance, int expectedAdvance,
                     int expectedYAdvance,
                     const std::vector<std::uint32_t> &codePoints) {
  bool ok = true;
  if (actualAdvance != expectedAdvance) {
    std::cerr << "cluster advance mismatch"
              << " expected=" << expectedAdvance << " actual=" << actualAdvance
              << " cluster=";
    for (std::uint32_t codePoint : codePoints) {
      std::cerr << " U+" << std::uppercase << std::hex << codePoint;
    }
    std::cerr << std::dec << '\n';
    ok = false;
  }
  if (expectedYAdvance != 0) {
    std::cerr << "Warning: clusters containing yAdvance are not verified"
              << " expectedYAdvance=" << expectedYAdvance << '\n';
  }
  return ok;
}

} // namespace doku::text::detail

namespace doku::text {
using namespace detail;

namespace {

// The atlas stores a single composited bitmap for each shaped cluster.
struct GlyphImageMetrics {
  int width = 0;
  int height = 0;
  int bearingX = 0;
  int bearingY = 0;
  bool usesColor = false;
};

struct ResolvedShapedCluster {
  TextCluster cluster;
  std::vector<ShapedGlyph> shapedGlyphs;
  FontContext *font = nullptr;
  FontRole requestedRole = FontRole::Text;
  std::vector<std::string> attemptedFonts;
  std::size_t sourceClusterIndex = 0;
  bool fallbackApplied = false;
  bool isColorGlyph = false;
};

[[nodiscard]] int toPixels(FT_Pos value) {
  return static_cast<int>(std::lround(static_cast<double>(value) / 64.0));
}

[[nodiscard]] LineMetrics
buildLineMetrics(const std::vector<RasterizedGlyph> &glyphs,
                 const std::vector<const FontContext *> &usedFonts,
                 unsigned int pixelSize, int lineWidth) {
  LineMetrics metrics;
  metrics.pixelSize = pixelSize;
  for (const FontContext *font : usedFonts) {
    metrics.ascent = std::max(metrics.ascent,
                              toPixels(font->m_face->size->metrics.ascender));
    metrics.descent = std::max(
        metrics.descent, -toPixels(font->m_face->size->metrics.descender));
    const int lineHeight = toPixels(font->m_face->size->metrics.height);
    metrics.lineGap =
        std::max(metrics.lineGap,
                 std::max(lineHeight - metrics.ascent - metrics.descent, 0));
  }
  metrics.baseline = metrics.ascent;
  metrics.lineWidth = lineWidth;

  bool hasBounds = false;
  for (const RasterizedGlyph &positioned : glyphs) {
    const GlyphBitmap &glyph = positioned.glyph;
    if (glyph.image.width <= 0 || glyph.image.height <= 0) {
      continue;
    }
    const int minX = positioned.penX + glyph.bearingX;
    const int maxX = minX + glyph.image.width;
    const int maxY = glyph.bearingY;
    const int minY = maxY - glyph.image.height;
    if (!hasBounds) {
      metrics.boundingBox = {minX, minY, maxX, maxY};
      hasBounds = true;
    } else {
      metrics.boundingBox.minX = std::min(metrics.boundingBox.minX, minX);
      metrics.boundingBox.minY = std::min(metrics.boundingBox.minY, minY);
      metrics.boundingBox.maxX = std::max(metrics.boundingBox.maxX, maxX);
      metrics.boundingBox.maxY = std::max(metrics.boundingBox.maxY, maxY);
    }
  }
  return metrics;
}

[[nodiscard]] bool glyphUsesColorRendering(FontContext &font,
                                           hb_codepoint_t glyphId) {
  hb_face_t *hbFace = font.m_hbFace.get();
  if (hasColrV1RootPaint(font, glyphId) ||
      hb_ot_color_glyph_get_layers(hbFace, glyphId, 0, nullptr, nullptr) > 0) {
    return true;
  }
  FT_Face face = font.m_face.get();
  if ((!FT_HAS_FIXED_SIZES(face) && !FT_HAS_SVG(face)) || !FT_HAS_COLOR(face) ||
      FT_Load_Glyph(face, glyphId, FT_LOAD_COLOR | FT_LOAD_DEFAULT) != 0) {
    return false;
  }
  return face->glyph->format == FT_GLYPH_FORMAT_SVG ||
         (face->glyph->format == FT_GLYPH_FORMAT_BITMAP &&
          face->glyph->bitmap.pixel_mode == FT_PIXEL_MODE_BGRA);
}

[[nodiscard]] bool
clusterUsesColorRendering(FontContext &font,
                          const std::vector<ShapedGlyph> &shapedGlyphs) {
  for (const ShapedGlyph &glyph : shapedGlyphs) {
    if (glyphUsesColorRendering(font, glyph.m_glyphId)) {
      return true;
    }
  }
  return false;
}

[[nodiscard]] int computeShapedAdvance(const std::vector<ShapedGlyph> &glyphs) {
  int advance = 0;
  for (const ShapedGlyph &glyph : glyphs) {
    advance += glyph.m_xAdvance;
  }
  return advance;
}

[[nodiscard]] std::uint64_t fnv1aAppend(std::uint64_t hash,
                                        std::string_view text) {
  constexpr std::uint64_t OFFSET_BASIS = 1469598103934665603ULL;
  constexpr std::uint64_t PRIME = 1099511628211ULL;
  if (hash == 0) {
    hash = OFFSET_BASIS;
  }
  for (const unsigned char ch : text) {
    hash ^= static_cast<std::uint64_t>(ch);
    hash *= PRIME;
  }
  return hash;
}

[[nodiscard]] std::uint64_t fnv1aAppend(std::uint64_t hash,
                                        std::uint64_t value) {
  constexpr std::uint64_t PRIME = 1099511628211ULL;
  if (hash == 0) {
    hash = 1469598103934665603ULL;
  }
  for (unsigned int i = 0; i < 8U; ++i) {
    const std::uint8_t byte =
        static_cast<std::uint8_t>((value >> (i * 8U)) & 0xFFU);
    hash ^= static_cast<std::uint64_t>(byte);
    hash *= PRIME;
  }
  return hash;
}

[[nodiscard]] GlyphHandle makeGlyphHandle(std::string_view fontPath,
                                          std::uint32_t glyphId,
                                          const TextLayoutContext &context,
                                          bool isColorGlyph) {
  std::uint64_t hash = 0;
  hash = fnv1aAppend(hash, fontPath);
  hash = fnv1aAppend(hash, static_cast<std::uint64_t>(glyphId));
  hash = fnv1aAppend(hash, static_cast<std::uint64_t>(context.pixelSize));
  hash = fnv1aAppend(hash, static_cast<std::uint64_t>(context.paletteIndex));
  if (context.foregroundColor) {
    hash = fnv1aAppend(hash, foregroundKey(context.foregroundColor));
  }
  hash = fnv1aAppend(hash, static_cast<std::uint64_t>(isColorGlyph ? 1U : 0U));
  return GlyphHandle{hash};
}

[[nodiscard]] MaterialKind pickMaterialKind(bool isColorGlyph) {
  return isColorGlyph ? MaterialKind::ColorBitmap : MaterialKind::AlphaMask;
}

[[nodiscard]] SamplerKind pickSamplerKind(bool /* isColorGlyph */) {
  return SamplerKind::LinearClamp;
}

[[nodiscard]] BlendHint pickBlendHint(bool isColorGlyph) {
  return isColorGlyph ? BlendHint::PremultipliedAlpha : BlendHint::Coverage;
}

class BidiParagraph {
public:
  explicit BidiParagraph(std::string_view text) {
    if (std::all_of(text.begin(), text.end(), [](unsigned char c) { return c < 128; })) {
      return;
    }
    const SBCodepointSequence sequence{SBStringEncodingUTF8, text.data(),
                                       text.size()};
    m_algorithm.reset(SBAlgorithmCreate(&sequence));
    if (!m_algorithm) throw std::bad_alloc();
    for (std::size_t start = 0; start < text.size();) {
      ParagraphHandle paragraph(SBAlgorithmCreateParagraph(
          m_algorithm.get(), start, text.size() - start, SBLevelDefaultLTR));
      if (!paragraph) throw std::bad_alloc();
      const auto length = SBParagraphGetLength(paragraph.get());
      if (length == 0) throw std::runtime_error("Empty bidi paragraph");
      m_paragraphs.push_back(std::move(paragraph));
      start += length;
    }
  }

  [[nodiscard]] SBLevel levelAt(std::size_t byteOffset) const {
    for (const auto &paragraph : m_paragraphs) {
      const auto start = SBParagraphGetOffset(paragraph.get());
      if (byteOffset >= start && byteOffset - start < SBParagraphGetLength(paragraph.get()))
        return SBParagraphGetLevelsPtr(paragraph.get())[byteOffset - start];
    }
    return 0;
  }

  // Resolve each soft line from its original paragraph (including its
  // embedding controls and base direction), not from the isolated substring.
  void applyVisualOrder(TextShapeResult &shape, std::size_t firstByte) const {
    if (m_paragraphs.empty() || shape.clusters.empty()) return;
    const auto &clusters = shape.clusters;
    auto &order = shape.visualClusterOrder;
    order.reserve(clusters.size());
    const auto indexAt = [&](std::size_t byte) {
      return static_cast<std::size_t>(std::lower_bound(
          clusters.begin(), clusters.end(), byte,
          [=](const ShapedCluster &cluster, std::size_t offset) {
            return cluster.beginByteOffset < offset;
          }) - clusters.begin());
    };
    for (const auto &paragraph : m_paragraphs) {
      const auto start = SBParagraphGetOffset(paragraph.get());
      const auto lo = std::max<std::size_t>(start, firstByte);
      const auto hi = std::min<std::size_t>(
          start + SBParagraphGetLength(paragraph.get()), firstByte + shape.text.size());
      if (lo >= hi) continue;
      const LineHandle line(SBParagraphCreateLine(paragraph.get(), lo, hi - lo));
      if (!line) throw std::bad_alloc();
      const auto *runs = SBLineGetRunsPtr(line.get());
      const auto count = SBLineGetRunCount(line.get());
      for (SBUInteger i = 0; i < count; ++i) {
        const auto &run = runs[i];
        auto begin = indexAt(run.offset);
        auto end = indexAt(run.offset + run.length);
        const bool rtl = (run.level & 1) != 0;
        while (begin < end) {
          const auto index = rtl ? --end : begin++;
          shape.clusters[index].rightToLeft = rtl;
          order.push_back(index);
        }
      }
    }
    if (order.size() != clusters.size()) {
      throw std::runtime_error("Bidi line did not cover every shaped cluster");
    }
  }

private:
  using AlgorithmHandle = std::unique_ptr<std::remove_pointer_t<SBAlgorithmRef>,
                                           decltype([](SBAlgorithmRef p) { SBAlgorithmRelease(p); })>;
  using ParagraphHandle = std::unique_ptr<std::remove_pointer_t<SBParagraphRef>,
                                           decltype([](SBParagraphRef p) { SBParagraphRelease(p); })>;
  using LineHandle = std::unique_ptr<std::remove_pointer_t<SBLineRef>,
                                    decltype([](SBLineRef p) { SBLineRelease(p); })>;
  AlgorithmHandle m_algorithm;
  std::vector<ParagraphHandle> m_paragraphs;
};

[[nodiscard]] hb_script_t clusterScript(const TextCluster &cluster) {
  for (const auto codePoint : cluster.m_codePoints) {
    const auto script =
        hb_unicode_script(hb_unicode_funcs_get_default(), codePoint);
    if (script != HB_SCRIPT_COMMON && script != HB_SCRIPT_INHERITED &&
        script != HB_SCRIPT_UNKNOWN) {
      return script;
    }
  }
  return HB_SCRIPT_COMMON;
}

// Shaping clusters are raster/atlas units, not editing boundaries. Shape
// adjacent graphemes together and keep HarfBuzz's byte mapping through ligatures.
[[nodiscard]] std::vector<ResolvedShapedCluster> shapeContextualRuns(
    std::vector<ResolvedShapedCluster> clusters, std::string_view text,
    const BidiParagraph &bidi) {
  if (text.size() > static_cast<std::size_t>(std::numeric_limits<int>::max())) {
    throw std::length_error("Text line is too long for HarfBuzz");
  }
  std::vector<ResolvedShapedCluster> result;
  result.reserve(clusters.size());
  HbBufferHandle buffer(hb_buffer_create());
  if (!buffer || !hb_buffer_allocation_successful(buffer.get())) {
    throw std::bad_alloc();
  }
  for (std::size_t begin = 0; begin < clusters.size();) {
    if (clusters[begin].font == nullptr) {
      result.push_back(std::move(clusters[begin++]));
      continue;
    }
    const auto level = bidi.levelAt(clusters[begin].cluster.m_beginByteOffset);
    const auto direction = (level & 1) ? HB_DIRECTION_RTL : HB_DIRECTION_LTR;
    const auto sameFont = [&](std::size_t i) {
      return bidi.levelAt(clusters[i].cluster.m_beginByteOffset) == level &&
             clusters[i].font == clusters[begin].font &&
             clusters[i].requestedRole == clusters[begin].requestedRole &&
             clusters[i - 1].cluster.m_endByteOffset ==
                 clusters[i].cluster.m_beginByteOffset;
    };
    auto script = clusterScript(clusters[begin].cluster);
    std::size_t end = begin + 1;
    while (end < clusters.size() && sameFont(end)) {
      const auto next = clusterScript(clusters[end].cluster);
      if (script == HB_SCRIPT_COMMON) {
        script = next;
      } else if (next != HB_SCRIPT_COMMON && next != script) {
        break;
      }
      ++end;
    }
    const auto keepOriginal = [&] {
      for (auto i = begin; i < end; ++i) {
        auto &cluster = clusters[i];
        if (cluster.shapedGlyphs.empty()) {
          cluster.shapedGlyphs =
              shapeTextCluster(*cluster.font, cluster.cluster, direction);
          cluster.isColorGlyph =
              clusterUsesColorRendering(*cluster.font, cluster.shapedGlyphs);
        }
        result.push_back(std::move(cluster));
      }
    };
    // A one-grapheme font run can still need neighboring joining context.
    if (end - begin == 1 &&
        (text.size() == clusters[begin].cluster.m_endByteOffset -
                           clusters[begin].cluster.m_beginByteOffset ||
         script == HB_SCRIPT_COMMON)) {
      keepOriginal();
      begin = end;
      continue;
    }
    const auto firstByte = clusters[begin].cluster.m_beginByteOffset;
    const auto endByte = clusters[end - 1].cluster.m_endByteOffset;
    hb_buffer_reset(buffer.get());
    hb_buffer_set_cluster_level(buffer.get(), HB_BUFFER_CLUSTER_LEVEL_MONOTONE_GRAPHEMES);
    const bool rtl = direction == HB_DIRECTION_RTL;
    hb_buffer_set_direction(buffer.get(), direction);
    hb_buffer_set_script(buffer.get(), script);
    hb_buffer_set_language(buffer.get(), hb_language_get_default());
    hb_buffer_add_utf8(buffer.get(), text.data(), static_cast<int>(text.size()),
                       static_cast<unsigned>(firstByte),
                       static_cast<int>(endByte - firstByte));
    // HarfBuzz keeps surrounding UTF-8 as context, but all scalars in an
    // editing grapheme must share the original byte offset.
    unsigned beforeShape = 0;
    auto *rawInfos = hb_buffer_get_glyph_infos(buffer.get(), &beforeShape);
    auto grapheme = begin;
    for (unsigned i = 0; i < beforeShape; ++i) {
      while (grapheme + 1 < end &&
             rawInfos[i].cluster >= clusters[grapheme].cluster.m_endByteOffset) {
        ++grapheme;
      }
      rawInfos[i].cluster =
          static_cast<unsigned>(clusters[grapheme].cluster.m_beginByteOffset);
    }
    hb_shape(clusters[begin].font->m_hbFont.get(), buffer.get(), nullptr, 0);
    if (!hb_buffer_allocation_successful(buffer.get())) {
      throw std::bad_alloc();
    }
    unsigned count = 0;
    const auto *infos = hb_buffer_get_glyph_infos(buffer.get(), &count);
    const auto *positions = hb_buffer_get_glyph_positions(buffer.get(), nullptr);
    if (count == 0 || std::any_of(infos, infos + count, [](const auto &info) {
          return info.codepoint == 0;
        })) {
      keepOriginal();
      begin = end;
      continue;
    }
    const auto round26dot6 = [](hb_position_t value) {
      return static_cast<int>(std::lround(static_cast<double>(value) / 64.0));
    };
    auto logical = begin;
    // RTL shaping preserves the cluster sign, but visual ordering belongs to
    // the line layout and must not reorder the text used by the wrapping pass.
    unsigned group = rtl ? count : 0;
    while (rtl ? group != 0 : group < count) {
      unsigned lo = rtl ? group - 1 : group;
      unsigned hi = rtl ? group : group + 1;
      if (rtl) {
        while (lo != 0 && infos[lo - 1].cluster == infos[lo].cluster) --lo;
      } else {
        while (hi < count && infos[hi].cluster == infos[lo].cluster) ++hi;
      }
      const std::size_t boundary = rtl
          ? (lo != 0 ? infos[lo - 1].cluster : endByte)
          : (hi < count ? infos[hi].cluster : endByte);
      auto resolved = std::move(clusters[logical++]);
      resolved.shapedGlyphs.clear();
      while (logical < end &&
             clusters[logical].cluster.m_beginByteOffset < boundary) {
        auto &merged = clusters[logical++].cluster;
        resolved.cluster.m_codePoints.insert(resolved.cluster.m_codePoints.end(),
            merged.m_codePoints.begin(), merged.m_codePoints.end());
        resolved.cluster.m_endByteOffset = merged.m_endByteOffset;
      }
      for (auto i = lo; i < hi; ++i) {
        resolved.shapedGlyphs.push_back({infos[i].codepoint,
          round26dot6(positions[i].x_advance), round26dot6(positions[i].y_advance),
          round26dot6(positions[i].x_offset), round26dot6(positions[i].y_offset)});
      }
      resolved.isColorGlyph = clusterUsesColorRendering(*resolved.font, resolved.shapedGlyphs);
      result.push_back(std::move(resolved));
      group = rtl ? lo : hi;
    }
    begin = end;
  }
  return result;
}

[[nodiscard]] GlyphHandle clusterGlyphHandle(const ShapedCluster &cluster,
                                             const TextLayoutContext &context) {
  if (cluster.glyphs.empty()) {
    return {};
  }
  const ShapedGlyphInfo &first = cluster.glyphs.front();
  const GlyphHandle firstHandle = makeGlyphHandle(
      cluster.fontPath, first.glyphId, context, first.isColorGlyph);
  if (cluster.glyphs.size() == 1 && first.xOffset == 0 && first.yOffset == 0) {
    return firstHandle;
  }

  // A composition can share its first glyph with a different cluster.
  std::uint64_t hash = fnv1aAppend(firstHandle.value, "cluster");
  for (const ShapedGlyphInfo &glyph : cluster.glyphs) {
    hash = fnv1aAppend(hash, static_cast<std::uint64_t>(glyph.glyphId));
    hash = fnv1aAppend(hash, static_cast<std::uint64_t>(glyph.xAdvance));
    hash = fnv1aAppend(hash, static_cast<std::uint64_t>(glyph.yAdvance));
    hash = fnv1aAppend(hash, static_cast<std::uint64_t>(glyph.xOffset));
    hash = fnv1aAppend(hash, static_cast<std::uint64_t>(glyph.yOffset));
  }
  return {hash};
}

[[nodiscard]] bool bitmapUsesColorRendering(const BitmapImage &image) {
  for (std::size_t offset = 0; offset + 3U < image.rgba.size(); offset += 4U) {
    const std::uint8_t r = image.rgba[offset];
    const std::uint8_t g = image.rgba[offset + 1U];
    const std::uint8_t b = image.rgba[offset + 2U];
    if (r != g || g != b) {
      return true;
    }
  }
  return false;
}

[[nodiscard]] GlyphImageMetrics glyphImageMetrics(const GlyphBitmap &glyph,
                                                  bool usesColor) {
  return {glyph.image.width, glyph.image.height, glyph.bearingX, glyph.bearingY,
          usesColor};
}

void setImageMetrics(GlyphBitmap &glyph, const GlyphImageMetrics &metrics) {
  glyph.image.width = metrics.width;
  glyph.image.height = metrics.height;
  glyph.bearingX = metrics.bearingX;
  glyph.bearingY = metrics.bearingY;
}

[[nodiscard]] FloatRect toNormalizedUvRect(const Rect &pixelRect, int pageWidth,
                                           int pageHeight) {
  FloatRect uvRect;
  if (pageWidth <= 0 || pageHeight <= 0) {
    return uvRect;
  }
  uvRect.minX =
      static_cast<float>(pixelRect.minX) / static_cast<float>(pageWidth);
  uvRect.minY =
      static_cast<float>(pixelRect.minY) / static_cast<float>(pageHeight);
  uvRect.maxX =
      static_cast<float>(pixelRect.maxX) / static_cast<float>(pageWidth);
  uvRect.maxY =
      static_cast<float>(pixelRect.maxY) / static_cast<float>(pageHeight);
  return uvRect;
}

[[nodiscard]] bool hasCompleteRgba(const BitmapImage &image) {
  return image.width > 0 && image.height > 0 &&
         image.rgba.size() / 4U / static_cast<std::size_t>(image.width) >=
             static_cast<std::size_t>(image.height);
}

void copyGlyphToAtlas(BitmapImage &dst, const BitmapImage &src, int offsetX,
                      int offsetY, MaterialKind material) {
  RASTER_SCOPE(AtlasCopy, src.width, src.height, 4);
  for (int y = 0; y < src.height; ++y) {
    const int dstY = offsetY + y;
    if (dstY < 0 || dstY >= dst.height) {
      continue;
    }
    for (int x = 0; x < src.width; ++x) {
      const int dstX = offsetX + x;
      if (dstX < 0 || dstX >= dst.width) {
        continue;
      }
      const std::size_t srcIndex =
          (static_cast<std::size_t>(y) * static_cast<std::size_t>(src.width) +
           static_cast<std::size_t>(x)) *
          4U;
      const std::size_t dstIndex = (static_cast<std::size_t>(dstY) *
                                        static_cast<std::size_t>(dst.width) +
                                    static_cast<std::size_t>(dstX)) *
                                   4U;
      auto *texel = dst.rgba.data() + dstIndex;
      if (material == MaterialKind::AlphaMask) {
        std::fill_n(texel, 4, src.rgba[srcIndex + 3U]);
      } else {
        std::copy_n(src.rgba.data() + srcIndex, 4, texel);
      }
    }
  }
}

[[nodiscard]] auto fontPaths(const FontFallbackChain &chain) {
  return std::array{&chain.textFonts, &chain.emojiFonts, &chain.symbolFonts};
}

[[nodiscard]] DiagnosticsSummary
buildDiagnosticsSummary(const std::vector<Diagnostic> &diagnostics,
                        const LineSummary &summary) {
  DiagnosticsSummary result;
  result.fallbackAppliedCount = summary.fallbackCount;
  result.colorGlyphCount = summary.colorGlyphCount;
  for (const Diagnostic &diagnostic : diagnostics) {
    if (diagnostic.code == DiagnosticCode::MissingGlyphCluster) {
      result.missingGlyphClusters.push_back(diagnostic.clusterText);
    }
    if (diagnostic.code == DiagnosticCode::AtlasGlyphTooLarge) {
      ++result.atlasOverflowCount;
    }
    if (diagnostic.code == DiagnosticCode::LineOverflow) {
      ++result.lineOverflowCount;
    }
  }
  return result;
}

[[nodiscard]] bool isFallbackChainEmpty(const FontFallbackChain &chain) {
  return chain.textFonts.empty() && chain.emojiFonts.empty() &&
         chain.symbolFonts.empty();
}

[[nodiscard]] std::string
selectMetricsFontPath(const FontFallbackChain &chain) {
  if (!chain.textFonts.empty()) {
    return chain.textFonts.front();
  }
  if (!chain.emojiFonts.empty()) {
    return chain.emojiFonts.front();
  }
  if (!chain.symbolFonts.empty()) {
    return chain.symbolFonts.front();
  }
  throw std::invalid_argument(
      "DokuText: FontFallbackChain is empty. Provide at least one font "
      "path in textFonts, emojiFonts, or symbolFonts.");
}

void appendLineOverflowDiagnostic(std::vector<Diagnostic> &diagnostics,
                                  const std::string &lineText,
                                  std::size_t lineIndex, int lineWidth,
                                  int wrappingWidth) {
  if (wrappingWidth <= 0 || lineWidth <= wrappingWidth) {
    return;
  }
  Diagnostic diagnostic;
  diagnostic.severity = DiagnosticSeverity::Warning;
  diagnostic.code = DiagnosticCode::LineOverflow;
  diagnostic.lineIndex = lineIndex;
  diagnostic.message = "line width exceeds wrapping width";
  diagnostic.clusterText = lineText;
  diagnostics.push_back(std::move(diagnostic));
}

[[nodiscard]] FontRole pickRequestedRole(const TextCluster &cluster) {
  return shouldUseEmojiFont(cluster) ? FontRole::Emoji : FontRole::Text;
}

void appendUniqueFont(std::vector<std::string> &fonts,
                      const std::string &fontPath) {
  if (std::find(fonts.begin(), fonts.end(), fontPath) == fonts.end()) {
    fonts.push_back(fontPath);
  }
}

[[nodiscard]] LineSummary summarizeShape(const TextShapeResult &shape) {
  LineSummary summary;
  summary.clusterCount = shape.clusters.size();
  for (const ShapedCluster &cluster : shape.clusters) {
    if (!cluster.fontPath.empty()) {
      appendUniqueFont(summary.usedFonts, cluster.fontPath);
    }
    if (cluster.fallbackApplied) {
      ++summary.fallbackCount;
    }
    for (const ShapedGlyphInfo &glyph : cluster.glyphs) {
      ++summary.glyphCount;
      if (glyph.isColorGlyph) {
        ++summary.colorGlyphCount;
      }
    }
  }
  return summary;
}

[[nodiscard]] int computeClusterAdvance(const ShapedCluster &cluster) {
  int advance = 0;
  for (const ShapedGlyphInfo &glyph : cluster.glyphs) {
    advance += glyph.xAdvance;
  }
  return advance;
}

[[nodiscard]] std::string
joinClusterText(const std::vector<ShapedCluster> &clusters) {
  std::string text;
  for (const ShapedCluster &cluster : clusters) {
    text += cluster.text;
  }
  return text;
}

[[nodiscard]] std::vector<TextShapeResult>
wrapShapeResult(TextShapeResult lineShape, int wrappingWidth,
                const std::vector<std::size_t> &sourceClusterIndices) {
  std::vector<TextShapeResult> wrapped;
  if (wrappingWidth <= 0 || lineShape.clusters.empty()) {
    wrapped.push_back(std::move(lineShape));
    return wrapped;
  }

  const BidiParagraph paragraph(lineShape.text);
  std::size_t lineBegin = 0;
  std::size_t diagnosticIndex = 0;
  std::size_t traceIndex = 0;
  std::size_t sourceLineBegin = 0;
  int currentWidth = 0;
  const auto appendLine = [&](std::size_t endCluster) {
    TextShapeResult line;
    line.metrics = lineShape.metrics;
    line.metrics.lineWidth = currentWidth;
    const auto firstByte = lineBegin == 0
        ? 0U : lineShape.clusters[lineBegin].beginByteOffset;
    const auto endByte = endCluster == lineShape.clusters.size()
        ? lineShape.text.size() : lineShape.clusters[endCluster].beginByteOffset;
    line.text = lineShape.text.substr(firstByte, endByte - firstByte);
    line.sourceByteOffset = firstByte;
    line.clusters.reserve(endCluster - lineBegin);
    line.fallbackTrace.reserve(endCluster - lineBegin);
    for (std::size_t index = lineBegin; index < endCluster; ++index) {
      ShapedCluster &cluster = lineShape.clusters[index];
      for (ShapedGlyphInfo &glyph : cluster.glyphs) {
        glyph.clusterIndex -= lineBegin;
      }
      line.clusters.push_back(std::move(cluster));

      if (traceIndex < lineShape.fallbackTrace.size() &&
          lineShape.fallbackTrace[traceIndex].clusterIndex == index) {
        auto &trace = lineShape.fallbackTrace[traceIndex++];
        trace.clusterIndex -= lineBegin;
        line.fallbackTrace.push_back(std::move(trace));
      }
    }

    const std::size_t sourceLineEnd =
        endCluster < sourceClusterIndices.size()
            ? sourceClusterIndices[endCluster]
            : std::numeric_limits<std::size_t>::max();
    while (diagnosticIndex < lineShape.diagnostics.size() &&
           lineShape.diagnostics[diagnosticIndex].clusterIndex <
               sourceLineEnd) {
      Diagnostic &diagnostic = lineShape.diagnostics[diagnosticIndex++];
      diagnostic.clusterIndex -= sourceLineBegin;
      line.diagnostics.push_back(std::move(diagnostic));
    }
    sourceLineBegin = sourceLineEnd;

    paragraph.applyVisualOrder(line, firstByte);
    line.summary = summarizeShape(line);
    line.diagnosticsSummary =
        buildDiagnosticsSummary(line.diagnostics, line.summary);
    wrapped.push_back(std::move(line));
  };

  for (std::size_t clusterIndex = 0; clusterIndex < lineShape.clusters.size();
       ++clusterIndex) {
    const int clusterWidth =
        computeClusterAdvance(lineShape.clusters[clusterIndex]);
    if (clusterWidth > 0 && clusterIndex > lineBegin &&
        currentWidth + clusterWidth > wrappingWidth) {
      appendLine(clusterIndex);
      lineBegin = clusterIndex;
      currentWidth = 0;
    }
    currentWidth += clusterWidth;
  }
  appendLine(lineShape.clusters.size());
  return wrapped;
}

[[nodiscard]] std::vector<FallbackTraceEntry>
makeFallbackTrace(const std::vector<ResolvedShapedCluster> &clusters,
                  std::string_view text) {
  std::vector<FallbackTraceEntry> trace;
  trace.reserve(clusters.size());
  for (std::size_t clusterIndex = 0; clusterIndex < clusters.size();
       ++clusterIndex) {
    const ResolvedShapedCluster &cluster = clusters[clusterIndex];
    if (cluster.font == nullptr) continue;
    FallbackTraceEntry entry;
    entry.lineIndex = 0;
    entry.clusterIndex = clusterIndex;
    entry.requestedRole = cluster.requestedRole;
    entry.fallbackApplied = cluster.fallbackApplied;
    entry.resolved = true;
    entry.isColorGlyph = cluster.isColorGlyph;
    entry.clusterText = cluster.cluster.sourceText(text);
    entry.codePoints = cluster.cluster.m_codePoints;
    entry.selectedFontPath = cluster.font->m_path;
    entry.attemptedFonts = cluster.attemptedFonts;
    trace.push_back(std::move(entry));
  }
  return trace;
}

[[nodiscard]] LineSummary summarizeRaster(const TextRasterResult &raster) {
  LineSummary summary;
  summary.clusterCount = raster.glyphs.size();
  summary.glyphCount = raster.glyphs.size();
  for (const RasterizedGlyph &glyph : raster.glyphs) {
    appendUniqueFont(summary.usedFonts, glyph.glyph.fontPath);
    if (glyph.isColorGlyph) {
      ++summary.colorGlyphCount;
    }
    if (glyph.fallbackApplied) {
      ++summary.fallbackCount;
    }
  }
  return summary;
}

[[nodiscard]] LineSummary summarizeLayout(const TextLineLayout &layout) {
  LineSummary summary;
  summary.clusterCount = layout.glyphs.size();
  summary.glyphCount = layout.glyphs.size();
  for (const PositionedGlyph &glyph : layout.glyphs) {
    appendUniqueFont(summary.usedFonts, glyph.glyph.fontPath);
    if (glyph.isColorGlyph) {
      ++summary.colorGlyphCount;
    }
    if (glyph.fallbackApplied) {
      ++summary.fallbackCount;
    }
  }
  return summary;
}

void mergeLineSummary(LineSummary &dst, const LineSummary &src) {
  dst.clusterCount += src.clusterCount;
  dst.glyphCount += src.glyphCount;
  dst.colorGlyphCount += src.colorGlyphCount;
  dst.fallbackCount += src.fallbackCount;
  dst.atlasPageCount += src.atlasPageCount;
  for (const std::string &font : src.usedFonts) {
    appendUniqueFont(dst.usedFonts, font);
  }
}

[[nodiscard]] std::vector<std::string_view> splitLines(std::string_view text) {
  std::vector<std::string_view> lines;
  std::size_t start = 0;
  while (start <= text.size()) {
    const std::size_t end = text.find('\n', start);
    if (end == std::string_view::npos) {
      lines.emplace_back(text.substr(start));
      break;
    }
    lines.emplace_back(text.substr(start, end - start));
    start = end + 1;
  }
  if (lines.empty()) {
    lines.emplace_back();
  }
  return lines;
}

void assignLineIndex(std::vector<Diagnostic> &diagnostics,
                     std::size_t lineIndex) {
  for (Diagnostic &diagnostic : diagnostics) {
    diagnostic.lineIndex = lineIndex;
  }
}

[[nodiscard]] std::vector<TextCaretBoundary>
buildCaretBoundaries(const TextLineLayout &line) {
  std::vector<TextCaretBoundary> boundaries;
  boundaries.reserve(line.clusters.size() + 1U);
  if (line.clusters.empty()) {
    boundaries.push_back({0U, 0.0F, 0U, true});
    return boundaries;
  }

  const auto append = [&](TextCaretBoundary boundary) {
    if (boundaries.empty() || boundaries.back().x != boundary.x ||
        boundaries.back().byteOffset != boundary.byteOffset) {
      boundaries.push_back(boundary);
    }
  };
  for (std::size_t clusterIndex = 0; clusterIndex < line.clusters.size();
       ++clusterIndex) {
    const TextClusterLayout &cluster = line.clusters[clusterIndex];
    const auto owner = static_cast<std::uint32_t>(clusterIndex);
    const bool rtl = cluster.rightToLeft;
    append({rtl ? cluster.endByteOffset : cluster.beginByteOffset,
            cluster.xMin, owner, !rtl});
    // A shaping cluster may contain several editing graphemes, for
    // example an ffi ligature. Preserve each logical deletion boundary.
    const auto clusterTextView = std::string_view(line.text).substr(
        cluster.beginByteOffset - line.sourceByteOffset,
        cluster.endByteOffset - cluster.beginByteOffset);
    const auto oldSize = boundaries.size();
    if (clusterTextView.size() > 1) {
      utf8proc_int32_t previous = 0;
      utf8proc_int32_t state = 0;
      for (std::size_t at = 0; at < clusterTextView.size();) {
        utf8proc_int32_t scalar;
        const auto count = utf8proc_iterate(
            reinterpret_cast<const utf8proc_uint8_t *>(clusterTextView.data() + at),
            static_cast<utf8proc_ssize_t>(clusterTextView.size() - at), &scalar);
        if (count <= 0) break;
        if (at != 0 && utf8proc_grapheme_break_stateful(previous, scalar, &state)) {
          boundaries.push_back({cluster.beginByteOffset + at, 0.0F,
                                static_cast<std::uint32_t>(clusterIndex), false});
        }
        previous = scalar;
        at += static_cast<std::size_t>(count);
      }
    }
    const auto interiorCount = boundaries.size() - oldSize;
    for (std::size_t i = 0; i < interiorCount; ++i) {
      const float fraction = static_cast<float>(i + 1) /
                             static_cast<float>(interiorCount + 1);
      boundaries[oldSize + i].x =
          std::lerp(cluster.xMin, cluster.xMax, rtl ? 1.0F - fraction : fraction);
    }
    if (rtl) std::reverse(boundaries.begin() + oldSize, boundaries.end());
    append({rtl ? cluster.beginByteOffset : cluster.endByteOffset,
            cluster.xMax, owner, rtl});
  }
  return boundaries;
}

[[nodiscard]] TextLayoutContext
makeTextLayoutContext(const TextRequest &request) {
  TextLayoutContext layoutContext;
  layoutContext.fontChainId = request.fontChainId;
  layoutContext.paletteIndex = request.paletteIndex;
  layoutContext.pixelSize = request.pixelSize;
  layoutContext.verifyMetrics = request.verifyMetrics;
  layoutContext.paragraphOptions = request.layoutOptions;
  layoutContext.foregroundColor = request.foregroundColor;
  return layoutContext;
}

[[nodiscard]] AtlasBuildResult
buildAtlasLayout(const TextLineLayout &layout,
                 const AtlasBuildContext &context) {
  if (context.pageWidth <= 0 || context.pageHeight <= 0) {
    throw std::invalid_argument("invalid atlas page size");
  }
  if (context.padding < 0) {
    throw std::invalid_argument("invalid atlas padding");
  }

  AtlasBuildResult result;
  result.summary = layout.summary;
  auto makePage = [&]() {
    GlyphAtlasPage page;
    page.handle = GlyphAtlasPageHandle{
        static_cast<std::uint32_t>(result.pages.size() + 1U)};
    page.image.width = context.pageWidth;
    page.image.height = context.pageHeight;
    page.image.rgba.assign(static_cast<std::size_t>(context.pageWidth) *
                               static_cast<std::size_t>(context.pageHeight) *
                               4U,
                           0U);
    result.pages.push_back(std::move(page));
  };
  makePage();

  int currentPage = 0;
  int penX = context.padding;
  int penY = context.padding;
  int rowHeight = 0;

  for (std::size_t i = 0; i < layout.glyphs.size(); ++i) {
    const PositionedGlyph &glyph = layout.glyphs[i];
    const BitmapImage &image = glyph.glyph.image;
    if (image.width <= 0 || image.height <= 0) {
      continue;
    }
    if (!hasCompleteRgba(image)) {
      throw std::invalid_argument("glyph bitmap has insufficient RGBA data");
    }
    if (image.width + context.padding * 2 > context.pageWidth ||
        image.height + context.padding * 2 > context.pageHeight) {
      Diagnostic diagnostic;
      diagnostic.severity = DiagnosticSeverity::Error;
      diagnostic.code = DiagnosticCode::AtlasGlyphTooLarge;
      diagnostic.message = "glyph does not fit atlas page";
      diagnostic.clusterText = encodeUtf8(glyph.glyph.codePoints);
      diagnostic.codePoints = glyph.glyph.codePoints;
      diagnostic.fontPath = glyph.glyph.fontPath;
      result.diagnostics.push_back(std::move(diagnostic));
      continue;
    }
    if (penX + image.width + context.padding > context.pageWidth) {
      penX = context.padding;
      penY += rowHeight + context.padding;
      rowHeight = 0;
    }
    if (penY + image.height + context.padding > context.pageHeight) {
      makePage();
      ++currentPage;
      penX = context.padding;
      penY = context.padding;
      rowHeight = 0;
    }

    copyGlyphToAtlas(result.pages[currentPage].image, image, penX, penY,
                     glyph.materialKind);

    GlyphAtlasEntry entry;
    entry.handle = glyph.handle;
    entry.glyphId = glyph.glyphId;
    entry.lineIndex = glyph.lineIndex;
    entry.clusterIndex = glyph.clusterIndex;
    entry.glyphIndexInCluster = glyph.glyphIndexInCluster;
    entry.glyphIndex = i;
    entry.pageIndex = currentPage;
    entry.pageHandle = result.pages[currentPage].handle;
    entry.pixelRect = {penX, penY, penX + image.width, penY + image.height};
    entry.uvRect = toNormalizedUvRect(entry.pixelRect, context.pageWidth,
                                      context.pageHeight);
    entry.isColorGlyph = glyph.isColorGlyph;
    entry.materialKind = glyph.materialKind;
    entry.samplerKind = glyph.samplerKind;
    entry.blendHint = glyph.blendHint;
    result.entries.push_back(std::move(entry));

    penX += image.width + context.padding;
    rowHeight = std::max(rowHeight, image.height);
  }

  result.summary.atlasPageCount = result.pages.size();
  result.diagnosticsSummary =
      buildDiagnosticsSummary(result.diagnostics, result.summary);
  return result;
}

} // namespace

class DokuTextContext::Impl {
public:
  Impl() {
    FT_Library libraryRaw = nullptr;
    if (FT_Init_FreeType(&libraryRaw) != 0) {
      throw std::runtime_error("Failed to initialize FreeType");
    }
    m_library.reset(libraryRaw);
  }

  FontContext &getFont(const std::string &path, unsigned int pixelSize) {
    auto &sizes = fontSizes(path);
    auto it = sizes.find(pixelSize);
    if (it == sizes.end()) {
      RASTER_SCOPE(FaceInit);
      it = sizes
               .emplace(pixelSize,
                        makeFontContext(m_library.get(), path, pixelSize))
               .first;
    }
    return it->second;
  }

  void validateFontPaths(const FontFallbackChain &chain) {
    for (const auto *paths : fontPaths(chain)) {
      for (const std::string &path : *paths) {
        (void)fontSizes(path);
      }
    }
  }

  FontChainId registerFontFallbackChain(const FontFallbackChain &chain) {
    validateFontPaths(chain);
    const FontChainId id{m_nextFontChainId++};
    m_fontChains.emplace(id.value, chain);
    return id;
  }

  FontFallbackChain resolveFontFallbackChain(FontChainId fontChainId) const {
    if (fontChainId.value == 0) {
      return {};
    }
    const auto it = m_fontChains.find(fontChainId.value);
    if (it == m_fontChains.end()) {
      throw std::invalid_argument("Unknown FontChainId specified");
    }
    return it->second;
  }

private:
  using FontSizes = std::unordered_map<unsigned int, FontContext>;

  FontSizes &fontSizes(const std::string &path) {
    auto it = m_fontCache.find(path);
    if (it == m_fontCache.end()) {
      it = m_fontCache.try_emplace(resolveExistingPath({path})).first;
    }
    return it->second;
  }

  FreeTypeLibraryHandle m_library;
  std::unordered_map<std::string, FontSizes> m_fontCache;
  std::unordered_map<std::uint32_t, FontFallbackChain> m_fontChains;
  std::uint32_t m_nextFontChainId = 1;
};

class DokuText::Impl {
public:
  explicit Impl(DokuTextContext::Impl &context) : m_context(context) {}

  TextShapeResult
  shapeLine(const TextLayoutContext &layoutContext, std::string_view text,
            std::vector<std::size_t> *sourceClusterIndices = nullptr) const {
    RASTER_SCOPE(ShapeLine);
    if (text.empty()) {
      throw std::invalid_argument("text is empty");
    }
    TextShapeResult result;
    result.text = std::string(text);
    const BidiParagraph bidi(text);
    std::vector<ResolvedShapedCluster> shapedClusters =
        shapeClusters(layoutContext, text, bidi, result.diagnostics, result.metrics);
    result.fallbackTrace = makeFallbackTrace(shapedClusters, text);
    result.clusters.reserve(shapedClusters.size());
    for (std::size_t clusterIndex = 0; clusterIndex < shapedClusters.size();
         ++clusterIndex) {
      ResolvedShapedCluster &cluster = shapedClusters[clusterIndex];
      if (sourceClusterIndices != nullptr) {
        sourceClusterIndices->push_back(cluster.sourceClusterIndex);
      }
      ShapedCluster shapedCluster;
      shapedCluster.text = cluster.cluster.sourceText(text);
      shapedCluster.beginByteOffset = cluster.cluster.m_beginByteOffset;
      shapedCluster.endByteOffset = cluster.cluster.m_endByteOffset;
      shapedCluster.codePoints = std::move(cluster.cluster.m_codePoints);
      if (cluster.font != nullptr) {
        shapedCluster.fontPath = cluster.font->m_path;
      }
      shapedCluster.requestedRole = cluster.requestedRole;
      shapedCluster.fallbackApplied = cluster.fallbackApplied;
      shapedCluster.glyphs.reserve(cluster.shapedGlyphs.size());
      for (std::size_t glyphIndex = 0; glyphIndex < cluster.shapedGlyphs.size();
           ++glyphIndex) {
        const ShapedGlyph &glyph = cluster.shapedGlyphs[glyphIndex];
        shapedCluster.glyphs.push_back(
            {makeGlyphHandle(cluster.font->m_path, glyph.m_glyphId,
                             layoutContext, cluster.isColorGlyph),
             glyph.m_glyphId, clusterIndex, glyphIndex, glyph.m_xAdvance,
             glyph.m_yAdvance, glyph.m_xOffset, glyph.m_yOffset,
             cluster.isColorGlyph});
      }
      result.clusters.push_back(std::move(shapedCluster));
    }
    bidi.applyVisualOrder(result, 0);
    RASTER_RECORD(Clusters, calls, result.clusters.size());
    result.summary = summarizeShape(result);
    result.diagnosticsSummary =
        buildDiagnosticsSummary(result.diagnostics, result.summary);
    return result;
  }

  MultiLineShapeResult shapeText(const TextLayoutContext &layoutContext,
                                 std::string_view text) const {
    RASTER_SCOPE(ShapeText);
    MultiLineShapeResult result;
    const std::vector<std::string_view> inputLines = splitLines(text);
    result.lineSummaries.reserve(inputLines.size());

    for (std::string_view inputLine : inputLines) {
      const int wrappingWidth = layoutContext.paragraphOptions.wrappingWidth;
      std::vector<std::size_t> sourceClusterIndices;
      TextShapeResult physicalLine =
          inputLine.empty()
              ? makeEmptyLineShape(layoutContext)
              : shapeLine(layoutContext, inputLine,
                          wrappingWidth > 0 ? &sourceClusterIndices : nullptr);
      auto wrappedLines = wrapShapeResult(std::move(physicalLine),
                                          wrappingWidth, sourceClusterIndices);
      for (TextShapeResult &wrappedLine : wrappedLines) {
        const std::size_t lineIndex = result.lines.size();
        std::string lineText =
            wrappingWidth > 0 && !wrappedLine.clusters.empty()
                ? wrappedLine.text
                : joinClusterText(wrappedLine.clusters);
        appendLineOverflowDiagnostic(
            result.diagnostics, lineText, lineIndex,
            wrappedLine.metrics.lineWidth,
            layoutContext.paragraphOptions.wrappingWidth);
        assignLineIndex(wrappedLine.diagnostics, lineIndex);
        result.lineTexts.push_back(std::move(lineText));
        result.lineSummaries.push_back(wrappedLine.summary);
        mergeLineSummary(result.summary, wrappedLine.summary);
        result.diagnostics.insert(result.diagnostics.end(),
                                  wrappedLine.diagnostics.begin(),
                                  wrappedLine.diagnostics.end());
        for (const FallbackTraceEntry &lineTrace : wrappedLine.fallbackTrace) {
          FallbackTraceEntry trace = lineTrace;
          trace.lineIndex = lineIndex;
          result.fallbackTrace.push_back(std::move(trace));
        }
        result.lines.push_back(std::move(wrappedLine));
      }
    }
    result.diagnosticsSummary =
        buildDiagnosticsSummary(result.diagnostics, result.summary);
    return result;
  }

  struct RasterSession {
    GlyphRenderCache glyphCache;
    CacheStats cacheStats;
  };

  [[nodiscard]] GlyphBitmap
  renderCluster(const TextLayoutContext &context, const ShapedCluster &cluster,
                RasterSession &session, std::size_t clusterIndex,
                std::vector<Diagnostic> &diagnostics) const {
    FontContext &font = m_context.getFont(cluster.fontPath, context.pixelSize);
    TextCluster textCluster;
    textCluster.m_codePoints = cluster.codePoints;
    std::vector<ShapedGlyph> shapedGlyphs;
    shapedGlyphs.reserve(cluster.glyphs.size());
    for (const ShapedGlyphInfo &glyph : cluster.glyphs) {
      shapedGlyphs.push_back({glyph.glyphId, glyph.xAdvance, glyph.yAdvance,
                              glyph.xOffset, glyph.yOffset});
    }

    ClusterRenderResult rendered;
    try {
      rendered = renderGlyphCluster(font, textCluster, shapedGlyphs,
                                    context.paletteIndex, session.glyphCache,
                                    session.cacheStats, ColrV1RenderOptions{},
                                    context.foregroundColor);
    } catch (const std::exception &exception) {
      diagnostics.push_back(
          {DiagnosticSeverity::Warning, DiagnosticCode::MissingGlyphCluster, 0,
           clusterIndex,
           std::string("glyph cluster could not be rasterized: ") +
               exception.what(),
           cluster.text, cluster.codePoints, cluster.fontPath});
      return {};
    }

    GlyphSurface &surface = rendered.m_surface;
    GlyphBitmap bitmap;
    bitmap.image.width = surface.m_image.width();
    bitmap.image.height = surface.m_image.height();
    bitmap.image.rgba = std::move(surface.m_image.rgba());
    bitmap.bearingX = surface.m_bearingX;
    bitmap.bearingY = surface.m_bearingY;
    bitmap.advance = surface.m_advance;
    return bitmap;
  }

  template <typename FetchImage>
  TextRasterResult rasterizeLine(const TextLayoutContext &context,
                                 const TextShapeResult &shape,
                                 FetchImage &fetchImage) const {
    RASTER_SCOPE(RasterLine);
    TextRasterResult result;
    result.text = shape.text;
    result.sourceByteOffset = shape.sourceByteOffset;
    result.diagnostics = shape.diagnostics;
    result.fallbackTrace = shape.fallbackTrace;
    result.glyphs.reserve(shape.clusters.size());
    result.clusters.reserve(shape.clusters.size());
    std::vector<const FontContext *> usedFonts;

    int penX = 0;
    for (std::size_t clusterIndex = 0; clusterIndex < shape.clusters.size();
         ++clusterIndex) {
      const auto logical = shape.visualClusterOrder.empty()
          ? clusterIndex : shape.visualClusterOrder[clusterIndex];
      const ShapedCluster &cluster = shape.clusters[logical];
      const int clusterAdvance = computeClusterAdvance(cluster);
      TextClusterLayout clusterLayout;
      clusterLayout.beginByteOffset = cluster.beginByteOffset;
      clusterLayout.endByteOffset = cluster.endByteOffset;
      clusterLayout.rightToLeft = cluster.rightToLeft;
      clusterLayout.xMin = static_cast<float>(penX);
      clusterLayout.xMax = static_cast<float>(penX + clusterAdvance);
      clusterLayout.glyphBegin =
          static_cast<std::uint32_t>(result.glyphs.size());

      RasterizedGlyph glyph;
      glyph.clusterIndex = clusterIndex;
      glyph.penX = penX;
      glyph.fallbackApplied = cluster.fallbackApplied;
      if (!cluster.glyphs.empty()) {
        glyph.glyphId = cluster.glyphs.front().glyphId;
        glyph.isColorGlyph = cluster.glyphs.front().isColorGlyph;
        glyph.handle = clusterGlyphHandle(cluster, context);
      }
      glyph.glyph.advance = clusterAdvance;
      if (!cluster.fontPath.empty() && fetchImage(cluster, glyph, result.diagnostics)) {
        if (context.verifyMetrics) {
          int yAdvance = 0;
          for (const ShapedGlyphInfo &shaped : cluster.glyphs) {
            yAdvance += shaped.yAdvance;
          }
          if (!verifyClusterMetrics(glyph.glyph.advance, clusterAdvance,
                                    yAdvance, cluster.codePoints)) {
            result.diagnostics.push_back(
                {DiagnosticSeverity::Warning,
                 DiagnosticCode::MetricsVerificationFailed, 0, 0,
                 "metrics verification failed", cluster.text,
                 cluster.codePoints, cluster.fontPath});
          }
        }
        glyph.glyph.advance = clusterAdvance;
        glyph.glyph.codePoints = cluster.codePoints;
        glyph.glyph.fontPath = cluster.fontPath;
        if (usedFonts.empty() || usedFonts.back()->m_path != cluster.fontPath) {
          usedFonts.push_back(
              &m_context.getFont(cluster.fontPath, context.pixelSize));
        }
        result.glyphs.push_back(std::move(glyph));
      }
      clusterLayout.glyphEnd = static_cast<std::uint32_t>(result.glyphs.size());
      result.clusters.push_back(clusterLayout);
      penX += clusterAdvance;
    }

    result.metrics = buildLineMetrics(
        result.glyphs, usedFonts, context.pixelSize,
        shape.metrics.lineWidth > 0 ? shape.metrics.lineWidth : penX);
    result.summary = summarizeRaster(result);
    result.diagnosticsSummary =
        buildDiagnosticsSummary(result.diagnostics, result.summary);
    return result;
  }

  auto makeRasterFetcher(const TextLayoutContext &context,
                         RasterSession &session) const {
    return [&](const ShapedCluster &cluster, RasterizedGlyph &glyph,
               std::vector<Diagnostic> &diagnostics) {
      glyph.glyph = renderCluster(context, cluster, session, glyph.clusterIndex,
                                  diagnostics);
      return !glyph.glyph.image.rgba.empty();
    };
  }

  TextRasterResult rasterizeLine(const TextLayoutContext &context,
                                 const TextShapeResult &shape) const {
    RasterSession session;
    auto fetchImage = makeRasterFetcher(context, session);
    return rasterizeLine(context, shape, fetchImage);
  }

  MultiLineRasterResult rasterizeText(const TextLayoutContext &layoutContext,
                                      const MultiLineShapeResult &shape) const {
    RasterSession session;
    auto fetchImage = makeRasterFetcher(layoutContext, session);
    return rasterizeText(layoutContext, shape, fetchImage, true);
  }

  template <typename FetchImage>
  MultiLineRasterResult rasterizeText(const TextLayoutContext &layoutContext,
                                      const MultiLineShapeResult &shape,
                                      FetchImage &fetchImage,
                                      bool flattenGlyphs) const {
    RASTER_SCOPE(RasterText);
    MultiLineRasterResult result;
    result.lineTexts = shape.lineTexts;
    result.lineSummaries = shape.lineSummaries;
    result.summary = shape.summary;
    result.fallbackTrace = shape.fallbackTrace;
    result.diagnostics = shape.diagnostics;
    result.lines.reserve(shape.lines.size());

    int currentOriginY = 0;
    bool hasBounds = false;
    for (std::size_t lineIndex = 0; lineIndex < shape.lines.size();
         ++lineIndex) {
      const TextShapeResult &lineShape = shape.lines[lineIndex];
      TextRasterResult lineRaster;
      if (lineShape.text.empty() && lineShape.clusters.empty()) {
        lineRaster = makeEmptyLineRaster(layoutContext);
      } else {
        lineRaster = rasterizeLine(layoutContext, lineShape, fetchImage);
      }
      assignLineIndex(lineRaster.diagnostics, lineIndex);
      result.lineOriginsY.push_back(currentOriginY);
      result.diagnostics.insert(result.diagnostics.end(),
                                lineRaster.diagnostics.begin(),
                                lineRaster.diagnostics.end());

      if (lineRaster.metrics.boundingBox.minX != 0 ||
          lineRaster.metrics.boundingBox.minY != 0 ||
          lineRaster.metrics.boundingBox.maxX != 0 ||
          lineRaster.metrics.boundingBox.maxY != 0) {
        Rect shifted = lineRaster.metrics.boundingBox;
        shifted.minY += currentOriginY;
        shifted.maxY += currentOriginY;
        if (!hasBounds) {
          result.boundingBox = shifted;
          hasBounds = true;
        } else {
          result.boundingBox.minX =
              std::min(result.boundingBox.minX, shifted.minX);
          result.boundingBox.minY =
              std::min(result.boundingBox.minY, shifted.minY);
          result.boundingBox.maxX =
              std::max(result.boundingBox.maxX, shifted.maxX);
          result.boundingBox.maxY =
              std::max(result.boundingBox.maxY, shifted.maxY);
        }
      }

      const int lineHeight =
          computeLineAdvance(layoutContext, lineRaster.metrics);
      result.lineAdvance = std::max(result.lineAdvance, lineHeight);

      if (flattenGlyphs) {
        RASTER_SCOPE(RasterFlatten);
        for (const RasterizedGlyph &lineGlyph : lineRaster.glyphs) {
          RASTER_RECORD(RasterFlatten, bytes,
                        lineGlyph.glyph.image.rgba.size());
          RasterizedGlyph glyph = lineGlyph;
          glyph.lineIndex = lineIndex;
          glyph.penY += currentOriginY;
          result.glyphs.push_back(std::move(glyph));
        }
      }

      currentOriginY += lineHeight;
      result.lines.push_back(std::move(lineRaster));
    }
    result.diagnosticsSummary =
        buildDiagnosticsSummary(result.diagnostics, result.summary);
    return result;
  }

  TextLineLayout layoutLine(const TextRasterResult &raster) const {
    RASTER_SCOPE(LayoutLine);
    TextLineLayout result;
    result.text = raster.text;
    result.sourceByteOffset = raster.sourceByteOffset;
    result.clusters = raster.clusters;
    result.metrics = raster.metrics;
    result.summary = raster.summary;
    result.fallbackTrace = raster.fallbackTrace;
    result.diagnostics = raster.diagnostics;
    result.glyphs.reserve(raster.glyphs.size());
    for (const RasterizedGlyph &rasterGlyph : raster.glyphs) {
      PositionedGlyph glyph;
      glyph.handle = rasterGlyph.handle;
      glyph.glyphId = rasterGlyph.glyphId;
      glyph.lineIndex = rasterGlyph.lineIndex;
      glyph.clusterIndex = rasterGlyph.clusterIndex;
      glyph.glyphIndexInCluster = rasterGlyph.glyphIndexInCluster;
      RASTER_RECORD(LayoutLine, bytes, rasterGlyph.glyph.image.rgba.size());
      glyph.glyph = rasterGlyph.glyph;
      glyph.originX = rasterGlyph.penX + glyph.glyph.bearingX;
      glyph.originY = raster.metrics.baseline - glyph.glyph.bearingY;
      glyph.isColorGlyph = rasterGlyph.isColorGlyph;
      glyph.fallbackApplied = rasterGlyph.fallbackApplied;
      glyph.atlasRect = {0, 0, glyph.glyph.image.width,
                         glyph.glyph.image.height};
      glyph.materialKind = pickMaterialKind(glyph.isColorGlyph);
      glyph.samplerKind = pickSamplerKind(glyph.isColorGlyph);
      glyph.blendHint = pickBlendHint(glyph.isColorGlyph);
      result.glyphs.push_back(std::move(glyph));
    }
    result.summary = summarizeLayout(result);
    result.hasRightToLeftClusters = std::any_of(
        result.clusters.begin(), result.clusters.end(),
        [](const TextClusterLayout &cluster) { return cluster.rightToLeft; });
    result.caretBoundaries = buildCaretBoundaries(result);
    result.diagnosticsSummary =
        buildDiagnosticsSummary(result.diagnostics, result.summary);
    return result;
  }

  TextLineLayout layoutLine(const TextLayoutContext &layoutContext,
                            std::string_view text) const {
    if (text.empty()) {
      return makeEmptyLineLayout(layoutContext);
    }
    const TextShapeResult shape = shapeLine(layoutContext, text);
    const TextRasterResult raster = rasterizeLine(layoutContext, shape);
    return layoutLine(raster);
  }

  MultiLineLayout layoutText(const TextLayoutContext &layoutContext,
                             std::string_view text) const {
    const MultiLineShapeResult shape = shapeText(layoutContext, text);
    RasterSession session;
    auto fetchImage = makeRasterFetcher(layoutContext, session);
    return layoutText(layoutContext, shape, fetchImage);
  }

  template <typename FetchImage>
  MultiLineLayout layoutText(const TextLayoutContext &layoutContext,
                             const MultiLineShapeResult &shape,
                             FetchImage &fetchImage) const {
    const MultiLineRasterResult raster =
        rasterizeText(layoutContext, shape, fetchImage, false);
    RASTER_SCOPE(LayoutText);
    MultiLineLayout result;
    result.lineTexts = raster.lineTexts;
    result.lineOriginsY = raster.lineOriginsY;
    result.lineSummaries = raster.lineSummaries;
    result.fallbackTrace = raster.fallbackTrace;
    result.summary = raster.summary;
    result.diagnostics = raster.diagnostics;
    result.boundingBox = raster.boundingBox;
    result.lineAdvance = raster.lineAdvance;
    result.lines.reserve(raster.lines.size());
    result.glyphs.reserve(shape.summary.clusterCount);

    for (std::size_t lineIndex = 0; lineIndex < raster.lines.size();
         ++lineIndex) {
      TextLineLayout lineLayout = layoutLine(raster.lines[lineIndex]);
      assignLineIndex(lineLayout.diagnostics, lineIndex);
      const int alignOffset =
          computeHorizontalAlignOffset(layoutContext, lineLayout.metrics);
      for (PositionedGlyph &lineGlyph : lineLayout.glyphs) {
        lineGlyph.originX += alignOffset;
        RASTER_RECORD(LayoutText, bytes, lineGlyph.glyph.image.rgba.size());
        PositionedGlyph glyph = lineGlyph;
        glyph.lineIndex = lineIndex;
        glyph.originY += result.lineOriginsY[lineIndex];
        result.glyphs.push_back(std::move(glyph));
      }
      result.lines.push_back(std::move(lineLayout));
    }
    result.diagnosticsSummary =
        buildDiagnosticsSummary(result.diagnostics, result.summary);
    return result;
  }

  TextDrawRun buildDrawRun(const TextLineLayout &layout,
                           const AtlasBuildResult &atlas) const {
    TextDrawRun result;
    result.metrics = layout.metrics;
    result.summary = layout.summary;
    result.diagnosticsSummary = layout.diagnosticsSummary;
    result.fallbackTrace = layout.fallbackTrace;
    result.diagnostics = layout.diagnostics;
    result.diagnostics.insert(result.diagnostics.end(),
                              atlas.diagnostics.begin(),
                              atlas.diagnostics.end());
    result.glyphs = layout.glyphs;

    std::unordered_map<std::uint64_t, const GlyphAtlasEntry *> atlasEntries;
    atlasEntries.reserve(atlas.entries.size());
    for (const GlyphAtlasEntry &entry : atlas.entries) {
      atlasEntries[entry.handle.value] = &entry;
    }

    for (PositionedGlyph &glyph : result.glyphs) {
      const auto it = atlasEntries.find(glyph.handle.value);
      if (it == atlasEntries.end()) {
        Diagnostic diagnostic;
        diagnostic.severity = DiagnosticSeverity::Warning;
        diagnostic.code = DiagnosticCode::AtlasEntryMissing;
        diagnostic.message = "atlas entry missing for glyph handle";
        diagnostic.clusterText = encodeUtf8(glyph.glyph.codePoints);
        diagnostic.codePoints = glyph.glyph.codePoints;
        diagnostic.fontPath = glyph.glyph.fontPath;
        result.diagnostics.push_back(std::move(diagnostic));
        continue;
      }
      const GlyphAtlasEntry &entry = *it->second;
      glyph.atlasPage = entry.pageIndex;
      glyph.atlasPageHandle = entry.pageHandle;
      glyph.atlasRect = entry.pixelRect;
      glyph.uvRect = entry.uvRect;
      glyph.materialKind = entry.materialKind;
      glyph.samplerKind = entry.samplerKind;
      glyph.blendHint = entry.blendHint;
    }
    result.summary.atlasPageCount = atlas.pages.size();
    result.diagnosticsSummary =
        buildDiagnosticsSummary(result.diagnostics, result.summary);
    return result;
  }

  MultiLineDrawRun buildDrawText(const TextLayoutContext &layoutContext,
                                 std::string_view text,
                                 const AtlasBuildContext &atlasContext) const {
    const MultiLineLayout layout = layoutText(layoutContext, text);
    MultiLineDrawRun result;
    result.lineTexts = layout.lineTexts;
    result.lineOriginsY = layout.lineOriginsY;
    result.boundingBox = layout.boundingBox;
    result.lineAdvance = layout.lineAdvance;
    result.lineSummaries = layout.lineSummaries;
    result.fallbackTrace = layout.fallbackTrace;
    result.summary = layout.summary;
    result.diagnosticsSummary = layout.diagnosticsSummary;
    result.diagnostics.clear();
    result.lines.reserve(layout.lines.size());
    result.glyphs.reserve(layout.glyphs.size());
    result.atlases.reserve(layout.lines.size());

    for (std::size_t lineIndex = 0; lineIndex < layout.lines.size();
         ++lineIndex) {
      const TextLineLayout &line = layout.lines[lineIndex];
      AtlasBuildResult atlas = buildAtlasLayout(line, atlasContext);
      TextDrawRun drawRun = buildDrawRun(line, atlas);
      assignLineIndex(atlas.diagnostics, lineIndex);
      assignLineIndex(drawRun.diagnostics, lineIndex);
      const int originY = lineIndex < result.lineOriginsY.size()
                              ? result.lineOriginsY[lineIndex]
                              : 0;
      for (PositionedGlyph &glyph : drawRun.glyphs) {
        glyph.lineIndex = lineIndex;
        glyph.originY += originY;
        result.glyphs.push_back(glyph);
      }
      for (GlyphAtlasEntry &entry : atlas.entries) {
        entry.lineIndex = lineIndex;
      }
      result.diagnostics.insert(result.diagnostics.end(),
                                drawRun.diagnostics.begin(),
                                drawRun.diagnostics.end());
      result.summary.atlasPageCount += atlas.pages.size();
      result.lines.push_back(std::move(drawRun));
      result.atlases.push_back(std::move(atlas));
    }
    result.diagnosticsSummary =
        buildDiagnosticsSummary(result.diagnostics, result.summary);
    return result;
  }

private:
  [[nodiscard]] FontFallbackChain
  resolveFallbackChain(const TextLayoutContext &layoutContext) const {
    if (layoutContext.fontChainId.value != 0) {
      return m_context.resolveFontFallbackChain(layoutContext.fontChainId);
    }
    m_context.validateFontPaths(layoutContext.fallbackChain);
    return layoutContext.fallbackChain;
  }

  [[nodiscard]] int computeLineAdvance(const TextLayoutContext &layoutContext,
                                       const LineMetrics &metrics) const {
    int lineHeight = 0;
    if (layoutContext.paragraphOptions.baselinePolicy ==
        BaselinePolicy::Tight) {
      lineHeight = std::max(metrics.boundingBox.maxY - metrics.boundingBox.minY,
                            static_cast<int>(layoutContext.pixelSize));
    } else {
      lineHeight = std::max(metrics.ascent + metrics.descent + metrics.lineGap,
                            static_cast<int>(layoutContext.pixelSize));
    }
    const float multiplier =
        std::max(layoutContext.paragraphOptions.lineSpacingMultiplier, 0.1F);
    return std::max(1, static_cast<int>(std::lround(
                           static_cast<double>(lineHeight) * multiplier)));
  }

  [[nodiscard]] int
  computeHorizontalAlignOffset(const TextLayoutContext &layoutContext,
                               const LineMetrics &metrics) const {
    const int wrappingWidth = layoutContext.paragraphOptions.wrappingWidth;
    if (wrappingWidth <= 0 || metrics.lineWidth >= wrappingWidth) {
      return 0;
    }
    const int slack = wrappingWidth - metrics.lineWidth;
    switch (layoutContext.paragraphOptions.horizontalAlign) {
      case HorizontalAlign::Left:
        return 0;
      case HorizontalAlign::Center:
        return slack / 2;
      case HorizontalAlign::Right:
        return slack;
    }
    return 0;
  }

  [[nodiscard]] TextShapeResult
  makeEmptyLineShape(const TextLayoutContext &layoutContext) const {
    TextShapeResult result;
    result.text.clear();
    const FontFallbackChain fallbackChain = resolveFallbackChain(layoutContext);
    const std::string fontPath = selectMetricsFontPath(fallbackChain);

    FontContext &font = m_context.getFont(fontPath, layoutContext.pixelSize);
    std::vector<const FontContext *> usedFonts = {&font};
    result.metrics =
        buildLineMetrics({}, usedFonts, layoutContext.pixelSize, 0);
    result.summary.usedFonts.push_back(font.m_path);
    result.diagnosticsSummary =
        buildDiagnosticsSummary(result.diagnostics, result.summary);
    return result;
  }

  [[nodiscard]] TextRasterResult
  makeEmptyLineRaster(const TextLayoutContext &layoutContext) const {
    TextRasterResult result;
    const TextShapeResult shape = makeEmptyLineShape(layoutContext);
    result.metrics = shape.metrics;
    result.summary = shape.summary;
    result.diagnosticsSummary = shape.diagnosticsSummary;
    return result;
  }

  [[nodiscard]] TextLineLayout
  makeEmptyLineLayout(const TextLayoutContext &layoutContext) const {
    return layoutLine(makeEmptyLineRaster(layoutContext));
  }

  [[nodiscard]] std::vector<ResolvedShapedCluster>
  shapeClusters(const TextLayoutContext &layoutContext, std::string_view text,
                const BidiParagraph &bidi,
                std::vector<Diagnostic> &diagnostics,
                LineMetrics &metrics) const {
    const FontFallbackChain fallbackChain = resolveFallbackChain(layoutContext);
    if (isFallbackChainEmpty(fallbackChain)) {
      throw std::invalid_argument(
          "DokuText: FontFallbackChain is empty. Provide at least one "
          "font path in textFonts, emojiFonts, or symbolFonts.");
    }

    std::vector<TextCluster> clusters = clusterText(decodeUtf8(text));
    if (clusters.empty()) {
      throw std::runtime_error("Failed to obtain cluster for rendering");
    }

    std::vector<ResolvedShapedCluster> resolvedClusters;
    resolvedClusters.reserve(clusters.size());
    std::vector<const FontContext *> usedFonts;
    int penX = 0;

    struct CandidateFont {
      const std::string &path;
      FontContext *font = nullptr;
    };
    const auto makeCandidates = [&](const auto &primary,
                                    const auto &secondary) {
      std::vector<CandidateFont> candidates;
      for (const auto *paths :
           {&primary, &fallbackChain.symbolFonts, &secondary}) {
        for (const std::string &path : *paths) {
          candidates.push_back({path});
        }
      }
      return candidates;
    };
    auto textCandidates =
        makeCandidates(fallbackChain.textFonts, fallbackChain.emojiFonts);
    auto emojiCandidates =
        makeCandidates(fallbackChain.emojiFonts, fallbackChain.textFonts);

    for (std::size_t clusterIndex = 0; clusterIndex < clusters.size();
         ++clusterIndex) {
      TextCluster &cluster = clusters[clusterIndex];
      const auto direction = (bidi.levelAt(cluster.m_beginByteOffset) & 1)
                                 ? HB_DIRECTION_RTL
                                 : HB_DIRECTION_LTR;
      const FontRole requestedRole = pickRequestedRole(cluster);
      auto &candidates =
          requestedRole == FontRole::Emoji ? emojiCandidates : textCandidates;

      FontContext *selectedFont = nullptr;
      std::vector<ShapedGlyph> shapedGlyphs;
      std::vector<std::string> attemptedFonts;
      std::size_t selectedIndex = 0;
      for (std::size_t i = 0; i < candidates.size(); ++i) {
        CandidateFont &candidate = candidates[i];
        if (candidate.font == nullptr) {
          candidate.font =
              &m_context.getFont(candidate.path, layoutContext.pixelSize);
        }
        attemptedFonts.push_back(candidate.path);
        if (direction == HB_DIRECTION_LTR && cluster.m_codePoints.size() == 1 &&
            cluster.m_codePoints[0] >= 0x20 &&
            cluster.m_codePoints[0] <= 0x7e) {
          hb_codepoint_t nominal = 0;
          if (hb_font_get_nominal_glyph(candidate.font->m_hbFont.get(),
                                        cluster.m_codePoints[0], &nominal)) {
            selectedFont = candidate.font;
            selectedIndex = i;
            break;
          }
          continue;
        }
        shapedGlyphs = shapeTextCluster(*candidate.font, cluster, direction);
        if (std::all_of(shapedGlyphs.begin(), shapedGlyphs.end(),
                        [](const ShapedGlyph &glyph) {
                          return glyph.m_glyphId != 0;
                        })) {
          selectedFont = candidate.font;
          selectedIndex = i;
          break;
        }
      }

      if (selectedFont == nullptr) {
        Diagnostic diagnostic;
        diagnostic.severity = DiagnosticSeverity::Error;
        diagnostic.code = DiagnosticCode::MissingGlyphCluster;
        diagnostic.clusterIndex = clusterIndex;
        diagnostic.message = "missing glyph cluster";
        diagnostic.clusterText = cluster.sourceText(text);
        diagnostic.codePoints = cluster.m_codePoints;
        diagnostic.fontPath =
            attemptedFonts.empty() ? std::string() : attemptedFonts.back();
        diagnostics.push_back(std::move(diagnostic));
        // Retain the original grapheme in layout even when it draws nothing.
        resolvedClusters.push_back({std::move(cluster), {}, nullptr,
                                    requestedRole, std::move(attemptedFonts),
                                    clusterIndex, false, false});
        continue;
      }

      if (selectedIndex > 0) {
        Diagnostic diagnostic;
        diagnostic.severity = DiagnosticSeverity::Info;
        diagnostic.code = DiagnosticCode::FontFallbackApplied;
        diagnostic.clusterIndex = clusterIndex;
        diagnostic.message = "font fallback applied";
        diagnostic.clusterText = cluster.sourceText(text);
        diagnostic.codePoints = cluster.m_codePoints;
        diagnostic.fontPath = selectedFont->m_path;
        diagnostics.push_back(std::move(diagnostic));
      }

      const bool isColor =
          clusterUsesColorRendering(*selectedFont, shapedGlyphs);
      resolvedClusters.push_back({std::move(cluster), std::move(shapedGlyphs),
                                  selectedFont, requestedRole,
                                  std::move(attemptedFonts), clusterIndex,
                                  selectedIndex > 0, isColor});
      if (usedFonts.empty() || usedFonts.back() != selectedFont) {
        usedFonts.push_back(selectedFont);
      }
    }

    resolvedClusters = shapeContextualRuns(std::move(resolvedClusters), text, bidi);
    for (const auto &cluster : resolvedClusters) {
      penX += computeShapedAdvance(cluster.shapedGlyphs);
    }
    metrics = buildLineMetrics({}, usedFonts, layoutContext.pixelSize, penX);
    return resolvedClusters;
  }

  DokuTextContext::Impl &m_context;
};

DokuTextContext::DokuTextContext() : m_impl(std::make_unique<Impl>()) {}

DokuTextContext::~DokuTextContext() = default;

DokuTextContext::DokuTextContext(DokuTextContext &&) noexcept = default;

DokuTextContext &
DokuTextContext::operator=(DokuTextContext &&) noexcept = default;

FontChainId
DokuTextContext::registerFontFallbackChain(const FontFallbackChain &chain) {
  return m_impl->registerFontFallbackChain(chain);
}

FontFallbackChain
DokuTextContext::resolveFontFallbackChain(FontChainId fontChainId) const {
  return m_impl->resolveFontFallbackChain(fontChainId);
}

namespace {

struct PendingGlyphImage {
  GlyphBitmap bitmap;
  GlyphImageMetrics metrics;
  bool fromPlan = false;
};

using PendingGlyphImages = std::unordered_map<std::uint64_t, PendingGlyphImage>;

enum class UpdatePagePixels { INCLUDE, OMIT };

} // namespace

class GlyphAtlasCache::Impl {
public:
  explicit Impl(const AtlasBuildContext &context) : m_context(context) {
    if (m_context.pageWidth <= 0 || m_context.pageHeight <= 0) {
      throw std::invalid_argument("invalid atlas page size");
    }
    if (m_context.padding < 0) {
      throw std::invalid_argument("invalid atlas padding");
    }
  }

  GlyphAtlasCacheUpdate ensureGlyphs(const std::vector<PositionedGlyph> &glyphs,
                                     const LineSummary &summary,
                                     PendingGlyphImages *images,
                                     UpdatePagePixels pagePixels) {
    RASTER_SCOPE(Ensure);
    GlyphAtlasCacheUpdate update;
    update.summary = summary;
    ensureGlyphsInternal(glyphs, update, images, pagePixels);
    update.summary.atlasPageCount = m_pages.size();
    update.diagnosticsSummary =
        buildDiagnosticsSummary(update.diagnostics, update.summary);
    return update;
  }

  GlyphAtlasCacheUpdate evict(const std::vector<GlyphHandle> &handles) {
    GlyphAtlasCacheUpdate update;
    std::unordered_set<std::uint64_t> evicted;
    for (GlyphHandle handle : handles) {
      if (m_entriesByHandle.contains(handle.value) &&
          evicted.insert(handle.value).second) {
        update.evictedHandles.push_back(handle);
      }
    }
    if (evicted.empty()) {
      update.summary.atlasPageCount = m_pages.size();
      update.summary.glyphCount = m_entriesByHandle.size();
      return update;
    }

    repack(update, evicted);
    for (GlyphHandle handle : update.evictedHandles) {
      m_glyphsByHandle.erase(handle.value);
    }
    ++m_glyphSetRevision;
    ++m_atlasTextureRevision;
    return update;
  }

  GlyphAtlasCacheUpdate compact() {
    GlyphAtlasCacheUpdate update;
    if (!m_pages.empty()) {
      repack(update, {});
      ++m_atlasTextureRevision;
    }
    return update;
  }

  [[nodiscard]] const GlyphImageMetrics *findImage(GlyphHandle handle) const {
    const auto it = m_glyphsByHandle.find(handle.value);
    return it == m_glyphsByHandle.end() ? nullptr : &it->second.metrics;
  }

  std::uint64_t m_glyphSetRevision = 0;
  std::uint64_t m_atlasTextureRevision = 0;

  [[nodiscard]] const AtlasBuildContext &atlasContext() const {
    return m_context;
  }

  [[nodiscard]] const std::vector<GlyphAtlasPage> &pages() const {
    return m_pages;
  }

  [[nodiscard]] std::vector<GlyphAtlasPage> takePages() {
    return std::move(m_pages);
  }

  [[nodiscard]] bool containsGlyph(GlyphHandle handle) const {
    return m_entriesByHandle.contains(handle.value);
  }

  [[nodiscard]] std::vector<GlyphAtlasEntry> entries() const {
    std::vector<GlyphAtlasEntry> result;
    result.reserve(m_entriesByHandle.size());
    for (const auto &[handle, entry] : m_entriesByHandle) {
      (void)handle;
      result.push_back(entry);
    }
    std::sort(result.begin(), result.end(),
              [](const GlyphAtlasEntry &lhs, const GlyphAtlasEntry &rhs) {
                if (lhs.pageIndex != rhs.pageIndex) {
                  return lhs.pageIndex < rhs.pageIndex;
                }
                if (lhs.lineIndex != rhs.lineIndex) {
                  return lhs.lineIndex < rhs.lineIndex;
                }
                if (lhs.clusterIndex != rhs.clusterIndex) {
                  return lhs.clusterIndex < rhs.clusterIndex;
                }
                return lhs.glyphIndexInCluster < rhs.glyphIndexInCluster;
              });
    return result;
  }

  [[nodiscard]] const GlyphAtlasEntry *findEntry(GlyphHandle handle) const {
    const auto it = m_entriesByHandle.find(handle.value);
    if (it == m_entriesByHandle.end()) {
      return nullptr;
    }
    return &it->second;
  }

  [[nodiscard]] TextAtlasPageInfo pageInfo(std::size_t pageIndex) const {
    if (pageIndex >= m_pages.size()) {
      throw std::out_of_range("pageIndex out of range");
    }
    TextAtlasPageInfo info;
    info.page = m_pages[pageIndex].handle;
    info.pageIndex = static_cast<std::uint32_t>(pageIndex);
    info.materialKind = m_pageMaterialKinds[pageIndex];
    info.pixelFormat = atlasPixelFormatForMaterial(info.materialKind);
    info.samplerKind = SamplerKind::LinearClamp;
    return info;
  }

  [[nodiscard]] TextAtlasPageInfo
  pageInfo(GlyphAtlasPageHandle pageHandle) const {
    for (std::size_t i = 0; i < m_pages.size(); ++i) {
      if (m_pages[i].handle.value == pageHandle.value) {
        return pageInfo(i);
      }
    }
    throw std::out_of_range("invalid GlyphAtlasPageHandle");
  }

  [[nodiscard]] MaterialKind materialKindForPage(std::size_t pageIndex) const {
    if (pageIndex >= m_pageMaterialKinds.size()) {
      throw std::out_of_range("pageIndex out of range");
    }
    return m_pageMaterialKinds[pageIndex];
  }

  [[nodiscard]] MaterialKind
  materialKindForPage(GlyphAtlasPageHandle pageHandle) const {
    return pageInfo(pageHandle).materialKind;
  }

  [[nodiscard]] AtlasPixelFormat
  pixelFormatForPage(std::size_t pageIndex) const {
    return atlasPixelFormatForMaterial(materialKindForPage(pageIndex));
  }

  [[nodiscard]] AtlasPixelFormat
  pixelFormatForPage(GlyphAtlasPageHandle pageHandle) const {
    return atlasPixelFormatForMaterial(materialKindForPage(pageHandle));
  }

  [[nodiscard]] SamplerKind
  samplerKindForPage(std::size_t /* pageIndex */) const {
    return SamplerKind::LinearClamp;
  }

  [[nodiscard]] SamplerKind
  samplerKindForPage(GlyphAtlasPageHandle /* pageHandle */) const {
    return SamplerKind::LinearClamp;
  }

private:
  struct CachedGlyph {
    PositionedGlyph glyph;
    GlyphImageMetrics metrics;
  };

  struct PackingState {
    int currentPage = -1;
    int penX = 0;
    int penY = 0;
    int rowHeight = 0;
  };

  void ensureGlyphsInternal(const std::vector<PositionedGlyph> &glyphs,
                            GlyphAtlasCacheUpdate &update,
                            PendingGlyphImages *images,
                            UpdatePagePixels pagePixels) {
    bool recordRevision = true;
    for (std::size_t glyphIndex = 0; glyphIndex < glyphs.size(); ++glyphIndex) {
      const PositionedGlyph &glyph = glyphs[glyphIndex];
      if (m_entriesByHandle.contains(glyph.handle.value)) {
        RASTER_RECORD(EnsureHit, calls, 1);
        continue;
      }
      RASTER_RECORD(EnsureMiss, calls, 1);
      PendingGlyphImage *pending = nullptr;
      if (images != nullptr) {
        const auto it = images->find(glyph.handle.value);
        if (it == images->end()) {
          continue;
        }
        pending = &it->second;
      }
      const BitmapImage &image =
          pending != nullptr ? pending->bitmap.image : glyph.glyph.image;
      if (!hasCompleteRgba(image)) {
        continue;
      }
      if (image.width + m_context.padding * 2 > m_context.pageWidth ||
          image.height + m_context.padding * 2 > m_context.pageHeight) {
        Diagnostic diagnostic;
        diagnostic.severity = DiagnosticSeverity::Error;
        diagnostic.code = DiagnosticCode::AtlasGlyphTooLarge;
        diagnostic.lineIndex = glyph.lineIndex;
        diagnostic.clusterIndex = glyph.clusterIndex;
        diagnostic.message = "glyph does not fit atlas page";
        diagnostic.clusterText = encodeUtf8(glyph.glyph.codePoints);
        diagnostic.codePoints = glyph.glyph.codePoints;
        diagnostic.fontPath = glyph.glyph.fontPath;
        update.diagnostics.push_back(std::move(diagnostic));
        continue;
      }

      if (recordRevision) {
        ++m_glyphSetRevision;
        ++m_atlasTextureRevision;
        recordRevision = false;
      }
      RASTER_RECORD(CacheImageCopy, bytes, glyph.glyph.image.rgba.size());
      CachedGlyph source;
      if (pending != nullptr) {
        source = {glyph, pending->metrics};
        source.glyph.glyph.image.rgba = std::move(pending->bitmap.image.rgba);
      } else {
        const bool usesColor =
            glyph.isColorGlyph || bitmapUsesColorRendering(image);
        source = {glyph, glyphImageMetrics(glyph.glyph, usesColor)};
      }
      auto it =
          m_glyphsByHandle.emplace(glyph.handle.value, std::move(source)).first;
      try {
        packGlyph(it->second.glyph, it->second.glyph.glyph.image, glyphIndex,
                  update, pagePixels);
      } catch (...) {
        m_glyphsByHandle.erase(it);
        throw;
      }
    }
  }

  void packGlyph(const PositionedGlyph &glyph, const BitmapImage &image,
                 std::size_t glyphIndex, GlyphAtlasCacheUpdate &update,
                 UpdatePagePixels pagePixels) {
    RASTER_SCOPE(Pack);
    PackingState &state = m_packingStates[glyph.materialKind];

    if (state.currentPage == -1) {
      addPage(update, glyph.materialKind, pagePixels);
    }
    if (state.penX + image.width + m_context.padding > m_context.pageWidth) {
      state.penX = m_context.padding;
      state.penY += state.rowHeight + m_context.padding;
      state.rowHeight = 0;
    }
    if (state.penY + image.height + m_context.padding > m_context.pageHeight) {
      addPage(update, glyph.materialKind, pagePixels);
    }

    GlyphAtlasPage &page = m_pages[state.currentPage];
    GlyphAtlasEntry entry;
    entry.handle = glyph.handle;
    entry.glyphId = glyph.glyphId;
    entry.lineIndex = glyph.lineIndex;
    entry.clusterIndex = glyph.clusterIndex;
    entry.glyphIndexInCluster = glyph.glyphIndexInCluster;
    entry.glyphIndex = glyphIndex;
    entry.pageIndex = state.currentPage;
    entry.pageHandle = page.handle;
    entry.pixelRect = {state.penX, state.penY, state.penX + image.width,
                       state.penY + image.height};
    entry.uvRect = toNormalizedUvRect(entry.pixelRect, m_context.pageWidth,
                                      m_context.pageHeight);
    entry.isColorGlyph = glyph.isColorGlyph;
    entry.materialKind = glyph.materialKind;
    entry.samplerKind = glyph.samplerKind;
    entry.blendHint = glyph.blendHint;
    update.updatedEntries.push_back(entry);
    update.dirtyRects.push_back({entry.pageHandle, entry.pixelRect});
    m_entriesByHandle.emplace(entry.handle.value, entry);
    copyGlyphToAtlas(page.image, image, state.penX, state.penY,
                     glyph.materialKind);
    state.penX += image.width + m_context.padding;
    state.rowHeight = std::max(state.rowHeight, image.height);
  }

  void addPage(GlyphAtlasCacheUpdate &update, MaterialKind materialKind,
               UpdatePagePixels pagePixels) {
    GlyphAtlasPage page;
    page.handle =
        GlyphAtlasPageHandle{static_cast<std::uint32_t>(m_pages.size() + 1U)};
    page.image.width = m_context.pageWidth;
    page.image.height = m_context.pageHeight;
    {
      RASTER_SCOPE(PageInit, m_context.pageWidth, m_context.pageHeight, 4);
      page.image.rgba.assign(
          static_cast<std::size_t>(m_context.pageWidth) *
              static_cast<std::size_t>(m_context.pageHeight) * 4U,
          0U);
    }
    if (pagePixels == UpdatePagePixels::INCLUDE) {
      RASTER_SCOPE(PageUpdateCopy, page.image.width, page.image.height, 4);
      update.newPages.push_back(page);
    } else {
      update.newPages.push_back(
          {page.handle, {page.image.width, page.image.height, {}}});
    }
    m_pageMaterialKinds.push_back(materialKind);
    try {
      m_pages.push_back(std::move(page));
    } catch (...) {
      m_pageMaterialKinds.pop_back();
      throw;
    }

    PackingState &state = m_packingStates.at(materialKind);
    state.currentPage = static_cast<int>(m_pages.size() - 1);
    state.penX = m_context.padding;
    state.penY = m_context.padding;
    state.rowHeight = 0;
  }

  void repack(GlyphAtlasCacheUpdate &update,
              const std::unordered_set<std::uint64_t> &evicted) {
    std::vector<const PositionedGlyph *> glyphs;
    glyphs.reserve(m_glyphsByHandle.size() - evicted.size());
    for (const auto &[handle, cached] : m_glyphsByHandle) {
      if (!evicted.contains(handle)) {
        glyphs.push_back(&cached.glyph);
      }
    }
    std::sort(glyphs.begin(), glyphs.end(),
              [](const PositionedGlyph *lhs, const PositionedGlyph *rhs) {
                if (lhs->lineIndex != rhs->lineIndex) {
                  return lhs->lineIndex < rhs->lineIndex;
                }
                if (lhs->clusterIndex != rhs->clusterIndex) {
                  return lhs->clusterIndex < rhs->clusterIndex;
                }
                return lhs->glyphIndexInCluster < rhs->glyphIndexInCluster;
              });

    Impl replacement(m_context);
    for (std::size_t index = 0; index < glyphs.size(); ++index) {
      const PositionedGlyph &glyph = *glyphs[index];
      replacement.packGlyph(glyph, glyph.glyph.image, index, update,
                            UpdatePagePixels::OMIT);
      appendUniqueFont(update.summary.usedFonts, glyph.glyph.fontPath);
      if (glyph.isColorGlyph) {
        ++update.summary.colorGlyphCount;
      }
      if (glyph.fallbackApplied) {
        ++update.summary.fallbackCount;
      }
    }
    update.summary.glyphCount = glyphs.size();
    update.summary.atlasPageCount = replacement.m_pages.size();
    update.newPages = replacement.m_pages;
    update.dirtyRects.clear();
    for (const GlyphAtlasPage &page : replacement.m_pages) {
      update.dirtyRects.push_back(
          {page.handle, {0, 0, page.image.width, page.image.height}});
    }
    update.updatedEntries = replacement.entries();
    update.diagnosticsSummary =
        buildDiagnosticsSummary(update.diagnostics, update.summary);
    m_pages.swap(replacement.m_pages);
    m_pageMaterialKinds.swap(replacement.m_pageMaterialKinds);
    m_entriesByHandle.swap(replacement.m_entriesByHandle);
    m_packingStates.swap(replacement.m_packingStates);
  }

  AtlasBuildContext m_context;
  std::vector<GlyphAtlasPage> m_pages;
  std::vector<MaterialKind> m_pageMaterialKinds;
  std::unordered_map<std::uint64_t, GlyphAtlasEntry> m_entriesByHandle;
  std::unordered_map<std::uint64_t, CachedGlyph> m_glyphsByHandle;
  std::unordered_map<MaterialKind, PackingState> m_packingStates;
};

GlyphAtlasCache::GlyphAtlasCache(const AtlasBuildContext &context)
    : m_impl(std::make_unique<Impl>(context)) {}

GlyphAtlasCache::~GlyphAtlasCache() = default;

GlyphAtlasCache::GlyphAtlasCache(GlyphAtlasCache &&) noexcept = default;

GlyphAtlasCache &GlyphAtlasCache::operator=(GlyphAtlasCache &&other) noexcept {
  if (this != &other) {
    if (m_impl && other.m_impl) {
      other.m_impl->m_glyphSetRevision = std::max(
          other.m_impl->m_glyphSetRevision, m_impl->m_glyphSetRevision + 1);
      other.m_impl->m_atlasTextureRevision =
          std::max(other.m_impl->m_atlasTextureRevision,
                   m_impl->m_atlasTextureRevision + 1);
    }
    m_impl = std::move(other.m_impl);
  }
  return *this;
}

GlyphAtlasCacheUpdate
GlyphAtlasCache::ensureGlyphs(const TextLineLayout &layout) {
  return m_impl->ensureGlyphs(layout.glyphs, layout.summary, nullptr,
                              UpdatePagePixels::INCLUDE);
}

GlyphAtlasCacheUpdate
GlyphAtlasCache::ensureGlyphs(const MultiLineLayout &layout) {
  return m_impl->ensureGlyphs(layout.glyphs, layout.summary, nullptr,
                              UpdatePagePixels::INCLUDE);
}

GlyphAtlasCacheUpdate
GlyphAtlasCache::evict(const std::vector<GlyphHandle> &handles) {
  return m_impl->evict(handles);
}

GlyphAtlasCacheUpdate GlyphAtlasCache::compact() { return m_impl->compact(); }

const AtlasBuildContext &GlyphAtlasCache::atlasContext() const {
  return m_impl->atlasContext();
}

const std::vector<GlyphAtlasPage> &GlyphAtlasCache::pages() const {
  return m_impl->pages();
}

std::vector<GlyphAtlasEntry> GlyphAtlasCache::entries() const {
  return m_impl->entries();
}

bool GlyphAtlasCache::containsGlyph(GlyphHandle handle) const {
  return m_impl->containsGlyph(handle);
}

TextAtlasPageInfo GlyphAtlasCache::pageInfo(std::size_t pageIndex) const {
  return m_impl->pageInfo(pageIndex);
}

TextAtlasPageInfo
GlyphAtlasCache::pageInfo(GlyphAtlasPageHandle pageHandle) const {
  return m_impl->pageInfo(pageHandle);
}

MaterialKind GlyphAtlasCache::materialKindForPage(std::size_t pageIndex) const {
  return m_impl->materialKindForPage(pageIndex);
}

MaterialKind
GlyphAtlasCache::materialKindForPage(GlyphAtlasPageHandle pageHandle) const {
  return m_impl->materialKindForPage(pageHandle);
}

AtlasPixelFormat
GlyphAtlasCache::pixelFormatForPage(std::size_t pageIndex) const {
  return m_impl->pixelFormatForPage(pageIndex);
}

AtlasPixelFormat
GlyphAtlasCache::pixelFormatForPage(GlyphAtlasPageHandle pageHandle) const {
  return m_impl->pixelFormatForPage(pageHandle);
}

SamplerKind GlyphAtlasCache::samplerKindForPage(std::size_t pageIndex) const {
  return m_impl->samplerKindForPage(pageIndex);
}

SamplerKind
GlyphAtlasCache::samplerKindForPage(GlyphAtlasPageHandle pageHandle) const {
  return m_impl->samplerKindForPage(pageHandle);
}

DokuText::DokuText(DokuTextContext &context)
    : m_impl(std::make_unique<Impl>(*context.m_impl)) {}

DokuText::~DokuText() = default;

DokuText::DokuText(DokuText &&) noexcept = default;

DokuText &DokuText::operator=(DokuText &&) noexcept = default;

TextShapeResult DokuText::shapeLine(const TextLayoutContext &context,
                                    std::string_view text) const {
  return m_impl->shapeLine(context, text);
}

MultiLineShapeResult DokuText::shapeText(const TextLayoutContext &context,
                                         std::string_view text) const {
  return m_impl->shapeText(context, text);
}

TextRasterResult DokuText::rasterizeLine(const TextLayoutContext &context,
                                         const TextShapeResult &shape) const {
  return m_impl->rasterizeLine(context, shape);
}

MultiLineRasterResult
DokuText::rasterizeText(const TextLayoutContext &context,
                        const MultiLineShapeResult &shape) const {
  return m_impl->rasterizeText(context, shape);
}

TextLineLayout DokuText::layoutLine(const TextLayoutContext &context,
                                    std::string_view text) const {
  return m_impl->layoutLine(context, text);
}

TextLineLayout DokuText::layoutLine(const TextRequest &request) const {
  return m_impl->layoutLine(makeTextLayoutContext(request), request.text);
}

TextLineLayout DokuText::layoutLine(const TextRasterResult &raster) const {
  return m_impl->layoutLine(raster);
}

AtlasBuildResult DokuText::buildAtlas(const TextLineLayout &layout,
                                      const AtlasBuildContext &context) const {
  return buildAtlasLayout(layout, context);
}

TextDrawRun DokuText::buildDrawRun(const TextLineLayout &layout,
                                   const AtlasBuildResult &atlas) const {
  return m_impl->buildDrawRun(layout, atlas);
}

TextDrawRun DokuText::buildDrawRun(const TextLineLayout &layout,
                                   GlyphAtlasCache &atlasCache) const {
  GlyphAtlasCacheUpdate update = atlasCache.m_impl->ensureGlyphs(
      layout.glyphs, layout.summary, nullptr, UpdatePagePixels::OMIT);
  TextDrawRun result =
      buildDrawRun(layout, static_cast<const GlyphAtlasCache &>(atlasCache));
  result.diagnostics.insert(result.diagnostics.end(),
                            update.diagnostics.begin(),
                            update.diagnostics.end());
  result.diagnosticsSummary =
      buildDiagnosticsSummary(result.diagnostics, result.summary);
  return result;
}

namespace {

void applyAtlasEntry(PositionedGlyph &glyph, const GlyphAtlasEntry &entry) {
  glyph.atlasPage = entry.pageIndex;
  glyph.atlasPageHandle = entry.pageHandle;
  glyph.atlasRect = entry.pixelRect;
  glyph.uvRect = entry.uvRect;
  glyph.materialKind = entry.materialKind;
  glyph.samplerKind = entry.samplerKind;
  glyph.blendHint = entry.blendHint;
}

template <typename FindEntry>
TextDrawRun buildAtlasDrawRun(const TextLineLayout &layout, FindEntry findEntry,
                              std::size_t pageCount, const char *missingMessage,
                              int originY = 0) {
  RASTER_SCOPE(DrawLine);
  TextDrawRun result;
  result.metrics = layout.metrics;
  result.summary = layout.summary;
  result.summary.atlasPageCount = pageCount;
  result.fallbackTrace = layout.fallbackTrace;
  result.diagnostics = layout.diagnostics;
  result.glyphs = layout.glyphs;

  for (PositionedGlyph &glyph : result.glyphs) {
    RASTER_RECORD(DrawLine, bytes, glyph.glyph.image.rgba.size());
    glyph.originY += originY;
    const GlyphAtlasEntry *entry = findEntry(glyph.handle);
    if (entry != nullptr) {
      applyAtlasEntry(glyph, *entry);
      continue;
    }
    result.diagnostics.push_back(
        {DiagnosticSeverity::Warning, DiagnosticCode::AtlasEntryMissing,
         glyph.lineIndex, glyph.clusterIndex, missingMessage,
         encodeUtf8(glyph.glyph.codePoints), glyph.glyph.codePoints,
         glyph.glyph.fontPath});
  }

  result.diagnosticsSummary =
      buildDiagnosticsSummary(result.diagnostics, result.summary);
  return result;
}

template <typename FindEntry>
MultiLineDrawRun buildAtlasDrawText(const MultiLineLayout &layout,
                                    FindEntry findEntry, std::size_t pageCount,
                                    const char *missingMessage) {
  RASTER_SCOPE(DrawText);
  MultiLineDrawRun result;
  result.lineTexts = layout.lineTexts;
  result.lineOriginsY = layout.lineOriginsY;
  result.lineSummaries = layout.lineSummaries;
  result.fallbackTrace = layout.fallbackTrace;
  result.summary = layout.summary;
  result.summary.atlasPageCount = pageCount;
  result.boundingBox = layout.boundingBox;
  result.lineAdvance = layout.lineAdvance;
  result.lines.reserve(layout.lines.size());

  for (std::size_t lineIndex = 0; lineIndex < layout.lines.size();
       ++lineIndex) {
    const int originY = lineIndex < layout.lineOriginsY.size()
                            ? layout.lineOriginsY[lineIndex]
                            : 0;
    TextDrawRun drawRun = buildAtlasDrawRun(layout.lines[lineIndex], findEntry,
                                            pageCount, missingMessage, originY);
    for (PositionedGlyph &glyph : drawRun.glyphs) {
      glyph.lineIndex = lineIndex;
    }
    assignLineIndex(drawRun.diagnostics, lineIndex);
    result.diagnostics.insert(result.diagnostics.end(),
                              drawRun.diagnostics.begin(),
                              drawRun.diagnostics.end());
    result.lines.push_back(std::move(drawRun));
  }
  result.glyphs = layout.glyphs;
  for (PositionedGlyph &glyph : result.glyphs) {
    RASTER_RECORD(DrawText, bytes, glyph.glyph.image.rgba.size());
    if (const GlyphAtlasEntry *entry = findEntry(glyph.handle)) {
      applyAtlasEntry(glyph, *entry);
    }
  }
  result.diagnosticsSummary =
      buildDiagnosticsSummary(result.diagnostics, result.summary);
  return result;
}

constexpr char CACHE_GLYPH_MISSING[] = "atlas entry missing for glyph handle";
constexpr char BAKED_GLYPH_MISSING[] = "glyph is not present in baked atlas";

} // namespace

TextDrawRun DokuText::buildDrawRun(const TextLineLayout &layout,
                                   const GlyphAtlasCache &atlasCache) const {
  return buildAtlasDrawRun(
      layout,
      [&](GlyphHandle handle) { return atlasCache.m_impl->findEntry(handle); },
      atlasCache.pages().size(), CACHE_GLYPH_MISSING);
}

MultiLineLayout DokuText::layoutText(const TextLayoutContext &context,
                                     std::string_view text) const {
  return m_impl->layoutText(context, text);
}

MultiLineLayout DokuText::layoutText(const TextRequest &request) const {
  return m_impl->layoutText(makeTextLayoutContext(request), request.text);
}

MultiLineDrawRun
DokuText::buildDrawText(const TextLayoutContext &context, std::string_view text,
                        const AtlasBuildContext &atlasContext) const {
  return m_impl->buildDrawText(context, text, atlasContext);
}

MultiLineDrawRun DokuText::buildDrawText(const MultiLineLayout &layout,
                                         GlyphAtlasCache &atlasCache) const {
  GlyphAtlasCacheUpdate update = atlasCache.m_impl->ensureGlyphs(
      layout.glyphs, layout.summary, nullptr, UpdatePagePixels::OMIT);
  MultiLineDrawRun result =
      buildDrawText(layout, static_cast<const GlyphAtlasCache &>(atlasCache));
  result.diagnostics.insert(result.diagnostics.end(),
                            update.diagnostics.begin(),
                            update.diagnostics.end());
  result.diagnosticsSummary =
      buildDiagnosticsSummary(result.diagnostics, result.summary);
  return result;
}

MultiLineDrawRun
DokuText::buildDrawText(const MultiLineLayout &layout,
                        const GlyphAtlasCache &atlasCache) const {
  MultiLineDrawRun result = buildAtlasDrawText(
      layout,
      [&](GlyphHandle handle) { return atlasCache.m_impl->findEntry(handle); },
      atlasCache.pages().size(), CACHE_GLYPH_MISSING);

  RASTER_SCOPE(Snapshot);
  AtlasBuildResult atlasSnapshot;
  atlasSnapshot.pages = atlasCache.pages();
  RASTER_RECORD(Snapshot, bytes,
                atlasSnapshot.pages.empty()
                    ? 0
                    : atlasSnapshot.pages.size() *
                          atlasSnapshot.pages.front().image.rgba.size());
  atlasSnapshot.entries = atlasCache.entries();
  atlasSnapshot.summary.atlasPageCount = atlasSnapshot.pages.size();
  result.atlases.push_back(std::move(atlasSnapshot));
  return result;
}

TextDrawRun DokuText::prepareLine(const TextRequest &request,
                                  GlyphAtlasCache &atlasCache) const {
  const TextLineLayout layout = layoutLine(request);
  return buildDrawRun(layout, atlasCache);
}

MultiLineDrawRun DokuText::prepareText(const TextRequest &request,
                                       GlyphAtlasCache &atlasCache) const {
  const MultiLineLayout layout = layoutText(request);
  return buildDrawText(layout, atlasCache);
}

namespace {

template <typename T>
void appendUniqueValue(std::vector<T> &values, T value) {
  if (std::find(values.begin(), values.end(), value) == values.end()) {
    values.push_back(value);
  }
}

[[nodiscard]] bool isVisibleGlyph(const PositionedGlyph &glyph) {
  return glyph.atlasPage >= 0 && glyph.atlasRect.maxX > glyph.atlasRect.minX &&
         glyph.atlasRect.maxY > glyph.atlasRect.minY;
}

[[nodiscard]] Rect unionRect(const Rect &lhs, const Rect &rhs) {
  if (lhs.maxX <= lhs.minX || lhs.maxY <= lhs.minY) {
    return rhs;
  }
  if (rhs.maxX <= rhs.minX || rhs.maxY <= rhs.minY) {
    return lhs;
  }
  return {std::min(lhs.minX, rhs.minX), std::min(lhs.minY, rhs.minY),
          std::max(lhs.maxX, rhs.maxX), std::max(lhs.maxY, rhs.maxY)};
}

[[nodiscard]] Rect computeGlyphPixelRect(const PositionedGlyph &glyph) {
  const int width = glyph.glyph.image.width;
  const int height = glyph.glyph.image.height;
  return {glyph.originX, glyph.originY, glyph.originX + width,
          glyph.originY + height};
}

[[nodiscard]] std::uint32_t
pickRepresentativeCodePoint(const PositionedGlyph &glyph) {
  if (!glyph.glyph.codePoints.empty()) {
    return glyph.glyph.codePoints.front();
  }
  return 0U;
}

[[nodiscard]] bool diagnosticIndicatesMissingGlyph(DiagnosticCode code) {
  return code == DiagnosticCode::MissingGlyphCluster ||
         code == DiagnosticCode::AtlasEntryMissing;
}

[[nodiscard]] bool diagnosticIndicatesAtlasOverflow(DiagnosticCode code) {
  return code == DiagnosticCode::AtlasGlyphTooLarge;
}

void appendCompatibilityDiagnostics(TextCompatibilityReport &report) {
  if (report.requiresColorGlyph) {
    Diagnostic diagnostic;
    diagnostic.severity = DiagnosticSeverity::Info;
    diagnostic.code = DiagnosticCode::ColorGlyphRequired;
    diagnostic.message = "text run requires color glyph rendering";
    report.diagnostics.push_back(std::move(diagnostic));
  }
  if (report.requiresMultiplePages) {
    Diagnostic diagnostic;
    diagnostic.severity = DiagnosticSeverity::Info;
    diagnostic.code = DiagnosticCode::MultiPageRequired;
    diagnostic.message = "text run touches multiple atlas pages";
    report.diagnostics.push_back(std::move(diagnostic));
  }
}

[[nodiscard]] TextCompatibilityReport
analyzeCompatibilityFromGlyphs(const std::vector<PositionedGlyph> &glyphs,
                               const std::vector<FallbackTraceEntry> &trace,
                               const std::vector<Diagnostic> &diagnostics) {
  TextCompatibilityReport report;
  report.diagnostics = diagnostics;

  for (const PositionedGlyph &glyph : glyphs) {
    const bool usesColorBitmap =
        glyph.isColorGlyph || bitmapUsesColorRendering(glyph.glyph.image);
    if (!isVisibleGlyph(glyph)) {
      if (usesColorBitmap) {
        report.requiresColorGlyph = true;
        report.alphaOnlyCompatible = false;
      }
      continue;
    }
    appendUniqueValue(report.pagesUsed, glyph.atlasPage);
    appendUniqueValue(report.materialKindsUsed, glyph.materialKind);
    if (usesColorBitmap || glyph.materialKind != MaterialKind::AlphaMask ||
        glyph.blendHint != BlendHint::Coverage) {
      report.requiresColorGlyph = true;
      report.alphaOnlyCompatible = false;
    }
  }

  for (const FallbackTraceEntry &entry : trace) {
    if (entry.fallbackApplied && !entry.selectedFontPath.empty()) {
      appendUniqueFont(report.fallbackFonts, entry.selectedFontPath);
    }
  }

  for (const Diagnostic &diagnostic : diagnostics) {
    if (diagnosticIndicatesMissingGlyph(diagnostic.code)) {
      report.hasMissingGlyph = true;
    }
    if (diagnosticIndicatesAtlasOverflow(diagnostic.code)) {
      report.hasAtlasOverflow = true;
    }
  }

  std::sort(report.pagesUsed.begin(), report.pagesUsed.end());
  report.pagesUsed.erase(
      std::unique(report.pagesUsed.begin(), report.pagesUsed.end()),
      report.pagesUsed.end());
  report.requiresMultiplePages = report.pagesUsed.size() > 1U;
  report.singlePageCompatible = !report.requiresMultiplePages;
  appendCompatibilityDiagnostics(report);
  return report;
}

[[nodiscard]] TextCompatibilityReport
applyCompatibilityConstraints(TextCompatibilityReport report,
                              const CompatibilityConstraints &constraints) {
  if (constraints.maxPages > 0 &&
      static_cast<int>(report.pagesUsed.size()) > constraints.maxPages) {
    report.requiresMultiplePages = true;
    report.singlePageCompatible = false;
  }

  if (report.requiresColorGlyph && !constraints.allowColorGlyphs) {
    Diagnostic diagnostic;
    diagnostic.severity = DiagnosticSeverity::Error;
    diagnostic.code = DiagnosticCode::CompatibilityConstraintViolation;
    diagnostic.message =
        "compatibility constraints reject color glyph rendering";
    report.diagnostics.push_back(std::move(diagnostic));
  }

  if (report.requiresMultiplePages &&
      (!constraints.allowMultiplePages ||
       static_cast<int>(report.pagesUsed.size()) > constraints.maxPages)) {
    Diagnostic diagnostic;
    diagnostic.severity = DiagnosticSeverity::Error;
    diagnostic.code = DiagnosticCode::CompatibilityConstraintViolation;
    diagnostic.message =
        "compatibility constraints reject multi-page atlas usage";
    report.diagnostics.push_back(std::move(diagnostic));
  }

  return report;
}

[[nodiscard]] TextDrawSubmission
buildSubmissionFromGlyphs(const std::vector<PositionedGlyph> &glyphs,
                          const LineMetrics &metrics, int lineAdvance,
                          const std::vector<Diagnostic> &diagnostics,
                          const Rect &fallbackBoundingBox,
                          const TextCompatibilityReport &compatibility) {
  TextDrawSubmission submission;
  RASTER_SCOPE(Submission);
  submission.metrics = metrics;
  submission.lineAdvance = lineAdvance;
  submission.diagnostics = diagnostics;
  submission.compatibility = compatibility;
  submission.diagnostics.insert(submission.diagnostics.end(),
                                submission.compatibility.diagnostics.begin(),
                                submission.compatibility.diagnostics.end());

  Rect boundingBox = fallbackBoundingBox;
  submission.glyphs.reserve(glyphs.size());
  for (const PositionedGlyph &glyph : glyphs) {
    PositionedDrawGlyph drawGlyph;
    drawGlyph.handle = glyph.handle;
    drawGlyph.codePoint = pickRepresentativeCodePoint(glyph);
    drawGlyph.glyphId = glyph.glyphId;
    drawGlyph.lineIndex = glyph.lineIndex;
    drawGlyph.atlasPage = glyph.atlasPage;
    drawGlyph.atlasPageHandle = glyph.atlasPageHandle;
    drawGlyph.materialKind = glyph.materialKind;
    drawGlyph.samplerKind = glyph.samplerKind;
    drawGlyph.blendHint = glyph.blendHint;
    drawGlyph.pixelRect = computeGlyphPixelRect(glyph);
    drawGlyph.uvRect = glyph.uvRect;
    drawGlyph.advanceX = glyph.glyph.advance;
    drawGlyph.bearingX = glyph.glyph.bearingX;
    drawGlyph.bearingY = glyph.glyph.bearingY;
    drawGlyph.isColorGlyph = glyph.isColorGlyph;
    drawGlyph.visible =
        glyph.glyph.image.width > 0 && glyph.glyph.image.height > 0;
    if (drawGlyph.visible) {
      boundingBox = unionRect(boundingBox, drawGlyph.pixelRect);
    }
    submission.glyphs.push_back(std::move(drawGlyph));
  }

  submission.boundingBox = boundingBox;
  return submission;
}

void appendConstraintDiagnostic(std::vector<Diagnostic> &diagnostics,
                                DiagnosticCode code, std::string message) {
  Diagnostic diagnostic;
  diagnostic.severity = DiagnosticSeverity::Error;
  diagnostic.code = code;
  diagnostic.message = std::move(message);
  diagnostics.push_back(std::move(diagnostic));
}

[[nodiscard]] std::vector<AtlasPageUploadPlan>
buildUploadPlanFromCache(const GlyphAtlasCache &atlasCache,
                         const GlyphAtlasCacheUpdate &update,
                         bool includeUnchangedPages = true) {
  std::vector<AtlasPageUploadPlan> plans;
  std::unordered_map<std::uint32_t, std::size_t> planIndexByHandle;

  const std::vector<GlyphAtlasPage> &pages = atlasCache.pages();
  for (std::size_t pageIndex = 0;
       includeUnchangedPages && pageIndex < pages.size(); ++pageIndex) {
    AtlasPageUploadPlan plan;
    plan.pageHandle = pages[pageIndex].handle;
    plan.pageIndex = static_cast<int>(pageIndex);
    planIndexByHandle.emplace(plan.pageHandle.value, plans.size());
    plans.push_back(std::move(plan));
  }

  auto ensurePlan = [&](GlyphAtlasPageHandle handle) -> AtlasPageUploadPlan & {
    const auto it = planIndexByHandle.find(handle.value);
    if (it != planIndexByHandle.end()) {
      return plans[it->second];
    }
    AtlasPageUploadPlan plan;
    plan.pageHandle = handle;
    // Cache pages are allocated sequentially, with one-based handles.
    const std::size_t index = static_cast<std::size_t>(handle.value) - 1;
    if (index < pages.size() && pages[index].handle.value == handle.value) {
      plan.pageIndex = static_cast<int>(index);
    }
    planIndexByHandle.emplace(handle.value, plans.size());
    plans.push_back(std::move(plan));
    return plans.back();
  };

  for (const GlyphAtlasPage &page : update.newPages) {
    AtlasPageUploadPlan &plan = ensurePlan(page.handle);
    plan.isNewPage = true;
  }

  for (const GlyphAtlasDirtyRect &dirtyRect : update.dirtyRects) {
    AtlasPageUploadPlan &plan = ensurePlan(dirtyRect.pageHandle);
    plan.dirtyRects.push_back(dirtyRect.pixelRect);
  }

  std::sort(plans.begin(), plans.end(),
            [](const AtlasPageUploadPlan &lhs, const AtlasPageUploadPlan &rhs) {
              return lhs.pageIndex < rhs.pageIndex;
            });
  return plans;
}

} // namespace

TextCompatibilityReport analyzeTextCompatibility(const TextLineLayout &layout) {
  return analyzeCompatibilityFromGlyphs(layout.glyphs, layout.fallbackTrace,
                                        layout.diagnostics);
}

TextCompatibilityReport analyzeTextCompatibility(const TextDrawRun &run) {
  return analyzeCompatibilityFromGlyphs(run.glyphs, run.fallbackTrace,
                                        run.diagnostics);
}

TextCompatibilityReport
analyzeTextCompatibility(const MultiLineLayout &layout) {
  return analyzeCompatibilityFromGlyphs(layout.glyphs, layout.fallbackTrace,
                                        layout.diagnostics);
}

TextCompatibilityReport analyzeTextCompatibility(const MultiLineDrawRun &run) {
  return analyzeCompatibilityFromGlyphs(run.glyphs, run.fallbackTrace,
                                        run.diagnostics);
}

TextCompatibilityReport
analyzeTextCompatibility(const TextLineLayout &layout,
                         const CompatibilityConstraints &constraints) {
  return applyCompatibilityConstraints(analyzeTextCompatibility(layout),
                                       constraints);
}

TextCompatibilityReport
analyzeTextCompatibility(const TextDrawRun &run,
                         const CompatibilityConstraints &constraints) {
  return applyCompatibilityConstraints(analyzeTextCompatibility(run),
                                       constraints);
}

TextCompatibilityReport
analyzeTextCompatibility(const MultiLineLayout &layout,
                         const CompatibilityConstraints &constraints) {
  return applyCompatibilityConstraints(analyzeTextCompatibility(layout),
                                       constraints);
}

TextCompatibilityReport
analyzeTextCompatibility(const MultiLineDrawRun &run,
                         const CompatibilityConstraints &constraints) {
  return applyCompatibilityConstraints(analyzeTextCompatibility(run),
                                       constraints);
}

namespace {

TextDrawSubmission
buildSubmission(const TextDrawRun &run,
                const TextCompatibilityReport &compatibility) {
  return buildSubmissionFromGlyphs(run.glyphs, run.metrics,
                                   run.metrics.lineWidth, run.diagnostics,
                                   run.metrics.boundingBox, compatibility);
}

TextDrawSubmission
buildSubmission(const MultiLineDrawRun &run,
                const TextCompatibilityReport &compatibility) {
  LineMetrics metrics;
  if (!run.lines.empty()) {
    metrics = run.lines.front().metrics;
  }
  metrics.boundingBox = run.boundingBox;
  return buildSubmissionFromGlyphs(run.glyphs, metrics, run.lineAdvance,
                                   run.diagnostics, run.boundingBox,
                                   compatibility);
}

} // namespace

TextDrawSubmission buildTextDrawSubmission(const TextDrawRun &run) {
  return buildSubmission(run, analyzeTextCompatibility(run));
}

TextDrawSubmission buildTextDrawSubmission(const MultiLineDrawRun &run) {
  return buildSubmission(run, analyzeTextCompatibility(run));
}

std::vector<AtlasPageUploadPlan>
buildAtlasPageUploadPlan(const GlyphAtlasCache &atlasCache,
                         const GlyphAtlasCacheUpdate &update) {
  return buildUploadPlanFromCache(atlasCache, update);
}

BitmapImage normalizeAlphaMaskToWhite(const BitmapImage &image) {
  BitmapImage normalized = image;
  for (std::size_t offset = 0; offset + 3U < normalized.rgba.size();
       offset += 4U) {
    const std::uint8_t coverage = std::max(
        std::max(normalized.rgba[offset + 0U], normalized.rgba[offset + 1U]),
        std::max(normalized.rgba[offset + 2U], normalized.rgba[offset + 3U]));
    normalized.rgba[offset + 0U] = 255U;
    normalized.rgba[offset + 1U] = 255U;
    normalized.rgba[offset + 2U] = 255U;
    normalized.rgba[offset + 3U] = coverage;
  }
  return normalized;
}

bool isAlphaOnlyCompatible(const TextDrawRun &run) {
  return analyzeTextCompatibility(run).alphaOnlyCompatible;
}

bool isAlphaOnlyCompatible(const MultiLineDrawRun &run) {
  return analyzeTextCompatibility(run).alphaOnlyCompatible;
}

bool isSinglePageCompatible(const TextDrawRun &run, int requiredPage) {
  const TextCompatibilityReport report = analyzeTextCompatibility(run);
  if (!report.singlePageCompatible || report.pagesUsed.empty()) {
    return false;
  }
  return report.pagesUsed.front() == requiredPage;
}

bool isSinglePageCompatible(const MultiLineDrawRun &run, int requiredPage) {
  const TextCompatibilityReport report = analyzeTextCompatibility(run);
  if (!report.singlePageCompatible || report.pagesUsed.empty()) {
    return false;
  }
  return report.pagesUsed.front() == requiredPage;
}

namespace {

constexpr std::array<TextSeedRange, 1> ASCII_RANGES = {{{0x20U, 0x7EU}}};
constexpr std::array<TextSeedRange, 1> BASIC_LATIN_RANGES = {{{0x20U, 0xFFU}}};
constexpr std::array<TextSeedRange, 1> CJK_SYMBOLS_PUNCTUATION_RANGES = {
    {{0x3000U, 0x303FU}}};
constexpr std::array<TextSeedRange, 1> HIRAGANA_RANGES = {{{0x3040U, 0x309FU}}};
constexpr std::array<TextSeedRange, 1> KATAKANA_RANGES = {{{0x30A0U, 0x30FFU}}};
constexpr std::array<TextSeedRange, 1> KATAKANA_PHONETIC_EXTENSION_RANGES = {
    {{0x31F0U, 0x31FFU}}};
constexpr std::array<TextSeedRange, 1> HALFWIDTH_FULLWIDTH_RANGES = {
    {{0xFF00U, 0xFFEFU}}};
constexpr std::array<TextSeedRange, 1> CJK_UNIFIED_IDEOGRAPHS_RANGES = {
    {{0x4E00U, 0x9FFFU}}};
constexpr std::array<TextSeedRange, 2> CHINESE_RANGES = {
    {{0x3400U, 0x4DBFU}, {0x4E00U, 0x9FFFU}}};
constexpr std::array<TextSeedRange, 1> NERD_FONT_RANGES = {
    {{0xE000U, 0xF8FFU}}};
constexpr std::array<TextSeedRange, 2> EMOJI_SYMBOL_RANGES = {
    {{0x2600U, 0x26FFU}, {0x2700U, 0x27BFU}}};
constexpr std::array<TextSeedRange, 1> EMOJI_SUPPLEMENT_RANGES = {
    {{0x1F300U, 0x1FAFFU}}};
constexpr std::array<TextSeedRange, 6> JAPANESE_RANGES = {{{0x3000U, 0x303FU},
                                                           {0x3040U, 0x309FU},
                                                           {0x30A0U, 0x30FFU},
                                                           {0x31F0U, 0x31FFU},
                                                           {0x4E00U, 0x9FFFU},
                                                           {0xFF00U, 0xFFEFU}}};
constexpr std::array<TextSeedRange, 3> EMOJI_RANGES = {
    {{0x2600U, 0x26FFU}, {0x2700U, 0x27BFU}, {0x1F300U, 0x1FAFFU}}};

[[nodiscard]] constexpr std::size_t
countSeedPresetCodePoints(std::span<const TextSeedRange> ranges) {
  std::size_t count = 0;
  for (const TextSeedRange &range : ranges) {
    if (range.end < range.begin) {
      continue;
    }
    count += static_cast<std::size_t>(range.end - range.begin + 1U);
  }
  return count;
}

[[nodiscard]] TextSeedPresetInfo
makePresetInfo(TextSeedPreset preset, std::span<const TextSeedRange> ranges,
               std::size_t typicalGlyphCountAt64Px,
               std::size_t typicalAtlasPagesAt64Px,
               double typicalBakeMillisecondsAt64Px,
               std::string_view description, std::string_view costHint) {
  TextSeedPresetInfo info;
  info.preset = preset;
  info.ranges = ranges;
  info.estimatedCodePointCount = countSeedPresetCodePoints(ranges);
  info.typicalGlyphCountAt64Px = typicalGlyphCountAt64Px;
  info.typicalAtlasPagesAt64Px = typicalAtlasPagesAt64Px;
  info.typicalBakeMillisecondsAt64Px = typicalBakeMillisecondsAt64Px;
  info.description = description;
  info.costHint = costHint;
  return info;
}

void appendCodePointIfMissing(std::vector<std::uint32_t> &codePoints,
                              std::uint32_t codePoint) {
  if (std::find(codePoints.begin(), codePoints.end(), codePoint) ==
      codePoints.end()) {
    codePoints.push_back(codePoint);
  }
}

void appendCodePointRange(std::vector<std::uint32_t> &codePoints,
                          std::uint32_t begin, std::uint32_t end) {
  if (begin > end) {
    std::swap(begin, end);
  }
  for (std::uint32_t codePoint = begin; codePoint <= end; ++codePoint) {
    codePoints.push_back(codePoint);
    if (codePoint == std::numeric_limits<std::uint32_t>::max()) {
      break;
    }
  }
}

void appendSeedPreset(std::vector<std::uint32_t> &codePoints,
                      TextSeedPreset preset) {
  const TextSeedPresetInfo info = describeTextSeedPreset(preset);
  for (const TextSeedRange &range : info.ranges) {
    appendCodePointRange(codePoints, range.begin, range.end);
  }
  switch (preset) {
    case TextSeedPreset::Ascii:
    case TextSeedPreset::BasicLatin:
    case TextSeedPreset::CjkSymbolsPunctuation:
    case TextSeedPreset::Hiragana:
    case TextSeedPreset::Katakana:
    case TextSeedPreset::KatakanaPhoneticExtensions:
    case TextSeedPreset::HalfwidthFullwidthForms:
    case TextSeedPreset::CjkUnifiedIdeographs:
    case TextSeedPreset::Japanese:
    case TextSeedPreset::Chinese:
    case TextSeedPreset::NerdFont:
    case TextSeedPreset::EmojiSymbols:
    case TextSeedPreset::EmojiSupplement:
    case TextSeedPreset::Emoji:
      break;
  }

  switch (preset) {
    case TextSeedPreset::EmojiSymbols:
    case TextSeedPreset::EmojiSupplement:
    case TextSeedPreset::Emoji:
      appendCodePointIfMissing(codePoints, 0x200DU);
      appendCodePointIfMissing(codePoints, 0xFE0FU);
      break;
    case TextSeedPreset::Ascii:
    case TextSeedPreset::BasicLatin:
    case TextSeedPreset::CjkSymbolsPunctuation:
    case TextSeedPreset::Hiragana:
    case TextSeedPreset::Katakana:
    case TextSeedPreset::KatakanaPhoneticExtensions:
    case TextSeedPreset::HalfwidthFullwidthForms:
    case TextSeedPreset::CjkUnifiedIdeographs:
    case TextSeedPreset::Japanese:
    case TextSeedPreset::Chinese:
    case TextSeedPreset::NerdFont:
      break;
  }
}

[[nodiscard]] std::string
encodeSeedText(const std::vector<std::uint32_t> &codePoints,
               const std::vector<std::string> &texts) {
  std::string text;
  for (std::uint32_t codePoint : codePoints) {
    text += encodeUtf8(codePoint);
  }
  for (const std::string &seedText : texts) {
    text += seedText;
  }
  return text;
}

[[nodiscard]] TextRequest
makeAtlasBackedRequest(const TextAtlasOptions &options, std::string text,
                       const TextPrepareOptions &prepareOptions) {
  TextRequest request;
  request.text = std::move(text);
  request.fontChainId = options.fontChainId;
  request.paletteIndex = options.paletteIndex;
  request.foregroundColor = options.foregroundColor;
  request.pixelSize = options.pixelSize;
  request.verifyMetrics = prepareOptions.verifyMetrics;
  request.layoutOptions = prepareOptions.layoutOptions;
  return request;
}

[[nodiscard]] std::vector<Diagnostic>
collectPreparedDiagnostics(const std::vector<Diagnostic> &layoutDiagnostics,
                           const std::vector<Diagnostic> &drawDiagnostics,
                           const std::vector<Diagnostic> &atlasDiagnostics) {
  std::vector<Diagnostic> diagnostics = layoutDiagnostics;
  diagnostics.insert(diagnostics.end(), drawDiagnostics.begin(),
                     drawDiagnostics.end());
  diagnostics.insert(diagnostics.end(), atlasDiagnostics.begin(),
                     atlasDiagnostics.end());
  return diagnostics;
}

[[nodiscard]] std::vector<std::string>
collectMissingGlyphs(const std::vector<Diagnostic> &diagnostics) {
  std::vector<std::string> missingGlyphs;
  for (const Diagnostic &diagnostic : diagnostics) {
    if (diagnostic.code != DiagnosticCode::MissingGlyphCluster &&
        diagnostic.code != DiagnosticCode::AtlasEntryMissing) {
      continue;
    }
    if (!diagnostic.clusterText.empty()) {
      appendUniqueFont(missingGlyphs, diagnostic.clusterText);
      continue;
    }
    if (!diagnostic.codePoints.empty()) {
      appendUniqueFont(missingGlyphs, encodeUtf8(diagnostic.codePoints));
    }
  }
  return missingGlyphs;
}

[[nodiscard]] std::uint64_t
computeBakedAtlasRevision(const TextAtlasBakeRequest &request,
                          const std::vector<GlyphAtlasEntry> &entries,
                          const std::vector<GlyphAtlasPage> &pages) {
  std::uint64_t hash = 0;
  hash =
      fnv1aAppend(hash, static_cast<std::uint64_t>(request.fontChainId.value));
  hash = fnv1aAppend(hash, static_cast<std::uint64_t>(request.pixelSize));
  hash = fnv1aAppend(hash, static_cast<std::uint64_t>(request.paletteIndex));
  if (request.foregroundColor) {
    hash = fnv1aAppend(hash, foregroundKey(request.foregroundColor));
  }
  hash = fnv1aAppend(
      hash, static_cast<std::uint64_t>(request.atlasContext.pageWidth));
  hash = fnv1aAppend(
      hash, static_cast<std::uint64_t>(request.atlasContext.pageHeight));
  hash = fnv1aAppend(hash,
                     static_cast<std::uint64_t>(request.atlasContext.padding));
  hash = fnv1aAppend(
      hash, static_cast<std::uint64_t>(request.bakeBudget.maxSeedCodePoints));
  hash = fnv1aAppend(hash,
                     static_cast<std::uint64_t>(request.bakeBudget.maxGlyphs));
  hash = fnv1aAppend(hash, static_cast<std::uint64_t>(
                               std::max(request.bakeBudget.maxPages, 0)));
  hash =
      fnv1aAppend(hash, static_cast<std::uint64_t>(
                            request.bakeBudget.maxBakeMilliseconds * 1000.0));
  for (const GlyphAtlasEntry &entry : entries) {
    hash = fnv1aAppend(hash, entry.handle.value);
    hash =
        fnv1aAppend(hash, static_cast<std::uint64_t>(entry.pageHandle.value));
    hash = fnv1aAppend(hash, static_cast<std::uint64_t>(entry.pixelRect.minX));
    hash = fnv1aAppend(hash, static_cast<std::uint64_t>(entry.pixelRect.minY));
    hash = fnv1aAppend(hash, static_cast<std::uint64_t>(entry.pixelRect.maxX));
    hash = fnv1aAppend(hash, static_cast<std::uint64_t>(entry.pixelRect.maxY));
  }
  for (const GlyphAtlasPage &page : pages) {
    hash = fnv1aAppend(hash, static_cast<std::uint64_t>(page.handle.value));
    hash = fnv1aAppend(hash, static_cast<std::uint64_t>(page.image.width));
    hash = fnv1aAppend(hash, static_cast<std::uint64_t>(page.image.height));
  }
  return hash;
}

template <typename Settings>
bool sameRasterSettings(const TextRequest &request, const Settings &settings) {
  return request.fontChainId.value == settings.fontChainId.value &&
         request.pixelSize == settings.pixelSize &&
         request.paletteIndex == settings.paletteIndex &&
         request.foregroundColor == settings.foregroundColor;
}

template <typename AtlasSettings>
bool matchesAtlasSettings(const TextRequest &request,
                          const AtlasSettings &settings, DiagnosticCode code,
                          std::vector<Diagnostic> &diagnostics) {
  if (sameRasterSettings(request, settings)) {
    return true;
  }

  Diagnostic diagnostic;
  diagnostic.severity = DiagnosticSeverity::Error;
  diagnostic.code = code;
  diagnostic.message = "Request must match atlas fontChainId, pixelSize, "
                       "paletteIndex and foregroundColor";
  diagnostics.push_back(std::move(diagnostic));
  return false;
}

void appendBakeBudgetDiagnostic(std::vector<Diagnostic> &diagnostics,
                                const std::string &message) {
  Diagnostic diagnostic;
  diagnostic.severity = DiagnosticSeverity::Warning;
  diagnostic.code = DiagnosticCode::BakeBudgetExceeded;
  diagnostic.message = message;
  diagnostics.push_back(std::move(diagnostic));
}

[[nodiscard]] TextAtlasBakeStats buildBakeStats(
    const std::vector<std::uint32_t> &seedCodePoints,
    std::size_t processedSeedCodePointCount, std::size_t seedTextCount,
    const std::vector<GlyphAtlasEntry> &entries,
    const std::vector<GlyphAtlasPage> &pages,
    const std::vector<Diagnostic> &diagnostics, double elapsedMilliseconds) {
  TextAtlasBakeStats stats;
  stats.seedCodePointCount = seedCodePoints.size();
  stats.processedSeedCodePointCount = processedSeedCodePointCount;
  stats.seedTextCount = seedTextCount;
  stats.resolvedGlyphCount = entries.size();
  stats.pageCount = pages.size();
  stats.elapsedMilliseconds = elapsedMilliseconds;
  for (const GlyphAtlasEntry &entry : entries) {
    if (entry.materialKind == MaterialKind::ColorBitmap) {
      ++stats.colorBitmapGlyphCount;
      continue;
    }
    ++stats.alphaMaskGlyphCount;
  }
  stats.missingGlyphCount = collectMissingGlyphs(diagnostics).size();
  for (const Diagnostic &diagnostic : diagnostics) {
    if (diagnostic.code == DiagnosticCode::BakeBudgetExceeded) {
      stats.budgetExceeded = true;
      break;
    }
  }
  return stats;
}

} // namespace

TextSeedPresetInfo describeTextSeedPreset(TextSeedPreset preset) {
  switch (preset) {
    case TextSeedPreset::Ascii:
      return makePresetInfo(TextSeedPreset::Ascii, ASCII_RANGES, 95, 1, 2.0,
                            "Printable ASCII (U+0020-U+007E).", "VeryLight");
    case TextSeedPreset::BasicLatin:
      return makePresetInfo(TextSeedPreset::BasicLatin, BASIC_LATIN_RANGES, 224,
                            1, 4.0,
                            "Basic Latin supplement for Latin-1 style UI text "
                            "(U+0020-U+00FF).",
                            "Light");
    case TextSeedPreset::CjkSymbolsPunctuation:
      return makePresetInfo(TextSeedPreset::CjkSymbolsPunctuation,
                            CJK_SYMBOLS_PUNCTUATION_RANGES, 64, 1, 3.0,
                            "CJK symbols and punctuation (U+3000-U+303F).",
                            "VeryLight");
    case TextSeedPreset::Hiragana:
      return makePresetInfo(TextSeedPreset::Hiragana, HIRAGANA_RANGES, 96, 1,
                            5.0, "Hiragana block (U+3040-U+309F).", "Light");
    case TextSeedPreset::Katakana:
      return makePresetInfo(TextSeedPreset::Katakana, KATAKANA_RANGES, 96, 1,
                            5.0, "Katakana block (U+30A0-U+30FF).", "Light");
    case TextSeedPreset::KatakanaPhoneticExtensions:
      return makePresetInfo(TextSeedPreset::KatakanaPhoneticExtensions,
                            KATAKANA_PHONETIC_EXTENSION_RANGES, 16, 1, 2.0,
                            "Katakana Phonetic Extensions (U+31F0-U+31FF).",
                            "VeryLight");
    case TextSeedPreset::HalfwidthFullwidthForms:
      return makePresetInfo(TextSeedPreset::HalfwidthFullwidthForms,
                            HALFWIDTH_FULLWIDTH_RANGES, 240, 1, 6.0,
                            "Halfwidth and Fullwidth Forms (U+FF00-U+FFEF).",
                            "Light");
    case TextSeedPreset::CjkUnifiedIdeographs:
      return makePresetInfo(TextSeedPreset::CjkUnifiedIdeographs,
                            CJK_UNIFIED_IDEOGRAPHS_RANGES, 20992, 60, 800.0,
                            "CJK Unified Ideographs (U+4E00-U+9FFF).", "Heavy");
    case TextSeedPreset::Japanese:
      return makePresetInfo(
          TextSeedPreset::Japanese, JAPANESE_RANGES, 21504, 64, 900.0,
          "Japanese aggregate preset: CJK punctuation, Hiragana, Katakana, "
          "Katakana extensions, CJK ideographs, Halfwidth/Fullwidth forms.",
          "Heavy");
    case TextSeedPreset::Chinese:
      return makePresetInfo(
          TextSeedPreset::Chinese, CHINESE_RANGES, 27584, 84, 1200.0,
          "Chinese aggregate preset: CJK Extension A and Unified Ideographs.",
          "Heavy");
    case TextSeedPreset::NerdFont:
      return makePresetInfo(TextSeedPreset::NerdFont, NERD_FONT_RANGES, 6400, 9,
                            90.0,
                            "Private Use Area range often used by NerdFont "
                            "glyphs (U+E000-U+F8FF).",
                            "Medium");
    case TextSeedPreset::EmojiSymbols: {
      TextSeedPresetInfo info = makePresetInfo(
          TextSeedPreset::EmojiSymbols, EMOJI_SYMBOL_RANGES, 448, 4, 30.0,
          "Miscellaneous Symbols and Dingbats emoji bases. "
          "Also requires U+200D and U+FE0F during bake.",
          "Medium");
      info.estimatedCodePointCount += 2;
      return info;
    }
    case TextSeedPreset::EmojiSupplement: {
      TextSeedPresetInfo info =
          makePresetInfo(TextSeedPreset::EmojiSupplement,
                         EMOJI_SUPPLEMENT_RANGES, 2048, 18, 180.0,
                         "Supplemental emoji-heavy range (U+1F300-U+1FAFF). "
                         "Also requires U+200D and U+FE0F during bake.",
                         "Heavy");
      info.estimatedCodePointCount += 2;
      return info;
    }
    case TextSeedPreset::Emoji: {
      TextSeedPresetInfo info = makePresetInfo(
          TextSeedPreset::Emoji, EMOJI_RANGES, 2496, 22, 220.0,
          "Emoji aggregate preset: symbols + supplemental emoji ranges. "
          "Also injects U+200D and U+FE0F.",
          "Heavy");
      info.estimatedCodePointCount += 2;
      return info;
    }
  }
  return {};
}

std::vector<std::uint32_t>
makeTextSeedCodepoints(const TextSeedRequest &seedRequest) {
  std::vector<std::uint32_t> codePoints;
  for (TextSeedPreset preset : seedRequest.presets) {
    appendSeedPreset(codePoints, preset);
  }
  for (const TextSeedRange &range : seedRequest.customRanges) {
    appendCodePointRange(codePoints, range.begin, range.end);
  }
  for (const std::string &text : seedRequest.texts) {
    for (std::uint32_t codePoint : decodeUtf8(text)) {
      appendCodePointIfMissing(codePoints, codePoint);
    }
  }
  std::sort(codePoints.begin(), codePoints.end());
  codePoints.erase(std::unique(codePoints.begin(), codePoints.end()),
                   codePoints.end());
  return codePoints;
}

class TextAtlas::Impl {
public:
  explicit Impl(const TextAtlasOptions &options)
      : m_options(options), m_cache(options.atlasContext) {}

  TextAtlasOptions m_options;
  GlyphAtlasCache m_cache;
  GlyphAtlasCacheUpdate m_lastUpdate;
  std::vector<AtlasPageUploadPlan> m_lastUploadPlan;
};

TextAtlas::TextAtlas(const TextAtlasOptions &options)
    : m_impl(std::make_unique<Impl>(options)) {}

TextAtlas::~TextAtlas() = default;

TextAtlas::TextAtlas(TextAtlas &&) noexcept = default;

TextAtlas &TextAtlas::operator=(TextAtlas &&other) noexcept {
  if (this != &other) {
    if (m_impl && other.m_impl) {
      auto &incoming = *other.m_impl->m_cache.m_impl;
      incoming.m_glyphSetRevision =
          std::max(incoming.m_glyphSetRevision, glyphSetRevision() + 1);
      incoming.m_atlasTextureRevision =
          std::max(incoming.m_atlasTextureRevision, atlasTextureRevision() + 1);
    }
    m_impl = std::move(other.m_impl);
  }
  return *this;
}

const TextAtlasOptions &TextAtlas::options() const { return m_impl->m_options; }

const GlyphAtlasCache &TextAtlas::cache() const { return m_impl->m_cache; }

GlyphAtlasCache &TextAtlas::cache() { return m_impl->m_cache; }

const GlyphAtlasCacheUpdate &TextAtlas::lastUpdate() const {
  return m_impl->m_lastUpdate;
}

const std::vector<AtlasPageUploadPlan> &TextAtlas::lastUploadPlan() const {
  return m_impl->m_lastUploadPlan;
}

std::uint64_t TextAtlas::glyphSetRevision() const {
  return m_impl->m_cache.m_impl->m_glyphSetRevision;
}

std::uint64_t TextAtlas::atlasTextureRevision() const {
  return m_impl->m_cache.m_impl->m_atlasTextureRevision;
}

const std::vector<GlyphAtlasPage> &TextAtlas::pages() const {
  return m_impl->m_cache.pages();
}

std::vector<GlyphAtlasEntry> TextAtlas::entries() const {
  return m_impl->m_cache.entries();
}

bool TextAtlas::containsGlyph(GlyphHandle handle) const {
  return m_impl->m_cache.containsGlyph(handle);
}

TextAtlasPageInfo TextAtlas::pageInfo(std::size_t pageIndex) const {
  return m_impl->m_cache.pageInfo(pageIndex);
}

TextAtlasPageInfo TextAtlas::pageInfo(GlyphAtlasPageHandle pageHandle) const {
  return m_impl->m_cache.pageInfo(pageHandle);
}

MaterialKind TextAtlas::materialKindForPage(std::size_t pageIndex) const {
  return m_impl->m_cache.materialKindForPage(pageIndex);
}

MaterialKind
TextAtlas::materialKindForPage(GlyphAtlasPageHandle pageHandle) const {
  return m_impl->m_cache.materialKindForPage(pageHandle);
}

AtlasPixelFormat TextAtlas::pixelFormatForPage(std::size_t pageIndex) const {
  return m_impl->m_cache.pixelFormatForPage(pageIndex);
}

AtlasPixelFormat
TextAtlas::pixelFormatForPage(GlyphAtlasPageHandle pageHandle) const {
  return m_impl->m_cache.pixelFormatForPage(pageHandle);
}

SamplerKind TextAtlas::samplerKindForPage(std::size_t pageIndex) const {
  return m_impl->m_cache.samplerKindForPage(pageIndex);
}

SamplerKind
TextAtlas::samplerKindForPage(GlyphAtlasPageHandle pageHandle) const {
  return m_impl->m_cache.samplerKindForPage(pageHandle);
}

class BakedTextAtlas::Impl {
public:
  explicit Impl(const TextAtlasBakeRequest &request) : m_request(request) {}

  [[nodiscard]] const GlyphAtlasEntry *findEntry(GlyphHandle handle) const {
    const auto it = m_entryIndices.find(handle.value);
    return it == m_entryIndices.end() ? nullptr : &m_entries[it->second];
  }

  [[nodiscard]] const GlyphImageMetrics *findImage(GlyphHandle handle) const {
    const auto it = m_entryIndices.find(handle.value);
    return it == m_entryIndices.end() ? nullptr : &m_imageMetrics[it->second];
  }

  TextAtlasBakeRequest m_request;
  std::vector<GlyphAtlasPage> m_pages;
  std::vector<GlyphAtlasEntry> m_entries;
  std::vector<AtlasPageUploadPlan> m_uploadPlan;
  TextCompatibilityReport m_compatibility;
  TextAtlasBakeStats m_bakeStats;
  LineSummary m_summary;
  DiagnosticsSummary m_diagnosticsSummary;
  std::vector<Diagnostic> m_diagnostics;
  std::vector<AtlasPixelFormat> m_pagePixelFormats;
  std::vector<std::vector<MaterialKind>> m_pageMaterialKinds;
  std::unordered_map<std::uint64_t, std::size_t> m_entryIndices;
  std::vector<GlyphImageMetrics> m_imageMetrics;
  std::uint64_t m_revision = 0;
};

BakedTextAtlas::BakedTextAtlas(const TextAtlasBakeRequest &request)
    : m_impl(std::make_unique<Impl>(request)) {}

BakedTextAtlas::~BakedTextAtlas() = default;

BakedTextAtlas::BakedTextAtlas(BakedTextAtlas &&) noexcept = default;

BakedTextAtlas &BakedTextAtlas::operator=(BakedTextAtlas &&) noexcept = default;

const TextAtlasBakeRequest &BakedTextAtlas::request() const {
  return m_impl->m_request;
}

const std::vector<GlyphAtlasPage> &BakedTextAtlas::pages() const {
  return m_impl->m_pages;
}

std::vector<BitmapImage> BakedTextAtlas::pageImages() const {
  std::vector<BitmapImage> images;
  images.reserve(m_impl->m_pages.size());
  for (const GlyphAtlasPage &page : m_impl->m_pages) {
    images.push_back(page.image);
  }
  return images;
}

const std::vector<GlyphAtlasEntry> &BakedTextAtlas::entries() const {
  return m_impl->m_entries;
}

const std::vector<AtlasPageUploadPlan> &BakedTextAtlas::uploadPlan() const {
  return m_impl->m_uploadPlan;
}

std::uint64_t BakedTextAtlas::revision() const { return m_impl->m_revision; }

AtlasUvOrigin BakedTextAtlas::uvOrigin() const { return atlasUvOrigin(); }

AtlasPixelFormat
BakedTextAtlas::pixelFormatForPage(std::size_t pageIndex) const {
  if (pageIndex >= m_impl->m_pagePixelFormats.size()) {
    throw std::out_of_range("pageIndex out of range");
  }
  return m_impl->m_pagePixelFormats[pageIndex];
}

const std::vector<MaterialKind> &
BakedTextAtlas::materialKindsForPage(std::size_t pageIndex) const {
  if (pageIndex >= m_impl->m_pageMaterialKinds.size()) {
    throw std::out_of_range("pageIndex out of range");
  }
  return m_impl->m_pageMaterialKinds[pageIndex];
}

const TextCompatibilityReport &BakedTextAtlas::compatibility() const {
  return m_impl->m_compatibility;
}

const TextAtlasBakeStats &BakedTextAtlas::bakeStats() const {
  return m_impl->m_bakeStats;
}

const LineSummary &BakedTextAtlas::summary() const { return m_impl->m_summary; }

const DiagnosticsSummary &BakedTextAtlas::diagnosticsSummary() const {
  return m_impl->m_diagnosticsSummary;
}

const std::vector<Diagnostic> &BakedTextAtlas::diagnostics() const {
  return m_impl->m_diagnostics;
}

class TextSystem::Impl {
public:
  Impl() : m_renderer(m_context) {}

  // One exact request key and its RGBA payloads share the byte allowance.
  static constexpr std::size_t MAX_PLAN_BYTES = 1024 * 1024;
  static constexpr std::size_t MAX_PLAN_IMAGES = 32;

  struct PlannedImages {
    TextRequest request;
    PendingGlyphImages images;

    bool matches(const TextRequest &next) const {
      const auto &a = request.layoutOptions;
      const auto &b = next.layoutOptions;
      return sameRasterSettings(request, next) &&
             request.verifyMetrics == next.verifyMetrics &&
             a.wrappingWidth == b.wrappingWidth &&
             a.horizontalAlign == b.horizontalAlign &&
             a.lineSpacingMultiplier == b.lineSpacingMultiplier &&
             a.baselinePolicy == b.baselinePolicy && request.text == next.text;
    }
  };

  void takePlannedImages(const TextRequest &request,
                         PendingGlyphImages &pending) {
    if (m_plannedImages) {
      if (m_plannedImages->matches(request)) {
        pending.swap(m_plannedImages->images);
      }
      m_plannedImages.reset();
    }
  }

  template <typename Atlas>
  auto makeAtlasImageFetcher(const TextLayoutContext &context,
                             const Atlas &atlas,
                             PendingGlyphImages *pendingImages,
                             DokuText::Impl::RasterSession &session) const {
    return [&, pendingImages](const ShapedCluster &cluster,
                              RasterizedGlyph &glyph,
                              std::vector<Diagnostic> &diagnostics) {
      if (cluster.glyphs.empty()) {
        return false;
      }
      if (const GlyphImageMetrics *metrics =
              RASTER_TIME(AtlasLookup, atlas.findImage(glyph.handle))) {
        RASTER_RECORD(AtlasHit, calls, 1);
        setImageMetrics(glyph.glyph, *metrics);
        glyph.isColorGlyph = glyph.isColorGlyph || metrics->usesColor;
        return true;
      }
      RASTER_RECORD(AtlasMiss, calls, 1);
      if (pendingImages == nullptr) {
        // Keep the cluster's advances and caret positions for atlas misses.
        return true;
      }

      auto [it, inserted] = pendingImages->try_emplace(glyph.handle.value);
      PendingGlyphImage &pending = it->second;
      if (inserted) {
        pending.bitmap = m_renderer.m_impl->renderCluster(
            context, cluster, session, glyph.clusterIndex, diagnostics);
        pending.metrics = glyphImageMetrics(pending.bitmap, glyph.isColorGlyph);
      } else if (pending.fromPlan) {
        // The current cluster handle identifies the composed image. A plain
        // single-glyph handle does not encode advance; use this shape's value.
        pending.bitmap.advance = glyph.glyph.advance;
        pending.fromPlan = false;
        RASTER_RECORD(PlanReuse, calls, 1);
        RASTER_RECORD(PlanReuse, bytes, pending.bitmap.image.rgba.size());
      } else {
        RASTER_RECORD(PendingReuse, calls, 1);
        if (pending.bitmap.image.rgba.empty()) {
          diagnostics.push_back(
              {DiagnosticSeverity::Warning, DiagnosticCode::MissingGlyphCluster,
               0, glyph.clusterIndex, "glyph cluster could not be rasterized",
               cluster.text, cluster.codePoints, cluster.fontPath});
        }
      }
      setImageMetrics(glyph.glyph, pending.metrics);
      glyph.glyph.advance = pending.bitmap.advance;
      glyph.isColorGlyph = glyph.isColorGlyph || pending.metrics.usesColor;
      return !pending.bitmap.image.rgba.empty();
    };
  }

  template <typename Atlas>
  TextLineLayout
  layoutAtlasLine(const TextLayoutContext &context, std::string_view text,
                  const Atlas &atlas,
                  PendingGlyphImages *pendingImages = nullptr) const {
    if (text.empty()) {
      return m_renderer.m_impl->layoutLine(context, text);
    }
    const TextShapeResult shape = m_renderer.shapeLine(context, text);
    DokuText::Impl::RasterSession session;
    auto fetchImage =
        makeAtlasImageFetcher(context, atlas, pendingImages, session);
    return m_renderer.layoutLine(
        m_renderer.m_impl->rasterizeLine(context, shape, fetchImage));
  }

  template <typename Atlas>
  MultiLineLayout
  layoutAtlasText(const TextLayoutContext &context, std::string_view text,
                  const Atlas &atlas,
                  PendingGlyphImages *pendingImages = nullptr) const {
    const MultiLineShapeResult shape = m_renderer.shapeText(context, text);
    DokuText::Impl::RasterSession session;
    auto fetchImage =
        makeAtlasImageFetcher(context, atlas, pendingImages, session);
    return m_renderer.m_impl->layoutText(context, shape, fetchImage);
  }

  void recordAtlasUpdate(TextAtlas &atlas, const GlyphAtlasCacheUpdate &update,
                         std::vector<AtlasPageUploadPlan> &plans) const {
    RASTER_SCOPE(UploadPlan);
    plans = buildUploadPlanFromCache(atlas.cache(), update, false);
    atlas.m_impl->m_lastUpdate = update;
    atlas.m_impl->m_lastUploadPlan = plans;
  }

  DokuTextContext m_context;
  DokuText m_renderer;
  std::optional<PlannedImages> m_plannedImages;
};

TextSystem::TextSystem() : m_impl(std::make_unique<Impl>()) {}

TextSystem::~TextSystem() = default;

TextSystem::TextSystem(TextSystem &&) noexcept = default;

TextSystem &TextSystem::operator=(TextSystem &&) noexcept = default;

FontChainId
TextSystem::registerFontFallbackChain(const FontFallbackChain &chain) {
  return m_impl->m_context.registerFontFallbackChain(chain);
}

FontFallbackChain
TextSystem::resolveFontFallbackChain(FontChainId fontChainId) const {
  return m_impl->m_context.resolveFontFallbackChain(fontChainId);
}

TextAtlas TextSystem::createAtlas(const TextAtlasOptions &options) const {
  return TextAtlas(options);
}

BakedTextAtlas
TextSystem::bakeTextAtlas(const TextAtlasBakeRequest &request) const {
  m_impl->m_plannedImages.reset();
  const auto startTime = std::chrono::steady_clock::now();
  BakedTextAtlas bakedAtlas(request);
  TextSeedRequest seedRequest;
  seedRequest.presets = request.seedPresets;
  seedRequest.customRanges = request.customRanges;
  seedRequest.texts = request.seedTexts;
  const std::vector<std::uint32_t> allCodePoints =
      makeTextSeedCodepoints(seedRequest);
  std::vector<std::uint32_t> codePoints = allCodePoints;
  if (request.bakeBudget.maxSeedCodePoints > 0 &&
      codePoints.size() > request.bakeBudget.maxSeedCodePoints) {
    codePoints.resize(request.bakeBudget.maxSeedCodePoints);
    appendBakeBudgetDiagnostic(
        bakedAtlas.m_impl->m_diagnostics,
        "seed code point budget exceeded; bake input was truncated");
  }
  if (codePoints.empty() && request.seedTexts.empty()) {
    appendConstraintDiagnostic(bakedAtlas.m_impl->m_diagnostics,
                               DiagnosticCode::CompatibilityConstraintViolation,
                               "text atlas bake request is empty");
    bakedAtlas.m_impl->m_compatibility.diagnostics =
        bakedAtlas.m_impl->m_diagnostics;
    bakedAtlas.m_impl->m_bakeStats = buildBakeStats(
        allCodePoints, codePoints.size(), request.seedTexts.size(),
        bakedAtlas.m_impl->m_entries, bakedAtlas.m_impl->m_pages,
        bakedAtlas.m_impl->m_diagnostics, 0.0);
    bakedAtlas.m_impl->m_diagnosticsSummary = buildDiagnosticsSummary(
        bakedAtlas.m_impl->m_diagnostics, bakedAtlas.m_impl->m_summary);
    return bakedAtlas;
  }

  TextRequest textRequest;
  textRequest.text = encodeSeedText(codePoints, request.seedTexts);
  textRequest.fontChainId = request.fontChainId;
  textRequest.paletteIndex = request.paletteIndex;
  textRequest.foregroundColor = request.foregroundColor;
  textRequest.pixelSize = request.pixelSize;

  GlyphAtlasCache cache(request.atlasContext);
  PendingGlyphImages pending;
  const MultiLineLayout layout =
      m_impl->layoutAtlasText(makeTextLayoutContext(textRequest),
                              textRequest.text, *cache.m_impl, &pending);
  const GlyphAtlasCacheUpdate update = cache.m_impl->ensureGlyphs(
      layout.glyphs, layout.summary, &pending, UpdatePagePixels::OMIT);

  bakedAtlas.m_impl->m_uploadPlan = buildAtlasPageUploadPlan(cache, update);
  bakedAtlas.m_impl->m_pages = cache.m_impl->takePages();
  bakedAtlas.m_impl->m_entries = cache.entries();
  bakedAtlas.m_impl->m_compatibility = analyzeTextCompatibility(layout);
  bakedAtlas.m_impl->m_summary = layout.summary;
  bakedAtlas.m_impl->m_summary.atlasPageCount =
      bakedAtlas.m_impl->m_pages.size();
  bakedAtlas.m_impl->m_diagnostics = collectPreparedDiagnostics(
      layout.diagnostics, bakedAtlas.m_impl->m_compatibility.diagnostics,
      update.diagnostics);
  bakedAtlas.m_impl->m_compatibility.diagnostics =
      bakedAtlas.m_impl->m_diagnostics;
  bakedAtlas.m_impl->m_diagnosticsSummary = buildDiagnosticsSummary(
      bakedAtlas.m_impl->m_diagnostics, bakedAtlas.m_impl->m_summary);
  bakedAtlas.m_impl->m_pagePixelFormats.assign(
      bakedAtlas.m_impl->m_pages.size(),
      AtlasPixelFormat::AlphaMaskStraightRgba);
  bakedAtlas.m_impl->m_pageMaterialKinds.resize(
      bakedAtlas.m_impl->m_pages.size());

  bakedAtlas.m_impl->m_imageMetrics.reserve(
      bakedAtlas.m_impl->m_entries.size());
  for (const GlyphAtlasEntry &entry : bakedAtlas.m_impl->m_entries) {
    bakedAtlas.m_impl->m_entryIndices.emplace(
        entry.handle.value, bakedAtlas.m_impl->m_imageMetrics.size());
    bakedAtlas.m_impl->m_imageMetrics.push_back(
        *cache.m_impl->findImage(entry.handle));
    if (entry.pageIndex >= 0 &&
        static_cast<std::size_t>(entry.pageIndex) <
            bakedAtlas.m_impl->m_pageMaterialKinds.size()) {
      appendUniqueValue(bakedAtlas.m_impl->m_pageMaterialKinds[entry.pageIndex],
                        entry.materialKind);
      if (entry.materialKind == MaterialKind::ColorBitmap) {
        bakedAtlas.m_impl->m_pagePixelFormats[entry.pageIndex] =
            AtlasPixelFormat::ColorStraightRgba;
      }
    }
  }

  const auto endTime = std::chrono::steady_clock::now();
  const double elapsedMilliseconds =
      std::chrono::duration<double, std::milli>(endTime - startTime).count();
  if (request.bakeBudget.maxGlyphs > 0 &&
      bakedAtlas.m_impl->m_entries.size() > request.bakeBudget.maxGlyphs) {
    appendBakeBudgetDiagnostic(
        bakedAtlas.m_impl->m_diagnostics,
        "glyph budget exceeded; baked atlas contains more glyphs than allowed");
  }
  if (request.bakeBudget.maxPages > 0 &&
      static_cast<int>(bakedAtlas.m_impl->m_pages.size()) >
          request.bakeBudget.maxPages) {
    appendBakeBudgetDiagnostic(
        bakedAtlas.m_impl->m_diagnostics,
        "page budget exceeded; baked atlas requires more pages than allowed");
  }
  if (request.bakeBudget.maxBakeMilliseconds > 0.0 &&
      elapsedMilliseconds > request.bakeBudget.maxBakeMilliseconds) {
    appendBakeBudgetDiagnostic(
        bakedAtlas.m_impl->m_diagnostics,
        "bake time budget exceeded; atlas bake took longer than allowed");
  }
  bakedAtlas.m_impl->m_bakeStats =
      buildBakeStats(allCodePoints, codePoints.size(), request.seedTexts.size(),
                     bakedAtlas.m_impl->m_entries, bakedAtlas.m_impl->m_pages,
                     bakedAtlas.m_impl->m_diagnostics, elapsedMilliseconds);
  bakedAtlas.m_impl->m_compatibility.diagnostics =
      bakedAtlas.m_impl->m_diagnostics;
  bakedAtlas.m_impl->m_diagnosticsSummary = buildDiagnosticsSummary(
      bakedAtlas.m_impl->m_diagnostics, bakedAtlas.m_impl->m_summary);

  bakedAtlas.m_impl->m_revision = computeBakedAtlasRevision(
      request, bakedAtlas.m_impl->m_entries, bakedAtlas.m_impl->m_pages);
  return bakedAtlas;
}

TextProbeResult TextSystem::probeText(const TextAtlas &atlas,
                                      std::string_view text,
                                      const TextPrepareOptions &options) const {
  return probeText(atlas, makeAtlasBackedRequest(atlas.options(),
                                                 std::string(text), options));
}

TextAtlasAppendPlan TextSystem::buildTextAtlasAppendPlan(
    const TextAtlas &atlas, std::string_view text,
    const TextPrepareOptions &options, const TextAtlasAppendBudget &budget) const {
  return buildTextAtlasAppendPlan(
      atlas, makeAtlasBackedRequest(atlas.options(), std::string(text), options),
      budget);
}

TextAtlasAppendPlan TextSystem::buildTextAtlasAppendPlan(
    const TextAtlas &atlas, const TextRequest &request,
    const TextAtlasAppendBudget &budget) const {
  m_impl->m_plannedImages.reset();
  TextAtlasAppendPlan plan;
  if (!matchesAtlasSettings(request, atlas.options(),
                            DiagnosticCode::CompatibilityConstraintViolation,
                            plan.diagnostics)) {
    return plan;
  }

  const TextLayoutContext context = makeTextLayoutContext(request);
  const MultiLineShapeResult shape =
      m_impl->m_renderer.shapeText(context, request.text);
  std::unordered_set<std::uint64_t> uniqueHandles;
  std::vector<const ShapedCluster *> missingClusters;
  for (const TextShapeResult &line : shape.lines) {
    for (const ShapedCluster &cluster : line.clusters) {
      if (cluster.glyphs.empty()) {
        continue;
      }
      const GlyphHandle handle = clusterGlyphHandle(cluster, context);
      if (RASTER_TIME(PlanLookup, atlas.containsGlyph(handle)) ||
          !uniqueHandles.insert(handle.value).second) {
        continue;
      }
      const ShapedGlyphInfo &first = cluster.glyphs.front();
      plan.candidates.push_back(
          {cluster.codePoints.empty() ? 0U : cluster.codePoints.front(), handle,
           first.glyphId, request.fontChainId, cluster.fontPath,
           pickMaterialKind(first.isColorGlyph), first.isColorGlyph});
      missingClusters.push_back(&cluster);
      if (first.isColorGlyph) {
        ++plan.estimatedColorGlyphCount;
      }
    }
  }

  plan.estimatedGlyphCount = plan.candidates.size();
  plan.budgetExceeded =
      (budget.maxGlyphs > 0 && plan.estimatedGlyphCount > budget.maxGlyphs) ||
      (budget.maxColorGlyphs > 0 &&
       plan.estimatedColorGlyphCount > budget.maxColorGlyphs);
  if (plan.budgetExceeded) {
    return plan;
  }

  // The upload-byte budget uses exact bitmap dimensions, including composited
  // color glyphs. Only unique, missing candidates reach this stage.
  DokuText::Impl::RasterSession session;
  std::vector<Diagnostic> diagnostics;
  PendingGlyphImages retained;
  const auto imageAllowance =
      Impl::MAX_PLAN_BYTES -
      std::min(request.text.size(), Impl::MAX_PLAN_BYTES);
  std::size_t retainedBytes = 0;
  std::size_t renderableCount = 0;
  plan.estimatedColorGlyphCount = 0;
  for (std::size_t index = 0; index < missingClusters.size(); ++index) {
    GlyphBitmap bitmap = m_impl->m_renderer.m_impl->renderCluster(
        context, *missingClusters[index], session, 0, diagnostics);
    if (bitmap.image.rgba.empty()) {
      continue;
    }
    const auto bytes = bitmap.image.rgba.size();
    plan.estimatedUploadBytes += bytes;
    if (retained.size() < Impl::MAX_PLAN_IMAGES &&
        bytes <= imageAllowance - retainedBytes) {
      const auto &candidate = plan.candidates[index];
      const auto metrics = glyphImageMetrics(bitmap, candidate.isColorGlyph);
      retained.emplace(candidate.handle.value,
                       PendingGlyphImage{std::move(bitmap), metrics, true});
      retainedBytes += bytes;
    }
    if (plan.candidates[index].isColorGlyph) {
      ++plan.estimatedColorGlyphCount;
    }
    if (renderableCount != index) {
      plan.candidates[renderableCount] = std::move(plan.candidates[index]);
    }
    ++renderableCount;
  }
  plan.candidates.resize(renderableCount);
  plan.estimatedGlyphCount = renderableCount;
  plan.budgetExceeded = budget.maxAtlasUploadBytes > 0 &&
                        plan.estimatedUploadBytes > budget.maxAtlasUploadBytes;
  if (!plan.budgetExceeded && !retained.empty()) {
    RASTER_RECORD(PlanRetained, calls, retained.size());
    RASTER_RECORD(PlanRetained, bytes, retainedBytes);
    m_impl->m_plannedImages.emplace(request, std::move(retained));
  }
  RASTER_RECORD(PlanLimit, calls,
                renderableCount >= Impl::MAX_PLAN_IMAGES ||
                    (renderableCount != 0 &&
                     plan.estimatedUploadBytes >= imageAllowance));
  return plan;
}

TextProbeResult TextSystem::probeText(const TextAtlas &atlas,
                                      const TextRequest &request) const {
  TextProbeResult result;
  result.request = request;
  result.requestedCodepointCount = decodeUtf8(request.text).size();

  if (!matchesAtlasSettings(request, atlas.options(),
                            DiagnosticCode::CompatibilityConstraintViolation,
                            result.diagnostics)) {
    return result;
  }

  const TextLayoutContext context = makeTextLayoutContext(request);
  const MultiLineShapeResult shape =
      m_impl->m_renderer.shapeText(context, request.text);

  for (const TextShapeResult &line : shape.lines) {
    for (const ShapedCluster &cluster : line.clusters) {
      if (cluster.glyphs.empty()) {
        continue;
      }
      const ShapedGlyphInfo &glyph = cluster.glyphs.front();
      const GlyphHandle handle = clusterGlyphHandle(cluster, context);
      ++result.resolvedGlyphCount;
      if (atlas.containsGlyph(handle)) {
        ++result.alreadyPresentGlyphCount;
      } else {
        ++result.missingGlyphCount;
        result.missingGlyphs.push_back(
            {cluster.codePoints.empty() ? 0U : cluster.codePoints.front(),
             handle, glyph.glyphId, request.fontChainId, cluster.fontPath,
             pickMaterialKind(glyph.isColorGlyph), glyph.isColorGlyph});
      }
    }
  }

  result.allGlyphsAvailable = (result.missingGlyphCount == 0);
  result.wouldAppendGlyphs = (result.missingGlyphCount > 0);
  result.diagnostics = shape.diagnostics;

  return result;
}

TextAtlasSeedResult
TextSystem::seedAtlas(TextAtlas &atlas,
                      const TextSeedRequest &seedRequest) const {
  m_impl->m_plannedImages.reset();
  TextAtlasSeedResult result;
  result.seedRequest = seedRequest;
  result.codePoints = makeTextSeedCodepoints(seedRequest);
  result.requestedCodepointCount = result.codePoints.size();

  if (result.codePoints.empty() && seedRequest.texts.empty()) {
    appendConstraintDiagnostic(result.diagnostics,
                               DiagnosticCode::CompatibilityConstraintViolation,
                               "text atlas seed request is empty");
    result.compatibility.diagnostics = result.diagnostics;
    return result;
  }

  TextPrepareOptions prepareOptions;
  TextRequest request = makeAtlasBackedRequest(
      atlas.options(), encodeSeedText(result.codePoints, seedRequest.texts),
      prepareOptions);
  PendingGlyphImages pending;
  auto &cache = *atlas.cache().m_impl;
  const MultiLineLayout layout = m_impl->layoutAtlasText(
      makeTextLayoutContext(request), request.text, cache, &pending);

  const std::size_t pageCountBefore = atlas.pages().size();

  result.atlasUpdate = cache.ensureGlyphs(layout.glyphs, layout.summary,
                                          &pending, UpdatePagePixels::OMIT);
  result.compatibility = analyzeTextCompatibility(layout);
  result.diagnostics = collectPreparedDiagnostics(
      layout.diagnostics, result.compatibility.diagnostics,
      result.atlasUpdate.diagnostics);
  result.compatibility.diagnostics = result.diagnostics;

  result.resolvedGlyphCount = layout.glyphs.size();
  result.insertedGlyphCount = result.atlasUpdate.updatedEntries.size();
  result.alreadyPresentGlyphCount =
      result.resolvedGlyphCount - result.insertedGlyphCount;

  result.missingGlyphCount = collectMissingGlyphs(result.diagnostics).size();
  result.atlasChanged = (result.insertedGlyphCount > 0) ||
                        (atlas.pages().size() > pageCountBefore);
  if (result.atlasChanged) {
    m_impl->recordAtlasUpdate(atlas, result.atlasUpdate,
                              result.atlasUploadPlan);
  }

  return result;
}

PreparedTextLine
TextSystem::prepareLine(TextAtlas &atlas, std::string_view text,
                        const TextPrepareOptions &options) const {
  TextRequest request =
      makeAtlasBackedRequest(atlas.options(), std::string(text), options);
  return prepareLine(atlas, request, options);
}

PreparedTextLine TextSystem::prepareLine(TextAtlas &atlas,
                                         const TextRequest &request) const {
  return prepareLine(atlas, request, TextPrepareOptions{});
}

PreparedTextLine
TextSystem::prepareLine(TextAtlas &atlas, const TextRequest &request,
                        const TextPrepareOptions &options) const {
  PreparedTextLine result;
  PendingGlyphImages pending;
  if (options.allowGlyphAppend) {
    m_impl->takePlannedImages(request, pending);
  }
  if (!matchesAtlasSettings(request, atlas.options(),
                            DiagnosticCode::CompatibilityConstraintViolation,
                            result.diagnostics)) {
    result.glyphSetRevision = atlas.glyphSetRevision();
    result.atlasTextureRevision = atlas.atlasTextureRevision();
    return result;
  }
  auto &cache = *atlas.cache().m_impl;
  result.layout = m_impl->layoutAtlasLine(
      makeTextLayoutContext(request), request.text, cache,
      options.allowGlyphAppend ? &pending : nullptr);
  if (options.allowGlyphAppend) {
    result.atlasUpdate =
        cache.ensureGlyphs(result.layout.glyphs, result.layout.summary,
                           &pending, UpdatePagePixels::OMIT);
    m_impl->recordAtlasUpdate(atlas, result.atlasUpdate,
                              result.atlasUploadPlan);
  }
  result.glyphSetRevision = atlas.glyphSetRevision();
  result.atlasTextureRevision = atlas.atlasTextureRevision();
  result.drawRun = buildAtlasDrawRun(
      result.layout,
      [&](GlyphHandle handle) { return cache.findEntry(handle); },
      atlas.pages().size(), CACHE_GLYPH_MISSING);
  result.caretBoundaries = result.layout.caretBoundaries;
  result.drawRun.diagnostics.insert(result.drawRun.diagnostics.end(),
                                    result.atlasUpdate.diagnostics.begin(),
                                    result.atlasUpdate.diagnostics.end());
  result.drawRun.diagnosticsSummary = buildDiagnosticsSummary(
      result.drawRun.diagnostics, result.drawRun.summary);
  result.compatibility = analyzeTextCompatibility(result.drawRun);
  result.submission = buildSubmission(result.drawRun, result.compatibility);
  result.diagnostics = collectPreparedDiagnostics(
      result.layout.diagnostics, result.drawRun.diagnostics,
      result.atlasUpdate.diagnostics);
  result.missingGlyphs = collectMissingGlyphs(result.diagnostics);
  return result;
}

PreparedTextParagraph
TextSystem::prepareText(TextAtlas &atlas, std::string_view text,
                        const TextPrepareOptions &options) const {
  TextRequest request =
      makeAtlasBackedRequest(atlas.options(), std::string(text), options);
  return prepareText(atlas, request, options);
}

PreparedTextParagraph
TextSystem::prepareText(TextAtlas &atlas, const TextRequest &request) const {
  return prepareText(atlas, request, TextPrepareOptions{});
}

PreparedTextParagraph
TextSystem::prepareText(TextAtlas &atlas, const TextRequest &request,
                        const TextPrepareOptions &options) const {
  PreparedTextParagraph result;
  PendingGlyphImages pending;
  if (options.allowGlyphAppend) {
    m_impl->takePlannedImages(request, pending);
  }
  if (!matchesAtlasSettings(request, atlas.options(),
                            DiagnosticCode::CompatibilityConstraintViolation,
                            result.diagnostics)) {
    result.glyphSetRevision = atlas.glyphSetRevision();
    result.atlasTextureRevision = atlas.atlasTextureRevision();
    return result;
  }
  auto &cache = *atlas.cache().m_impl;
  result.layout = m_impl->layoutAtlasText(
      makeTextLayoutContext(request), request.text, cache,
      options.allowGlyphAppend ? &pending : nullptr);
  if (options.allowGlyphAppend) {
    result.atlasUpdate =
        cache.ensureGlyphs(result.layout.glyphs, result.layout.summary,
                           &pending, UpdatePagePixels::OMIT);
    m_impl->recordAtlasUpdate(atlas, result.atlasUpdate,
                              result.atlasUploadPlan);
  }
  result.glyphSetRevision = atlas.glyphSetRevision();
  result.atlasTextureRevision = atlas.atlasTextureRevision();
  result.drawRun = buildAtlasDrawText(
      result.layout,
      [&](GlyphHandle handle) { return cache.findEntry(handle); },
      atlas.pages().size(), CACHE_GLYPH_MISSING);
  result.drawRun.diagnostics.insert(result.drawRun.diagnostics.end(),
                                    result.atlasUpdate.diagnostics.begin(),
                                    result.atlasUpdate.diagnostics.end());
  result.drawRun.diagnosticsSummary = buildDiagnosticsSummary(
      result.drawRun.diagnostics, result.drawRun.summary);
  result.compatibility = analyzeTextCompatibility(result.drawRun);
  result.submission = buildSubmission(result.drawRun, result.compatibility);
  result.diagnostics = collectPreparedDiagnostics(
      result.layout.diagnostics, result.drawRun.diagnostics,
      result.atlasUpdate.diagnostics);
  result.missingGlyphs = collectMissingGlyphs(result.diagnostics);
  return result;
}

PreparedTextLine TextSystem::layoutTextLine(const BakedTextAtlas &atlas,
                                            const TextRequest &request) const {
  PreparedTextLine result;
  result.bakedAtlasRevision = atlas.revision();
  if (!matchesAtlasSettings(request, atlas.request(),
                            DiagnosticCode::BakedAtlasMismatch,
                            result.diagnostics)) {
    result.missingGlyphs = collectMissingGlyphs(result.diagnostics);
    return result;
  }

  result.layout = m_impl->layoutAtlasLine(makeTextLayoutContext(request),
                                          request.text, *atlas.m_impl);
  result.drawRun = buildAtlasDrawRun(
      result.layout,
      [&](GlyphHandle handle) { return atlas.m_impl->findEntry(handle); },
      atlas.pages().size(), BAKED_GLYPH_MISSING);
  result.caretBoundaries = result.layout.caretBoundaries;
  result.compatibility = analyzeTextCompatibility(result.drawRun);
  result.submission = buildSubmission(result.drawRun, result.compatibility);
  result.diagnostics = result.drawRun.diagnostics;
  result.missingGlyphs = collectMissingGlyphs(result.diagnostics);
  return result;
}

PreparedTextParagraph
TextSystem::layoutTextParagraph(const BakedTextAtlas &atlas,
                                const TextRequest &request) const {
  PreparedTextParagraph result;
  result.bakedAtlasRevision = atlas.revision();
  if (!matchesAtlasSettings(request, atlas.request(),
                            DiagnosticCode::BakedAtlasMismatch,
                            result.diagnostics)) {
    result.missingGlyphs = collectMissingGlyphs(result.diagnostics);
    return result;
  }

  result.layout = m_impl->layoutAtlasText(makeTextLayoutContext(request),
                                          request.text, *atlas.m_impl);
  result.drawRun = buildAtlasDrawText(
      result.layout,
      [&](GlyphHandle handle) { return atlas.m_impl->findEntry(handle); },
      atlas.pages().size(), BAKED_GLYPH_MISSING);
  result.compatibility = analyzeTextCompatibility(result.drawRun);
  result.submission = buildSubmission(result.drawRun, result.compatibility);
  result.diagnostics = result.drawRun.diagnostics;
  result.missingGlyphs = collectMissingGlyphs(result.diagnostics);
  return result;
}


std::span<const TextCaretBoundary> caretBoundaries(const TextLineLayout &line) {
  return line.caretBoundaries;
}

std::span<const TextCaretBoundary>
caretBoundaries(const PreparedTextLine &line) {
  if (!line.caretBoundaries.empty()) {
    return line.caretBoundaries;
  }
  return caretBoundaries(line.layout);
}

TextHitTestResult hitTestTextLine(const TextLineLayout &line, float x) {
  const std::span<const TextCaretBoundary> boundaries = caretBoundaries(line);
  if (boundaries.empty()) {
    return {};
  }
  if (x <= boundaries.front().x) {
    return {boundaries.front().byteOffset, 0U, boundaries.front().x};
  }
  const std::uint32_t lastIndex =
      static_cast<std::uint32_t>(boundaries.size() - 1U);
  if (x >= boundaries.back().x) {
    return {boundaries.back().byteOffset, lastIndex, boundaries.back().x};
  }
  for (std::size_t index = 0; index + 1U < boundaries.size(); ++index) {
    const TextCaretBoundary &left = boundaries[index];
    const TextCaretBoundary &right = boundaries[index + 1U];
    const float midpoint = (left.x + right.x) * 0.5F;
    if (x < midpoint) {
      return {left.byteOffset, static_cast<std::uint32_t>(index), left.x};
    }
    if (x <= right.x) {
      return {right.byteOffset, static_cast<std::uint32_t>(index + 1U),
              right.x};
    }
  }
  return {boundaries.back().byteOffset, lastIndex, boundaries.back().x};
}

TextHitTestResult hitTestTextLine(const PreparedTextLine &line, float x) {
  return hitTestTextLine(line.layout, x);
}

TextHitTestResult caretForByteOffset(const TextLineLayout &line,
                                     std::size_t byteOffset) {
  const std::span<const TextCaretBoundary> boundaries = caretBoundaries(line);
  if (boundaries.empty()) {
    return {};
  }
  if (line.hasRightToLeftClusters) {
    const auto distance = [byteOffset](const auto &boundary) {
      return boundary.byteOffset > byteOffset
          ? boundary.byteOffset - byteOffset : byteOffset - boundary.byteOffset;
    };
    const auto chosen = std::min_element(
        boundaries.begin(), boundaries.end(), [&](const auto &a, const auto &b) {
          if (distance(a) != distance(b)) return distance(a) < distance(b);
          if (a.byteOffset != b.byteOffset) return a.byteOffset < b.byteOffset;
          return a.leading && !b.leading;
        });
    return {chosen->byteOffset,
            static_cast<std::uint32_t>(chosen - boundaries.begin()), chosen->x};
  }
  if (byteOffset <= boundaries.front().byteOffset) {
    return {boundaries.front().byteOffset, 0U, boundaries.front().x};
  }
  const std::uint32_t lastIndex =
      static_cast<std::uint32_t>(boundaries.size() - 1U);
  if (byteOffset >= boundaries.back().byteOffset) {
    return {boundaries.back().byteOffset, lastIndex, boundaries.back().x};
  }

  const auto lower = std::lower_bound(
      boundaries.begin(), boundaries.end(), byteOffset,
      [](const TextCaretBoundary &boundary, std::size_t offset) {
        return boundary.byteOffset < offset;
      });
  if (lower != boundaries.end() && lower->byteOffset == byteOffset) {
    const std::size_t index =
        static_cast<std::size_t>(std::distance(boundaries.begin(), lower));
    return {lower->byteOffset, static_cast<std::uint32_t>(index), lower->x};
  }

  const auto upper = lower;
  const auto previous = std::prev(lower);
  const std::size_t previousDistance = byteOffset - previous->byteOffset;
  const std::size_t upperDistance = upper->byteOffset - byteOffset;
  const auto chosen = previousDistance <= upperDistance ? previous : upper;
  const std::size_t index =
      static_cast<std::size_t>(std::distance(boundaries.begin(), chosen));
  return {chosen->byteOffset, static_cast<std::uint32_t>(index), chosen->x};
}

TextHitTestResult caretForByteOffset(const PreparedTextLine &line,
                                     std::size_t byteOffset) {
  return caretForByteOffset(line.layout, byteOffset);
}

float caretXForByteOffset(const TextLineLayout &line, std::size_t byteOffset) {
  return caretForByteOffset(line, byteOffset).caretX;
}

float caretXForByteOffset(const PreparedTextLine &line,
                          std::size_t byteOffset) {
  return caretForByteOffset(line, byteOffset).caretX;
}

std::vector<TextSelectionRect>
selectionRectsForByteRange(const TextLineLayout &line,
                           std::size_t beginByteOffset,
                           std::size_t endByteOffset) {
  if (beginByteOffset > endByteOffset) {
    std::swap(beginByteOffset, endByteOffset);
  }
  const TextHitTestResult begin = caretForByteOffset(line, beginByteOffset);
  const TextHitTestResult end = caretForByteOffset(line, endByteOffset);
  if (begin.byteOffset == end.byteOffset) return {};
  const float height = static_cast<float>(
      std::max(1, std::max(line.metrics.ascent + line.metrics.descent,
                           static_cast<int>(line.metrics.pixelSize))));
  if (!line.hasRightToLeftClusters) {
    const float x = std::min(begin.caretX, end.caretX);
    const float right = std::max(begin.caretX, end.caretX);
    if (right <= x) return {};
    return {{x, 0.0F, right - x, height}};
  }

  std::vector<TextSelectionRect> result;
  const auto boundaries = caretBoundaries(line);
  for (std::size_t i = 0; i < line.clusters.size(); ++i) {
    const auto &cluster = line.clusters[i];
    const auto start = std::max(begin.byteOffset, cluster.beginByteOffset);
    const auto finish = std::min(end.byteOffset, cluster.endByteOffset);
    if (start >= finish) continue;
    const auto position = [&](std::size_t byte) {
      if (byte == cluster.beginByteOffset)
        return cluster.rightToLeft ? cluster.xMax : cluster.xMin;
      if (byte == cluster.endByteOffset)
        return cluster.rightToLeft ? cluster.xMin : cluster.xMax;
      const auto it = std::find_if(boundaries.begin(), boundaries.end(), [=](const auto &b) {
        return b.clusterIndex == i && b.byteOffset == byte;
      });
      return it != boundaries.end() ? it->x : cluster.xMin;
    };
    const float a = position(start), b = position(finish);
    const float left = std::min(a, b), right = std::max(a, b);
    if (left >= right) continue;
    if (!result.empty() && left <= result.back().x + result.back().width) {
      result.back().width = right - result.back().x;
    } else {
      result.push_back({left, 0.0F, right - left, height});
    }
  }
  return result;
}

std::vector<TextSelectionRect>
selectionRectsForByteRange(const PreparedTextLine &line,
                           std::size_t beginByteOffset,
                           std::size_t endByteOffset) {
  return selectionRectsForByteRange(line.layout, beginByteOffset,
                                    endByteOffset);
}

} // namespace doku::text
