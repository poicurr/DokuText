#include <DokuText/DokuText.hpp>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>

namespace {
using namespace doku::text;
std::ofstream output;
template <class... T> void fields(const T &...values) {
  ((output << values << ' '), ...);
  output << '\n';
}
void image(const BitmapImage &bitmap) {
  fields(bitmap.width, bitmap.height, bitmap.rgba.size());
  output.write(reinterpret_cast<const char *>(bitmap.rgba.data()),
               bitmap.rgba.size());
}
void rect(const auto &r) { fields(r.minX, r.minY, r.maxX, r.maxY); }
void glyphs(const auto &glyphList) {
  fields(glyphList.size());
  for (auto &glyph : glyphList) {
    fields(glyph.handle.value, glyph.glyphId, glyph.lineIndex,
           glyph.clusterIndex, glyph.glyphIndexInCluster, glyph.isColorGlyph,
           glyph.fallbackApplied, glyph.glyph.bearingX, glyph.glyph.bearingY,
           glyph.glyph.advance, std::quoted(glyph.glyph.fontPath));
    for (auto codePoint : glyph.glyph.codePoints)
      fields(codePoint);
    image(glyph.glyph.image);
    if constexpr (requires { glyph.penX; })
      fields(glyph.penX, glyph.penY);
    else {
      fields(glyph.originX, glyph.originY, glyph.atlasPage,
             glyph.atlasPageHandle.value, static_cast<int>(glyph.materialKind),
             static_cast<int>(glyph.blendHint),
             static_cast<int>(glyph.samplerKind));
      rect(glyph.atlasRect);
      rect(glyph.uvRect);
    }
  }
}
void diagnostics(const auto &items) {
  fields(items.size());
  for (auto &d : items) {
    fields(static_cast<int>(d.code), static_cast<int>(d.severity), d.lineIndex,
           d.clusterIndex, std::quoted(d.message), std::quoted(d.clusterText),
           std::quoted(d.fontPath));
    for (auto codePoint : d.codePoints)
      fields(codePoint);
  }
}
void atlas(const TextAtlas &a) {
  fields(a.glyphSetRevision(), a.atlasTextureRevision(), a.pages().size(),
         a.entries().size());
  for (auto &p : a.pages()) {
    fields(p.handle.value);
    image(p.image);
  }
  for (auto &e : a.entries()) {
    fields(e.handle.value, e.glyphId, e.lineIndex, e.clusterIndex,
           e.glyphIndexInCluster, e.glyphIndex, e.pageIndex, e.pageHandle.value,
           e.isColorGlyph, static_cast<int>(e.materialKind),
           static_cast<int>(e.samplerKind), static_cast<int>(e.blendHint));
    rect(e.pixelRect);
    rect(e.uvRect);
  }
}
void capture(const std::filesystem::path &directory, const std::string &name,
             const std::string &font, const std::string &first,
             const std::string &second, unsigned pixelSize,
             std::optional<ForegroundColor> foreground = std::nullopt) {
  if (!std::filesystem::is_regular_file(font))
    throw std::runtime_error(font);
  auto file = directory / (name + "-" + std::to_string(pixelSize) + ".bin");
  output.open(file, std::ios::binary);
  output.exceptions(std::ios::failbit | std::ios::badbit);
  output << std::hexfloat;
  FontFallbackChain chain{{font}, {font}, {font}};
  DokuTextContext context;
  DokuText renderer(context);
  TextLayoutContext layout;
  layout.fontChainId = context.registerFontFallbackChain(chain);
  layout.pixelSize = pixelSize;
  layout.foregroundColor = foreground;
  auto shape = renderer.shapeLine(layout, first + second);
  auto raster = renderer.rasterizeLine(layout, shape);
  glyphs(raster.glyphs);
  diagnostics(raster.diagnostics);
  TextSystem system;
  TextRequest request;
  request.fontChainId = system.registerFontFallbackChain(chain);
  request.pixelSize = pixelSize;
  request.foregroundColor = foreground;
  TextAtlasOptions options;
  options.fontChainId = request.fontChainId;
  options.pixelSize = pixelSize;
  options.foregroundColor = foreground;
  for (bool paragraph : {false, true}) {
    auto textAtlas = system.createAtlas(options);
    request.text = first + (paragraph ? "\n" : "") + second;
    auto record = [&](const auto &prepared) {
      glyphs(prepared.layout.glyphs);
      glyphs(prepared.drawRun.glyphs);
      diagnostics(prepared.diagnostics);
      diagnostics(prepared.layout.diagnostics);
      diagnostics(prepared.drawRun.diagnostics);
      diagnostics(prepared.atlasUpdate.diagnostics);
      fields(prepared.atlasUpdate.updatedEntries.size(),
             prepared.atlasUploadPlan.size(), prepared.missingGlyphs.size());
      atlas(textAtlas);
    };
    if (paragraph)
      record(system.prepareText(textAtlas, request));
    else
      record(system.prepareLine(textAtlas, request));
    if (textAtlas.entries().empty())
      throw std::runtime_error("no entries");
  }
  output.close();
}
} // namespace

int main(int argc, char **argv) try {
  const bool radial = argc == 3 && std::string_view(argv[2]) == "--radial";
  const bool clusters = argc == 3 && std::string_view(argv[2]) == "--clusters";
  const bool solid = argc == 3 && std::string_view(argv[2]) == "--solid";
  if (argc != 2 && !radial && !clusters && !solid)
    throw std::runtime_error(
        "Usage from the repository root: dokutext-parity OUTPUT_DIR [--radial|--clusters|--solid]");
  std::filesystem::create_directories(argv[1]);
  if (solid) {
    for (const ForegroundColor fg : {ForegroundColor{255, 0, 0, 128},
                                     ForegroundColor{19, 0, 137, 255},
                                     ForegroundColor{19, 87, 137, 0}})
      capture(argv[1], "solid-" + std::to_string(fg[3]), "tests/fixtures/colr.ttf",
              "pzh", "pWb", 101, fg);
    return 0;
  }
  if (clusters) {
    for (unsigned px : {32U, 128U}) {
      capture(argv[1], "positioned", "tests/fixtures/plan.ttf", "PA\u20e3", "P ", px);
      capture(argv[1], "coverage", "tests/fixtures/colr.ttf", "GB", "WY", px);
    }
    return 0;
  }
  if (radial) {
    for (unsigned px : {32U, 101U, 128U})
      for (std::uint8_t alpha : {255, 254, 128, 0})
        capture(argv[1], "radial-" + std::to_string(alpha), "tests/fixtures/colr.ttf",
                "mn", "o", px, ForegroundColor{231, 79, 24, alpha});
    return 0;
  }
  for (unsigned pixelSize : {32U, 100U, 101U, 128U}) {
    capture(argv[1], "clip", "tests/fixtures/clip.ttf", "ABCDEFGH", "IJKLMNOP",
            pixelSize);
    capture(argv[1], "colr", "tests/fixtures/colr.ttf", "ABCDEFGHIJKLMNOPQRST",
            "UVWXYZabcdefghijklz", pixelSize);
    if (pixelSize == 32 || pixelSize == 128) {
      capture(argv[1], "mixed", "tests/fixtures/colr.ttf", "GABH", "JLTU",
              pixelSize);
      capture(argv[1], "repeat", "tests/fixtures/colr.ttf", "LLLL", "LLLL",
              pixelSize);
      capture(argv[1], "inter", "fonts/Inter/static/Inter_18pt-Regular.ttf",
              "Doku", "Text", pixelSize);
      capture(argv[1], "noto",
              "fonts/Noto_Color_Emoji/NotoColorEmoji-Regular.ttf", "😀🌈",
              "🍎🚀", pixelSize);
    }
  }
  return 0;
} catch (const std::exception &error) {
  std::cerr << error.what() << '\n';
  return 1;
}
