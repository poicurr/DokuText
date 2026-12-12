#pragma once

#include "adapter/render/ColrV1Renderer.hpp"
#include <ft2build.h>
#include FT_FREETYPE_H
#include FT_COLOR_H

#include <hb-ft.h>

#include <DokuText/Types.hpp>

#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <unordered_map>
#include <vector>

namespace doku::text::detail {
struct FreeTypeLibraryDeleter {
  void operator()(FT_Library library) const {
    if (library != nullptr) {
      FT_Done_FreeType(library);
    }
  }
};

struct FreeTypeFaceDeleter {
  void operator()(FT_Face face) const {
    if (face != nullptr) {
      FT_Done_Face(face);
    }
  }
};

struct HbFaceDeleter {
  void operator()(hb_face_t *face) const {
    if (face != nullptr) {
      hb_face_destroy(face);
    }
  }
};

struct HbFontDeleter {
  void operator()(hb_font_t *font) const {
    if (font != nullptr) {
      hb_font_destroy(font);
    }
  }
};

struct HbBufferDeleter {
  void operator()(hb_buffer_t *buffer) const {
    if (buffer != nullptr) {
      hb_buffer_destroy(buffer);
    }
  }
};

using FreeTypeLibraryHandle =
    std::unique_ptr<std::remove_pointer_t<FT_Library>, FreeTypeLibraryDeleter>;
using FreeTypeFaceHandle =
    std::unique_ptr<std::remove_pointer_t<FT_Face>, FreeTypeFaceDeleter>;
using HbFaceHandle = std::unique_ptr<hb_face_t, HbFaceDeleter>;
using HbFontHandle = std::unique_ptr<hb_font_t, HbFontDeleter>;
using HbBufferHandle = std::unique_ptr<hb_buffer_t, HbBufferDeleter>;

struct FontContext {
  std::string m_path;
  FreeTypeFaceHandle m_face;
  HbFaceHandle m_hbFace;
  HbFontHandle m_hbFont;
};

struct TextCluster {
  std::vector<std::uint32_t> m_codePoints;
  std::size_t m_beginByteOffset = 0;
  std::size_t m_endByteOffset = 0;

  [[nodiscard]] std::string_view sourceText(std::string_view line) const {
    return line.substr(m_beginByteOffset, m_endByteOffset - m_beginByteOffset);
  }
};

struct ShapedGlyph {
  hb_codepoint_t m_glyphId = 0;
  int m_xAdvance = 0;
  int m_yAdvance = 0;
  int m_xOffset = 0;
  int m_yOffset = 0;
};

struct ClusterRenderResult {
  GlyphSurface m_surface;
  std::vector<ShapedGlyph> m_shapedGlyphs;
  ColrV1RenderStats m_colrV1Stats;
  std::size_t m_colrV1GlyphCount = 0;
};

struct GlyphCacheKey {
  const FontContext *m_font = nullptr;
  hb_codepoint_t m_glyphId = 0;
  unsigned int m_paletteIndex = 0;

  std::optional<ForegroundColor> m_foregroundColor;

  bool operator==(const GlyphCacheKey &) const = default;
};

// A leading presence bit distinguishes an explicit transparent black from the
// default.
inline std::uint64_t
foregroundKey(const std::optional<ForegroundColor> &color) {
  if (!color) {
    return 0;
  }
  std::uint64_t value = 1;
  for (std::uint8_t channel : *color) {
    value = (value << 8U) | channel;
  }
  return value;
}

struct GlyphCacheKeyHasher {
  std::size_t operator()(const GlyphCacheKey &key) const {
    return std::hash<const FontContext *>{}(key.m_font) ^
           (static_cast<std::size_t>(key.m_glyphId) << 1U) ^
           static_cast<std::size_t>(key.m_paletteIndex) ^
           std::hash<std::uint64_t>{}(foregroundKey(key.m_foregroundColor));
  }
};

struct CachedGlyphRender {
  GlyphSurface m_surface;
  ColrV1RenderStats m_colrV1Stats;
};

// One resolved CPAL table per raster session. As with GlyphCacheKey, the
// owning text context keeps the referenced font alive for the whole session.
struct PaletteCache {
  const FontContext *m_font = nullptr;
  unsigned int m_index = 0;
  std::optional<ForegroundColor> m_foreground;
  ColorPalette m_palette;
};

struct GlyphRenderCache {
  std::unordered_map<GlyphCacheKey, CachedGlyphRender, GlyphCacheKeyHasher>
      m_glyphs;
  PaletteCache m_palette;
};

struct CacheStats {
  std::size_t m_glyphHits = 0;
  std::size_t m_glyphMisses = 0;
  std::size_t m_clusterHits = 0;
  std::size_t m_clusterMisses = 0;
};

void accumulateColrV1Stats(ColrV1RenderStats &dst,
                           const ColrV1RenderStats &src);

[[nodiscard]] bool fileExists(const std::string &path);

[[nodiscard]] std::string
resolveExistingPath(std::initializer_list<std::string> candidates);

[[nodiscard]] std::vector<std::uint32_t> decodeUtf8(std::string_view text);

[[nodiscard]] std::string describeCluster(const TextCluster &cluster);

[[nodiscard]] bool shouldUseEmojiFont(const TextCluster &cluster);

[[nodiscard]] FontContext makeFontContext(FT_Library library,
                                          const std::string &fontPath,
                                          unsigned int pixelSize);

[[nodiscard]] bool hasColrV1RootPaint(FontContext &font,
                                      hb_codepoint_t glyphId);

[[nodiscard]] std::vector<TextCluster>
clusterText(const std::vector<std::uint32_t> &codePoints);

[[nodiscard]] GlyphSurface
renderSingleGlyph(FontContext &font, hb_codepoint_t glyphId,
                  unsigned int paletteIndex, PaletteCache &paletteCache,
                  const ColrV1RenderOptions &options,
                  ColrV1RenderStats *stats = nullptr,
                  const std::optional<ForegroundColor> &foreground = {});

[[nodiscard]] ClusterRenderResult
renderGlyphCluster(FontContext &font, const TextCluster &cluster,
                   const std::vector<ShapedGlyph> &shapedGlyphs,
                   unsigned int paletteIndex, GlyphRenderCache &glyphCache,
                   CacheStats &cacheStats, const ColrV1RenderOptions &options,
                   const std::optional<ForegroundColor> &foreground);

[[nodiscard]] ClusterRenderResult
renderGlyphCluster(FontContext &font, const TextCluster &cluster,
                   unsigned int paletteIndex, GlyphRenderCache &glyphCache,
                   CacheStats &cacheStats, const ColrV1RenderOptions &options);

[[nodiscard]] bool
verifyClusterMetrics(int actualAdvance, int expectedAdvance,
                     int expectedYAdvance,
                     const std::vector<std::uint32_t> &codePoints);

} // namespace doku::text::detail
