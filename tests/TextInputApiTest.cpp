#include <DokuText/DokuText.hpp>

#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

#include "TestUtils.hpp"

namespace {

void require(bool condition, const char *message) {
  if (!condition) {
    std::cerr << message << '\n';
    std::exit(1);
  }
}

doku::text::TextAtlas makeAtlas(doku::text::TextSystem &textSystem) {
  doku::text::FontFallbackChain chain;
  chain.textFonts = {
      "fonts/Moralerspace_v2.0.0/MoralerspaceKrypton-Regular.ttf",
  };
  chain.emojiFonts = {
      "fonts/Noto_Color_Emoji/NotoColorEmoji-Regular.ttf",
  };
  chain.symbolFonts = {
      "fonts/Moralerspace_v2.0.0/MoralerspaceKrypton-Regular.ttf",
  };
  const doku::text::FontChainId fontChainId =
      textSystem.registerFontFallbackChain(chain);

  doku::text::TextAtlasOptions options;
  options.fontChainId = fontChainId;
  options.pixelSize = 96;
  options.atlasContext.pageWidth = 1024;
  options.atlasContext.pageHeight = 1024;
  options.atlasContext.padding = 2;
  return textSystem.createAtlas(options);
}

void requireOffsets(const doku::text::PreparedTextLine &line,
                    const std::vector<std::size_t> &expected) {
  const std::span<const doku::text::TextCaretBoundary> boundaries =
      doku::text::caretBoundaries(line);
  require(boundaries.size() == expected.size(),
          "unexpected caret boundary count");
  for (std::size_t index = 0; index < expected.size(); ++index) {
    require(boundaries[index].byteOffset == expected[index],
            "unexpected caret byte offset");
  }
}

void requireMonotonicCaretX(const doku::text::PreparedTextLine &line) {
  const std::span<const doku::text::TextCaretBoundary> boundaries =
      doku::text::caretBoundaries(line);
  for (std::size_t index = 1; index < boundaries.size(); ++index) {
    require(boundaries[index - 1U].x <= boundaries[index].x,
            "caret x must be monotonic");
  }
}

} // namespace

int main() {
  doku_test::skipIfTestFontsMissing();

  std::cout << "[test] text input caret/hit-test api\n";

  doku::text::TextSystem textSystem;
  doku::text::TextAtlas atlas = makeAtlas(textSystem);

  const doku::text::PreparedTextLine ascii =
      textSystem.prepareLine(atlas, "abc");
  requireOffsets(ascii, {0U, 1U, 2U, 3U});
  requireMonotonicCaretX(ascii);
  require(doku::text::hitTestTextLine(ascii, -100.0F).byteOffset == 0U,
          "left hit-test should clamp to start");
  require(doku::text::hitTestTextLine(ascii, 100000.0F).byteOffset == 3U,
          "right hit-test should clamp to end");
  require(doku::text::caretXForByteOffset(ascii, 0U) <
              doku::text::caretXForByteOffset(ascii, 1U),
          "ASCII caret x should increase");

  const doku::text::PreparedTextLine japanese =
      textSystem.prepareLine(atlas, "祇園");
  requireOffsets(japanese, {0U, 3U, 6U});
  requireMonotonicCaretX(japanese);
  require(doku::text::caretForByteOffset(japanese, 1U).byteOffset == 0U,
          "Japanese internal byte offset should clamp to valid boundary");
  require(doku::text::hitTestTextLine(japanese, -100.0F).byteOffset == 0U,
          "Japanese hit-test start clamp failed");
  require(doku::text::hitTestTextLine(japanese, 100000.0F).byteOffset == 6U,
          "Japanese hit-test end clamp failed");

  const doku::text::PreparedTextLine mixed =
      textSystem.prepareLine(atlas, "A祇B");
  requireOffsets(mixed, {0U, 1U, 4U, 5U});
  requireMonotonicCaretX(mixed);

  const doku::text::PreparedTextLine emoji =
      textSystem.prepareLine(atlas, "A🍣B");
  requireOffsets(emoji, {0U, 1U, 5U, 6U});
  requireMonotonicCaretX(emoji);
  require(doku::text::caretForByteOffset(emoji, 2U).byteOffset == 1U,
          "emoji internal byte offset should clamp before cluster");
  const auto emojiBoundaries = doku::text::caretBoundaries(emoji);
  const float emojiLeft = emojiBoundaries[1].x;
  const float emojiRight = emojiBoundaries[2].x;
  require(doku::text::hitTestTextLine(
              emoji, emojiLeft + (emojiRight - emojiLeft) * 0.25F)
                  .byteOffset == 1U,
          "emoji hit-test before midpoint should return leading boundary");
  require(doku::text::hitTestTextLine(
              emoji, emojiLeft + (emojiRight - emojiLeft) * 0.75F)
                  .byteOffset == 5U,
          "emoji hit-test after midpoint should return trailing boundary");

  const doku::text::PreparedTextLine zwj =
      textSystem.prepareLine(atlas, "👨‍👩‍👧");
  requireOffsets(zwj, {0U, 18U});

  const doku::text::PreparedTextLine combining =
      textSystem.prepareLine(atlas, "e\xCC\x81");
  requireOffsets(combining, {0U, 3U});
  require(doku::text::caretForByteOffset(combining, 1U).byteOffset == 0U,
          "combining mark exposed an internal edit boundary");

  const auto missing =
      textSystem.prepareLine(atlas, "A\xF4\x8F\xBF\xBE\xF4\x8F\xBF\xBF" "B");
  requireOffsets(missing, {0U, 1U, 5U, 9U, 10U});
  requireMonotonicCaretX(missing);

  const char *inter = "fonts/Inter/Inter-VariableFont_opsz,wght.ttf";
  if (std::filesystem::exists(inter)) {
    doku::text::FontFallbackChain interChain;
    interChain.textFonts = {inter};
    doku::text::TextAtlasOptions interOptions;
    interOptions.fontChainId = textSystem.registerFontFallbackChain(interChain);
    interOptions.pixelSize = 96;
    auto interAtlas = textSystem.createAtlas(interOptions);
    const auto kerned = textSystem.prepareLine(interAtlas, "AV");
    const auto a = textSystem.prepareLine(interAtlas, "A");
    const auto v = textSystem.prepareLine(interAtlas, "V");
    require(kerned.layout.metrics.lineWidth <
                a.layout.metrics.lineWidth + v.layout.metrics.lineWidth,
            "contextual shaping did not apply Latin kerning");
    const auto ligature = textSystem.prepareLine(interAtlas, "office");
    requireOffsets(ligature, {0U, 1U, 2U, 3U, 4U, 5U, 6U});
  }

#ifdef _WIN32
  if (const char *windows = std::getenv("WINDIR")) {
    const auto font = std::filesystem::path(windows) / "Fonts" / "arial.ttf";
    if (std::filesystem::exists(font)) {
      doku::text::FontFallbackChain bidiChain;
      bidiChain.textFonts = {font.string()};
      doku::text::TextAtlasOptions bidiOptions;
      bidiOptions.fontChainId = textSystem.registerFontFallbackChain(bidiChain);
      bidiOptions.pixelSize = 48;
      auto bidiAtlas = textSystem.createAtlas(bidiOptions);
      if (std::filesystem::exists(inter)) {
        doku::text::DokuTextContext context;
        doku::text::DokuText renderer(context);
        doku::text::TextLayoutContext request;
        request.fallbackChain.textFonts = {inter, font.string()};
        const auto mixedFonts = renderer.shapeLine(request, "\xD7\x90(");
        const auto mirrored = renderer.shapeLine(request, ")");
        require(mixedFonts.clusters.size() == 2 &&
                    mixedFonts.clusters[0].fontPath == font.string() &&
                    mixedFonts.clusters[1].fontPath == inter,
                "RTL regression did not split parentheses into a separate font run");
        require(mixedFonts.clusters[1].glyphs.size() == 1 &&
                    mirrored.clusters.size() == 1 &&
                    mirrored.clusters[0].glyphs.size() == 1 &&
                    mixedFonts.clusters[1].glyphs[0].glyphId ==
                        mirrored.clusters[0].glyphs[0].glyphId,
                "isolated RTL parenthesis did not use its mirrored glyph");
      }
      const auto hebrew = textSystem.prepareLine(bidiAtlas, "\xD7\x90\xD7\x91\xD7\x92");
      requireOffsets(hebrew, {6U, 4U, 2U, 0U});
      requireMonotonicCaretX(hebrew);
      const auto bidi = textSystem.prepareLine(
          bidiAtlas, "ABC \xD7\x90\xD7\x91\xD7\x92 DEF");
      requireMonotonicCaretX(bidi);
      unsigned offsetFour = 0;
      float left = -1.0F, right = -1.0F;
      for (const auto &boundary : doku::text::caretBoundaries(bidi)) {
        if (boundary.byteOffset == 4U) {
          if (offsetFour++ == 0) left = boundary.x;
          else right = boundary.x;
        }
      }
      require(offsetFour == 2 && left < right,
              "mixed direction lost the two visual positions of a split caret");
      require(doku::text::selectionRectsForByteRange(bidi, 2U, 8U).size() == 2,
              "logical selection across an RTL boundary must be disjoint");
      const auto arabic = textSystem.prepareLine(
          bidiAtlas, "\xD8\xB3\xD9\x84\xD8\xA7\xD9\x85");
      const auto isolated = textSystem.prepareLine(bidiAtlas, "\xD8\xB3");
      require(!isolated.layout.glyphs.empty() && !arabic.layout.glyphs.empty() &&
                  arabic.layout.glyphs.back().glyphId !=
                      isolated.layout.glyphs.back().glyphId,
              "Arabic shaping did not apply a contextual form");
      const auto hangulFont = std::filesystem::path(windows) / "Fonts" / "malgun.ttf";
      if (std::filesystem::exists(hangulFont)) {
        bidiChain.textFonts = {hangulFont.string()};
        bidiOptions.fontChainId = textSystem.registerFontFallbackChain(bidiChain);
        auto hangulAtlas = textSystem.createAtlas(bidiOptions);
        const auto jamo = textSystem.prepareLine(
            hangulAtlas, "\xE1\x84\x92\xE1\x85\xA1\xE1\x86\xAB");
        requireOffsets(jamo, {0U, 9U});
        doku::text::DokuTextContext context;
        doku::text::DokuText renderer(context);
        doku::text::TextLayoutContext request;
        request.fallbackChain = bidiChain;
        const auto shaped = renderer.shapeLine(
            request, "\xE1\x84\x92\xE1\x85\xA1\xE1\x86\xAB");
        require(shaped.clusters.size() == 1U &&
                    shaped.clusters.front().glyphs.size() == 1U,
                "decomposed Hangul did not shape into a single syllable glyph");
      }
    }
  }
#endif

  bool rejectedOverlong = false;
  try {
    (void)textSystem.prepareLine(atlas, "A\xc1\x81Z");
  } catch (const std::runtime_error &) {
    rejectedOverlong = true;
  }
  require(rejectedOverlong, "overlong UTF-8 must be rejected before layout");

  const doku::text::PreparedTextLine empty = textSystem.prepareLine(atlas, "");
  require(doku::text::caretBoundaries(empty).size() >= 1U,
          "empty line should expose one caret boundary");
  require(doku::text::caretBoundaries(empty)[0].byteOffset == 0U,
          "empty caret byte offset should be zero");
  require(doku::text::caretBoundaries(empty)[0].x == 0.0F,
          "empty caret x should be zero");
  require(doku::text::hitTestTextLine(empty, 50.0F).byteOffset == 0U,
          "empty hit-test should return zero");

  const std::vector<doku::text::TextSelectionRect> selection =
      doku::text::selectionRectsForByteRange(ascii, 1U, 3U);
  require(selection.size() == 1U, "ASCII selection should return one rect");
  require(selection.front().width > 0.0F, "selection width should be positive");
  require(std::fabs(selection.front().x -
                    doku::text::caretXForByteOffset(ascii, 1U)) < 0.001F,
          "selection x should match begin caret");
  require(std::fabs(selection.front().x + selection.front().width -
                    doku::text::caretXForByteOffset(ascii, 3U)) < 0.001F,
          "selection right should match end caret");

  return 0;
}
