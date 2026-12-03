#pragma once

#include "core/RasterProfile.hpp"
#include <DokuText/DokuText.hpp>

#include <algorithm>
#include <stdexcept>
#include <tuple>

namespace doku_test::atlas {
using namespace doku::text;

inline void check(bool ok, const char *message) {
  if (!ok)
    throw std::runtime_error(message);
}

struct RasterObservation {
#ifdef DOKU_TEXT_RASTER_PROBES
  profile::Sample sample;
#endif

  auto run(auto call) {
#ifdef DOKU_TEXT_RASTER_PROBES
    sample = {};
    profile::active = &sample;
    struct Reset {
      ~Reset() { profile::active = nullptr; }
    } reset;
#endif
    return call();
  }
};

auto rect(const auto &r) { return std::tuple{r.minX, r.minY, r.maxX, r.maxY}; }

void diagnosticsEqual(const auto &a, const auto &b) {
  auto key = [](const Diagnostic &d) {
    return std::tie(d.code, d.severity, d.lineIndex, d.clusterIndex, d.message,
                    d.clusterText, d.codePoints, d.fontPath);
  };
  check(std::ranges::equal(a, b, {}, key, key), "diagnostics");
}

void pagesEqual(const auto &a, const auto &b) {
  check(a.size() == b.size(), "page count");
  for (std::size_t i = 0; i < a.size(); ++i) {
    const auto &x = a[i], &y = b[i];
    check(x.handle.value == y.handle.value && x.image.width == y.image.width &&
              x.image.height == y.image.height && x.image.rgba == y.image.rgba,
          "page pixels or dimensions");
  }
}

void entriesEqual(const auto &a, const auto &b) {
  auto key = [](const GlyphAtlasEntry &e) {
    return std::tuple{e.handle.value,        e.glyphId,
                      e.lineIndex,           e.clusterIndex,
                      e.glyphIndexInCluster, e.glyphIndex,
                      e.pageIndex,           e.pageHandle.value,
                      rect(e.pixelRect),     rect(e.uvRect),
                      e.isColorGlyph,        e.materialKind,
                      e.samplerKind,         e.blendHint};
  };
  check(std::ranges::equal(a, b, {}, key, key), "atlas entries");
}

inline auto placed(const PositionedGlyph &g) {
  return std::tuple{g.handle.value,
                    g.glyphId,
                    g.lineIndex,
                    g.clusterIndex,
                    g.originX,
                    g.originY,
                    g.glyph.advance,
                    g.glyph.bearingX,
                    g.glyph.bearingY,
                    g.glyph.image.width,
                    g.glyph.image.height,
                    g.materialKind,
                    g.atlasPageHandle.value,
                    g.atlasPage,
                    rect(g.atlasRect),
                    rect(g.uvRect)};
}
} // namespace doku_test::atlas
