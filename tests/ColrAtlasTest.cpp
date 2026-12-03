#include <DokuText/DokuText.hpp>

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

} // namespace

int main() {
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
}
