#include "AtlasTestChecks.hpp"
#include <DokuText/DokuText.hpp>

#include <iostream>

using namespace doku::text;
using doku_test::atlas::check;

int main() try {
  // Keep both public results past the lifetime of their producer.
  TextRasterResult first, second;
  {
    DokuTextContext context;
    DokuText renderer(context);
    const std::vector<std::string> fonts{"tests/fixtures/plan.ttf"};
    TextLayoutContext layout;
    layout.fontChainId =
        context.registerFontFallbackChain({fonts, fonts, fonts});
    layout.pixelSize = 100;
    layout.verifyMetrics = true;
    auto shape = renderer.shapeLine(layout, "PA\u20e3P ");
    check(shape.clusters.size() == 4 && shape.clusters[0].glyphs.size() == 1 &&
              shape.clusters[1].glyphs.size() == 2 &&
              shape.clusters[2].glyphs.size() == 1 &&
              shape.clusters[3].glyphs.size() == 1,
          "single, base with positioned mark, repeated single, empty outline");
    const auto positioned = shape.clusters[0].glyphs[0];
    check(positioned.xOffset < 0 && positioned.yOffset > 0,
          "fixture GPOS offsets");
    auto &repeated = shape.clusters[2].glyphs[0];
    repeated.xOffset = repeated.yOffset = 0;
    repeated.xAdvance += 7;
    doku_test::atlas::RasterObservation observation;
    first =
        observation.run([&] { return renderer.rasterizeLine(layout, shape); });
    check(first.glyphs.size() == 4 && first.diagnostics.empty(),
          "complete verified raster");
#ifdef DOKU_TEXT_RASTER_PROBES
    using enum profile::Stage;
    auto &s = observation.sample;
    check(s[SingleGlyph].calls == 4 && s[GlyphHit].calls == 1 &&
              s[ClusterCopy].calls == 2 && s[ClusterNormalize].calls == 2 &&
              s[ClusterInit].calls == 2 && s[ClusterBlit].calls == 2,
          "retain the cache hit, empty placeholder and multi-glyph blits");
#endif
    const auto &a = first.glyphs[0].glyph;
    const auto &b = first.glyphs[2].glyph;
    check(a.image.width == b.image.width && a.image.height == b.image.height &&
              a.image.rgba == b.image.rgba &&
              a.bearingX == b.bearingX + positioned.xOffset &&
              a.bearingY == b.bearingY + positioned.yOffset &&
              a.advance == positioned.xAdvance &&
              b.advance == repeated.xAdvance,
          "same cached glyph with two placements and advances");
    const auto &blank = first.glyphs[3].glyph;
    check(blank.bearingX == 0 && blank.bearingY == 0 &&
              blank.advance == shape.clusters[3].glyphs[0].xAdvance &&
              blank.image.width == 1 && blank.image.height == 1 &&
              blank.image.rgba == std::vector<uint8_t>(4, 0),
          "blank image, bearings and shaped advance");
    second = renderer.rasterizeLine(layout, shape);
  }
  auto &rgba = first.glyphs.at(0).glyph.image.rgba;
  bool transparent = false, partial = false;
  for (std::size_t i = 0; i < rgba.size(); i += 4) {
    if (rgba[i + 3] == 0) {
      transparent = true;
      check((rgba[i] | rgba[i + 1] | rgba[i + 2]) == 0, "transparent black");
    } else {
      partial |= rgba[i + 3] < 255;
      check(rgba[i] == 255 && rgba[i + 1] == 255 && rgba[i + 2] == 255,
            "straight RGB for nonzero monochrome coverage");
    }
  }
  check(transparent && partial,
        "triangular outline must exercise both alpha cases");
  const auto saved = rgba;
  rgba[0] ^= 255;
  check(first.glyphs[2].glyph.image.rgba == saved &&
            second.glyphs.at(0).glyph.image.rgba == saved,
        "independent public image storage within and across sessions");
  return 0;
} catch (const std::exception &e) {
  std::cerr << "SingleGlyphCluster: " << e.what() << '\n';
  return 1;
}
