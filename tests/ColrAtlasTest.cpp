#include <DokuText/DokuText.hpp>

#ifdef DOKU_TEXT_RASTER_PROBES
#include "AtlasTestChecks.hpp"
#endif

#include <algorithm>
#include <array>
#include <cmath>
#include <iostream>
#include <map>
#include <stdexcept>

namespace {
using namespace doku::text;
using Pixel = std::array<int, 4>;

struct Sample {
  PositionedGlyph glyph;
  std::vector<Pixel> pixels;

  int width() const { return glyph.atlasRect.maxX - glyph.atlasRect.minX; }
  int height() const { return glyph.atlasRect.maxY - glyph.atlasRect.minY; }

  // Coordinates of the pixel's lower-left corner relative to the baseline.
  Pixel at(int x, int y) const {
    const int col = x - glyph.glyph.bearingX;
    const int row = glyph.glyph.bearingY - 1 - y;
    if (col < 0 || col >= width() || row < 0 || row >= height()) {
      return {};
    }
    return pixels.at(row * width() + col);
  }
  int painted() const {
    return static_cast<int>(std::count_if(pixels.begin(), pixels.end(),
                                          [](Pixel p) { return p[3] != 0; }));
  }
};

Sample readSample(const PositionedGlyph &glyph,
                  const std::vector<GlyphAtlasPage> &pages) {
  Sample sample{glyph, {}};
  const auto &g = sample.glyph;
  const auto &page = pages.at(g.atlasPage).image;
  for (int y = g.atlasRect.minY; y < g.atlasRect.maxY; ++y) {
    for (int x = g.atlasRect.minX; x < g.atlasRect.maxX; ++x) {
      const auto i = 4U * (y * page.width + x);
      sample.pixels.push_back({page.rgba.at(i), page.rgba.at(i + 1),
                               page.rgba.at(i + 2), page.rgba.at(i + 3)});
    }
  }
  return sample;
}
Sample render(DokuText &renderer, TextRequest &request, GlyphAtlasCache &cache,
              char ch) {
  request.text.assign(1, ch);
  const auto run = renderer.prepareLine(request, cache);
  if (run.glyphs.size() != 1 || run.glyphs.front().atlasPage < 0) {
    throw std::runtime_error("missing atlas entry for " + request.text);
  }
  return readSample(run.glyphs.front(), cache.pages());
}

void checkMixedRadial() {
  DokuTextContext context;
  const std::vector<std::string> fonts = {"tests/fixtures/colr.ttf"};
  TextRequest request;
  request.fontChainId = context.registerFontFallbackChain({fonts, fonts, fonts});
  request.pixelSize = 101;
  DokuText renderer(context);
  for (int alpha : {255, 254, 128, 0}) {
    const ForegroundColor color{231, 79, 24, static_cast<uint8_t>(alpha)};
    request.foregroundColor = color;
    GlyphAtlasCache cache;
    auto draw = [&] { return render(renderer, request, cache, 'm'); };
#ifdef DOKU_TEXT_RASTER_PROBES
    doku_test::atlas::RasterObservation observation;
    const auto pad = observation.run(draw);
    const auto eligible = observation.sample[profile::Stage::RadialOpaque].calls;
    if ((eligible > 0) != (alpha == 255) ||
        observation.sample[profile::Stage::RadialInterpolated].calls <= eligible)
      throw std::runtime_error("resolved alpha must select per-interval encoding");
#else
    const auto pad = draw();
#endif
    const auto center = pad.at(25, 30);
    const Pixel expected = alpha ? Pixel{231, 79, 24, alpha} : Pixel{};
    if (center != expected || pad.at(56, 52)[3] != 0)
      throw std::runtime_error("PAD endpoint or resolved foreground alpha");
    const auto repeat = render(renderer, request, cache, 'n');
    const auto reflect = render(renderer, request, cache, 'o');
    if (alpha == 255) {
      // All three extend modes select the same opaque interval here.
      const Pixel inside = pad.at(17, 35);
      if (inside != repeat.at(17, 35) || inside != reflect.at(17, 35) ||
          inside[3] != 255 || inside[0] == inside[1] || inside[1] == inside[2])
        throw std::runtime_error("opaque colored radial interval");
      // REPEAT wraps into the opaque interval at this fractional top edge.
      const int coverage = repeat.at(26, 59)[3];
      if (coverage <= 0 || coverage >= 255 || repeat.at(26, 58)[3] != 255)
        throw std::runtime_error("ClipBox coverage after opaque radial paint");
    }
    if (repeat.pixels == pad.pixels || reflect.pixels == repeat.pixels ||
        !std::any_of(repeat.pixels.begin(), repeat.pixels.end(),
                     [](Pixel p) { return p[3] > 0 && p[3] < 255; }))
      throw std::runtime_error("radial extend or fractional coverage");
  }
}

void checkPaletteReuse() {
  DokuTextContext context;
  DokuText renderer(context);
  const std::vector<std::string> fonts{"tests/fixtures/clip.ttf",
                                       "tests/fixtures/colr.ttf"};
  TextLayoutContext layout;
  layout.fontChainId = context.registerFontFallbackChain({fonts, fonts, fonts});
  layout.pixelSize = 100;
  // h and k share a palette, H switches to the first font, then Y uses a
  // COLRv0 entry outside the first font's two-color palette.
  const std::string text = "hkHY";
  const auto shape = renderer.shapeLine(layout, text);
#ifdef DOKU_TEXT_RASTER_PROBES
  doku_test::atlas::RasterObservation op;
  const auto line = op.run([&] { return renderer.rasterizeLine(layout, shape); });
  if (op.sample[profile::Stage::PaletteLoad].calls != 3)
    throw std::runtime_error("expected one palette load per font run");
#else
  const auto line = renderer.rasterizeLine(layout, shape);
#endif
  if (line.glyphs.size() != text.size() || line.diagnostics.size() != 3 ||
      !std::ranges::all_of(line.diagnostics, [](const Diagnostic &d) {
        return d.severity == DiagnosticSeverity::Info &&
               d.code == DiagnosticCode::FontFallbackApplied;
      }))
    throw std::runtime_error("incomplete mixed-palette line");
  for (std::size_t i = 0; i < text.size(); ++i) {
    const auto single = renderer.rasterizeLine(
        layout, renderer.shapeLine(layout, text.substr(i, 1)));
    const auto &glyph = line.glyphs[i].glyph;
    if (glyph.fontPath != fonts[i == 2 ? 0 : 1] ||
        glyph.image.rgba != single.glyphs.at(0).glyph.image.rgba)
      throw std::runtime_error("mixed-font palette differs from isolated glyph");
  }
}

void checkNestedClips() {
  DokuTextContext context;
  const std::vector<std::string> fonts = {"tests/fixtures/clip.ttf"};
  TextRequest request;
  request.fontChainId =
      context.registerFontFallbackChain({fonts, fonts, fonts});
  request.pixelSize = 100;
  DokuText renderer(context);
  GlyphAtlasCache cache;
  auto sample = [&](char ch) { return render(renderer, request, cache, ch); };
  auto check = [](bool ok, const char *message) {
    if (!ok)
      throw std::runtime_error(message);
  };
  auto same = [&](const Sample &a, const Sample &b) {
    check(a.glyph.glyph.bearingX == b.glyph.glyph.bearingX &&
              a.glyph.glyph.bearingY == b.glyph.glyph.bearingY &&
              a.glyph.glyph.advance == b.glyph.glyph.advance &&
              a.width() == b.width() && a.height() == b.height() &&
              a.pixels == b.pixels,
          "nested clip differs from equivalent graph");
  };
#ifdef DOKU_TEXT_RASTER_PROBES
  doku_test::atlas::RasterObservation partialOp;
  const auto partial = partialOp.run([&] { return sample('A'); });
  check(partialOp.sample[profile::Stage::LinearPixels].pixels == 15 * 20 &&
            partialOp.sample[profile::Stage::ClipMultiply].pixels == 15 * 20 &&
            partialOp.sample[profile::Stage::ClipMultiply].bytes == 0 &&
            partialOp.sample[profile::Stage::ClipSave].bytes == 0,
        "multiply and shade only the intersection without extra mask buffers");
#else
  const auto partial = sample('A');
#endif
  same(partial, sample('B')); // One rectangle of their exact intersection.
  check(partial.painted() == 15 * 20 && partial.at(25, 30)[3] == 255 &&
            partial.at(39, 49)[3] == 255 &&
            partial.at(25, 30) != partial.at(39, 49),
        "gradient intersection or stride");
  for (char ch : {'C', 'P'}) {
#ifdef DOKU_TEXT_RASTER_PROBES
    doku_test::atlas::RasterObservation op;
    const auto empty = op.run([&] { return sample(ch); });
    using enum profile::Stage;
    check(op.sample[MaskLoad].calls == 2 && op.sample[MaskRender].calls == 2 &&
              op.sample[MaskInit].bytes == 2 * 60 * 60 &&
              op.sample[ClipChildReuse].calls == 1 &&
              op.sample[ClipMultiply].calls == 1 &&
              op.sample[ClipMultiply].pixels == 0 &&
              op.sample[ClipMultiply].bytes == 0 &&
              op.sample[ClipSave].calls == 2 && op.sample[ClipRestore].calls == 2 &&
              op.sample[ClipSave].pixels == 2 * 60 * 60 &&
              op.sample[ClipSave].bytes == 0,
          "disjoint clips must reuse both masks without a copy or allocation");
    if (ch == 'P') {
      check(op.sample[SolidPixels].calls == 1 &&
                op.sample[SolidPixels].pixels == 0,
            "empty solid must be visited without scanning pixels");
    } else {
      check(op.sample[LinearPixels].calls == 1 &&
                op.sample[LinearPixels].pixels == 0,
            "empty gradient must be visited without scanning pixels");
    }
#else
    const auto empty = sample(ch);
#endif
    check(empty.painted() == 0, "disjoint clips leaked coverage");
  }
  const auto sibling = sample('D');
  same(sibling, sample('E'));
  check(sibling.at(12, 12) == Pixel{255, 0, 0, 128} &&
            sibling.at(45, 15) == Pixel{},
        "inner pop did not restore outer clip");
  const auto full = sample('H');
  check(full.painted() == 60 * 60, "root solid did not cover the clip box");
  same(sample('F'), full); // Entire translated outline outside the bitmap.
  same(sample('G'), full); // Empty outline.
  const auto shifted = sample('I');
  same(shifted, sample('J'));
  check(shifted.at(0, 59) == Pixel{255, 0, 0, 255} &&
            shifted.at(24, 40)[3] > 0 && shifted.at(24, 40)[3] < 255 &&
            shifted.at(25, 40) == Pixel{} && shifted.at(0, 22) == Pixel{},
        "negative fractional translation across top and left edges");
  const auto composite = sample('K');
  same(composite, sample('L'));
  check(composite.at(11, 12) == Pixel{255, 0, 0, 255} &&
            composite.at(46, 12) == Pixel{0, 0, 255, 255},
        "clip across composite and sibling");

  request.text = "AM";
  const auto failed = renderer.prepareLine(request, cache);
  check(std::ranges::any_of(failed.diagnostics,
                            [](const Diagnostic &d) {
                              return d.code ==
                                         DiagnosticCode::MissingGlyphCluster &&
                                     d.lineIndex == 0 && d.clusterIndex == 1 &&
                                     d.clusterText == "M";
                            }) &&
            failed.glyphs.size() == 1 &&
            failed.glyphs.front().clusterIndex == 0,
        "invalid paint under disjoint clips must still fail");

  request.pixelSize = 101;
  const auto nested = sample('N'), single = sample('O');
  check(single.width() == nested.width() && single.height() == nested.height(),
        "fractional clip dimensions");
  bool partialEdge = false;
  for (std::size_t i = 0; i < single.pixels.size(); ++i) {
    const int a = single.pixels[i][3];
    partialEdge |= a > 0 && a < 255;
    check(nested.pixels[i][3] == (a * a + 127) / 255,
          "nested antialiased coverage rounding");
  }
  check(partialEdge, "fractional outline needs an antialiased edge");

  // The triangle spans the full mask, with transparent pixels and an AA diagonal.
  request.pixelSize = 100;
  const auto triangle = sample('R'), doubled = sample('Q');
  check(triangle.width() == 60 && triangle.height() == 60 &&
            doubled.width() == 60 && doubled.height() == 60 &&
            triangle.at(0, 0)[3] > 0 && triangle.at(59, 59)[3] > 0 &&
            triangle.at(59, 0)[3] == 0 && triangle.at(0, 59)[3] == 255 &&
            triangle.at(30, 30)[3] > 0 && triangle.at(30, 30)[3] < 255,
        "full mask bounds must include a transparent area and an AA edge");
  for (std::size_t i = 0; i < triangle.pixels.size(); ++i) {
    const int a = triangle.pixels[i][3];
    check(doubled.pixels[i][3] == (a * a + 127) / 255,
          "nested full-bounds clip must multiply edge coverage");
  }
}

} // namespace

int main() try {
  checkMixedRadial();
  checkPaletteReuse();
  checkNestedClips();
  DokuTextContext context;
  const std::vector<std::string> fonts = {"tests/fixtures/colr.ttf"};
  TextRequest request;
  request.fontChainId =
      context.registerFontFallbackChain({fonts, fonts, fonts});
  request.pixelSize = 100;
  DokuText renderer(context);
  GlyphAtlasCache cache;
  std::map<char, Sample> glyphs;
  for (char ch = 'A'; ch <= 'Y'; ++ch) {
    glyphs.emplace(ch, render(renderer, request, cache, ch));
  }

  for (char ch : std::string("defghiZz")) {
    glyphs.emplace(ch, render(renderer, request, cache, ch));
  }
  int failures = 0;
  const auto check = [&](bool ok, const char *name) {
    if (!ok) {
      std::cerr << "FAIL " << name << '\n';
      ++failures;
    }
  };
  const auto pixel = [&](char ch, int x, int y, Pixel expected,
                         int tolerance = 0) {
    const Pixel actual = glyphs.at(ch).at(x, y);
    for (int c = 0; c < 4; ++c) {
      if (std::abs(expected[c] - actual[c]) > tolerance) {
        std::cerr << "FAIL " << ch << " (" << x << "," << y << ") RGBA";
        for (int value : actual) {
          std::cerr << " " << value;
        }
        std::cerr << '\n';
        ++failures;
        break;
      }
    }
  };

  constexpr Pixel RED{255, 0, 0, 255};
  constexpr Pixel BLUE{0, 0, 255, 255};
  const auto &v0 = glyphs.at('A');
  check(v0.glyph.glyph.bearingX == 10 && v0.glyph.glyph.bearingY == 60 &&
            v0.width() == 30 && v0.height() == 40 &&
            v0.glyph.glyph.advance == 70,
        "v0 crop and base advance");
  check(v0.pixels.front() == Pixel{255, 0, 0, 128}, "v0 straight alpha");
  pixel('B', 20, 30, {255, 0, 0, 128});
  check(glyphs.at('C').painted() == 1200, "clipless rectangle area");
  pixel('C', 10, 59, RED);
  pixel('D', 49, 10, RED);
  check(glyphs.at('D').painted() == 1200 &&
            glyphs.at('D').pixels == glyphs.at('E').pixels,
        "equivalent translations");
  pixel('F', 20, 30, BLUE);
  const auto &plain = glyphs.at('G').glyph;
  check(!plain.isColorGlyph && plain.materialKind == MaterialKind::AlphaMask &&
            materialSupportsVertexTint(plain.materialKind),
        "tintable ordinary outline");

  pixel('H', 20, 20, {188, 188, 188, 255}, 1);
  pixel('I', 20, 20, {255, 0, 0, 128}, 1);
  pixel('J', 20, 40, {});
  pixel('J', 20, 20, {255, 255, 255, 255});
  pixel('K', 25, 20, {188, 188, 188, 255}, 1);
  pixel('L', 40, 40, {240, 0, 99, 255}, 1); // 45 degrees: t = 1/8.
  pixel('M', 40, 40, RED);
  pixel('M', 40, 20, BLUE);
  check(glyphs.at('N').painted() == 0, "equal sweep angles with repeat");
  pixel('O', 40, 40, RED);
  pixel('O', 20, 40, BLUE);
  pixel('P', 19, 20, RED);
  pixel('P', 21, 20, BLUE);
  check(glyphs.at('Q').painted() == 0, "zero-length reflected color line");
  const auto &skew = glyphs.at('R');
  const auto &affine = glyphs.at('S');
  check(skew.glyph.glyph.bearingX == -30 && skew.glyph.glyph.bearingY == 90 &&
            skew.painted() >= 2400 && skew.pixels == affine.pixels &&
            skew.glyph.glyph.bearingX == affine.glyph.glyph.bearingX &&
            skew.glyph.glyph.bearingY == affine.glyph.glyph.bearingY,
        "centered skew vs affine");
  pixel('T', 20, 20, {188, 0, 0, 255}, 1);
  check(glyphs.at('U').painted() == 1800,
        "clipless referenced and layered glyphs");
  pixel('U', 49, 10, RED);
  pixel('V', 39, 59, BLUE);
  check(glyphs.at('V').painted() == 1200, "clipless source-in");
  for (char ch : {'W', 'Y'}) {
    bool foundEdge = false;
    for (auto p : glyphs.at(ch).pixels) {
      if (p[3] > 0 && p[3] < 128) {
        foundEdge = true;
        check(p[0] == 255 && p[1] == 0 && p[2] == 0,
              "straight antialiased edge");
        if (p[0] != 255) {
          break;
        }
      }
    }
    check(foundEdge, "antialiasing present");
  }
  pixel('X', 40, 40, {99, 0, 240, 255}, 1);
  for (auto [transform, reference] :
       {std::pair{'d', 'e'}, std::pair{'f', 'g'}}) {
    const auto &a = glyphs.at(transform);
    const auto &b = glyphs.at(reference);
    check(a.painted() > 0 && a.glyph.glyph.bearingX == b.glyph.glyph.bearingX &&
              a.glyph.glyph.bearingY == b.glyph.glyph.bearingY &&
              a.width() == b.width() && a.pixels == b.pixels,
          "centered transform vs affine");
  }
  check(glyphs.at('i').painted() == 1200, "translated referenced ClipBox");
  pixel('i', 0, 69, BLUE);
  pixel('Z', 20, 30, {156, 0, 213, 192}, 1);
  pixel('z', 20, 30, {156, 0, 213, 192}, 1);

  TextRequest small = request;
  small.pixelSize = 13;
  const auto mask = render(renderer, small, cache, 'G');
  const auto partial = [](Pixel p) { return p[3] > 0 && p[3] < 255; };
  const auto coverageInRgba = [](Pixel p) {
    return p[0] == p[3] && p[1] == p[3] && p[2] == p[3];
  };
  const auto partialMask =
      std::count_if(mask.pixels.begin(), mask.pixels.end(), partial);
  const auto maskMismatches =
      std::count_if(mask.pixels.begin(), mask.pixels.end(),
                    [&](Pixel p) { return !coverageInRgba(p); });
  check(mask.glyph.materialKind == MaterialKind::AlphaMask && partialMask > 0 &&
            maskMismatches == 0,
        "cached alpha mask stores coverage in all four channels");

  small.text = "GB";
  const auto layout = renderer.layoutLine(small);
  const auto packed = renderer.buildAtlas(layout, {});
  const auto run = renderer.buildDrawRun(layout, packed);
  const auto staticMask = readSample(run.glyphs.at(0), packed.pages);
  check(staticMask.pixels == mask.pixels &&
            std::all_of(staticMask.pixels.begin(), staticMask.pixels.end(),
                        coverageInRgba),
        "standalone atlas stores the same alpha mask");
  const auto staticColor = readSample(run.glyphs.at(1), packed.pages);
  check(staticColor.at(2, 4) == Pixel{255, 0, 0, 128},
        "standalone atlas preserves straight color beside the mask");

  TextRequest fractional = request;
  fractional.pixelSize = 101;
  const auto direct = render(renderer, fractional, cache, 'h');
  const auto reference = render(renderer, fractional, cache, 'j');
  const auto partialClip =
      std::count_if(direct.pixels.begin(), direct.pixels.end(), partial);
  // The box spans [10.1, 40.4] x [20.2, 60.6]. Its bottom-right pixel
  // covers 0.4 x 0.8 of the pixel area, before FreeType's 26.6 rounding.
  const Pixel corner = direct.at(40, 20);
  check(direct.width() == 31 && direct.height() == 41 && partialClip == 140 &&
            direct.at(20, 30) == BLUE && corner[0] == 0 && corner[1] == 0 &&
            corner[2] == 255 && std::abs(corner[3] - 82) <= 2,
        "fractional root ClipBox coverage");
  check(
      direct.glyph.glyph.bearingX == reference.glyph.glyph.bearingX &&
          direct.glyph.glyph.bearingY == reference.glyph.glyph.bearingY &&
          direct.width() == reference.width() &&
          direct.height() == reference.height() &&
          direct.pixels == reference.pixels,
      "root and identity-referenced ClipBox have identical placement and RGBA");
  for (char ch : {'k', 'l'}) {
    check(render(renderer, fractional, cache, ch).pixels == direct.pixels,
          "opaque blue over red receives ClipBox coverage once");
  }
  std::cout << "G at 13px: partial=" << partialMask
            << " RGBA mismatches=" << maskMismatches
            << "; h at 101px: partial=" << partialClip
            << " corner alpha (direct/reference)=" << direct.at(40, 20)[3]
            << "/" << reference.at(40, 20)[3] << '\n';

  request.paletteIndex =
      1; // Usable on dark backgrounds: default foreground is white.
  const ForegroundColor translucentRed{255, 0, 0, 128};
  const ForegroundColor translucentBlue{0, 0, 255, 128};
  request.foregroundColor = translucentRed;
  const auto v0Red = render(renderer, request, cache, 'a');
  const auto v1Red = render(renderer, request, cache, 'b');
  check(v0Red.at(20, 30) == Pixel{255, 0, 0, 128} && v0Red.at(50, 30) == BLUE,
        "v0 foreground and fixed CPAL color");
  check(v1Red.at(20, 30) == Pixel{255, 0, 0, 64} && v1Red.at(50, 30) == BLUE,
        "v1 foreground times paint alpha and fixed CPAL color");
  check(render(renderer, request, cache, 'c').at(20, 20) ==
            Pixel{255, 0, 0, 32},
        "foreground color stop alpha and interpolation");

  // The foreground triangle covers part of the same translucent red rectangle.
  request.foregroundColor = ForegroundColor{0, 0, 255, 255};
  const auto overlap = render(renderer, request, cache, 'p');
  check(overlap.at(20, 30) == Pixel{156, 0, 213, 192} &&
            overlap.at(38, 57) == Pixel{255, 0, 0, 128} &&
            std::any_of(overlap.pixels.begin(), overlap.pixels.end(), [](Pixel p) {
              return p[1] == 0 && p[2] > 0 && p[3] > 128 && p[3] < 192;
            }), "layered Solid direct store, overlap and antialiased boundary");
  request.foregroundColor = translucentRed;
  check(render(renderer, request, cache, 'p').at(20, 30) == Pixel{255, 0, 0, 160},
        "layered Solid same RGB with changed foreground");
  request.foregroundColor = translucentBlue;
  const auto v1Blue = render(renderer, request, cache, 'b');
  check(v1Blue.at(20, 30) == Pixel{0, 0, 255, 64} &&
            v1Blue.glyph.handle.value != v1Red.glyph.handle.value,
        "cache color identity");
  request.foregroundColor = translucentRed;
  const auto redAgain = render(renderer, request, cache, 'b');
  check(redAgain.glyph.handle.value == v1Red.glyph.handle.value &&
            redAgain.pixels == v1Red.pixels,
        "revisit foreground");
  request.foregroundColor->at(3) = 64;
  const auto lessRed = render(renderer, request, cache, 'b');
  check(lessRed.at(20, 30) == Pixel{255, 0, 0, 32} &&
            lessRed.glyph.handle.value != v1Red.glyph.handle.value,
        "cache alpha identity");
  request.foregroundColor = ForegroundColor{0, 0, 0, 255};
  const auto explicitBlack = render(renderer, request, cache, 'b');
  request.foregroundColor.reset();
  const auto defaultWhite = render(renderer, request, cache, 'b');
  check(explicitBlack.at(20, 30) == Pixel{0, 0, 0, 128} &&
            defaultWhite.at(20, 30) == Pixel{255, 255, 255, 128} &&
            explicitBlack.glyph.handle.value != defaultWhite.glyph.handle.value,
        "explicit black then palette default");

  TextLayoutContext low;
  low.fontChainId = request.fontChainId;
  low.pixelSize = request.pixelSize;
  low.paletteIndex = request.paletteIndex;
  low.foregroundColor = translucentBlue;
  const auto draw = renderer.buildDrawRun(renderer.layoutLine(low, "b"), cache);
  check(readSample(draw.glyphs.at(0), cache.pages()).pixels == v1Blue.pixels,
        "low-level layout foreground");

  TextSystem system;
  TextAtlasOptions options;
  options.fontChainId = system.registerFontFallbackChain({fonts, fonts, fonts});
  options.pixelSize = request.pixelSize;
  options.paletteIndex = request.paletteIndex;
  options.foregroundColor = translucentRed;
  auto atlas = system.createAtlas(options);
  request.fontChainId = options.fontChainId;
  request.foregroundColor = translucentRed;
  request.text = "b";
  auto plan = system.buildTextAtlasAppendPlan(atlas, request);
  check(plan.candidates.size() == 1 && plan.diagnostics.empty(),
        "matching append plan");
  TextSeedRequest seed;
  seed.texts = {"b"};
  check(system.seedAtlas(atlas, seed).insertedGlyphCount == 1,
        "seed with foreground");
  check(system.probeText(atlas, request).allGlyphsAvailable,
        "probe seeded foreground");
  const auto seeded = system.prepareLine(atlas, "b");
  check(readSample(seeded.drawRun.glyphs.at(0), atlas.pages()).pixels ==
            v1Red.pixels,
        "dynamic atlas foreground");
  const auto revision = atlas.atlasTextureRevision();
  request.foregroundColor.reset();
  const auto hasError = [](const auto &result, DiagnosticCode code) {
    return std::any_of(result.diagnostics.begin(), result.diagnostics.end(),
                       [=](const auto &d) {
                         return d.code == code &&
                                d.severity == DiagnosticSeverity::Error;
                       });
  };
  const auto mismatch = DiagnosticCode::CompatibilityConstraintViolation;
  check(
      hasError(system.prepareLine(atlas, request), mismatch) &&
          hasError(system.prepareText(atlas, request), mismatch) &&
          hasError(system.probeText(atlas, request), mismatch) &&
          hasError(system.buildTextAtlasAppendPlan(atlas, request), mismatch) &&
          atlas.atlasTextureRevision() == revision &&
          atlas.entries().size() == 1,
      "reject mismatched dynamic requests before append");

  TextAtlasBakeRequest bake;
  bake.fontChainId = options.fontChainId;
  bake.pixelSize = options.pixelSize;
  bake.paletteIndex = options.paletteIndex;
  bake.seedTexts = {"b"};
  bake.foregroundColor = translucentBlue;
  const auto bakedBlue = system.bakeTextAtlas(bake);
  bake.foregroundColor = translucentRed;
  const auto bakedRed = system.bakeTextAtlas(bake);
  request.foregroundColor = translucentRed;
  const auto bakedLine = system.layoutTextLine(bakedRed, request);
  check(readSample(bakedLine.drawRun.glyphs.at(0), bakedRed.pages()).pixels ==
                v1Red.pixels &&
            bakedBlue.revision() != bakedRed.revision(),
        "baked foreground and revision");
  check(hasError(system.layoutTextLine(bakedBlue, request),
                 DiagnosticCode::BakedAtlasMismatch) &&
            hasError(system.layoutTextParagraph(bakedBlue, request),
                     DiagnosticCode::BakedAtlasMismatch),
        "reject mismatched baked requests");
  request.foregroundColor = translucentBlue;
  const auto blueLine = system.layoutTextLine(bakedBlue, request);
  check(readSample(blueLine.drawRun.glyphs.at(0), bakedBlue.pages()).pixels ==
            v1Blue.pixels,
        "second baked foreground");

  return failures == 0 ? 0 : 1;
} catch (const std::exception &e) {
  std::cerr << "ColrAtlas: " << e.what() << '\n';
  return 1;
}
