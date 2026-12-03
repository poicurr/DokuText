#include "AtlasTestChecks.hpp"

#include <iostream>
#include <utility>

namespace {
using namespace doku::text;
using namespace doku_test::atlas;

auto draw(DokuText &renderer, const TextLineLayout &layout, auto &cache) {
  return renderer.buildDrawRun(layout, cache);
}

auto draw(DokuText &renderer, const MultiLineLayout &layout, auto &cache) {
  return renderer.buildDrawText(layout, cache);
}

void glyphsEqual(const auto &actual, const auto &expected) {
  check(std::ranges::equal(actual, expected, {}, placed, placed),
        "glyph placement, metrics or atlas coordinates");
  for (std::size_t i = 0; i < actual.size(); ++i) {
    check(actual[i].glyph.image.rgba == expected[i].glyph.image.rgba &&
              actual[i].samplerKind == expected[i].samplerKind &&
              actual[i].blendHint == expected[i].blendHint,
          "draw glyph pixels or material");
  }
}

void checkSnapshot(const MultiLineDrawRun &run, const auto &pages,
                   const auto &entries) {
  check(run.atlases.size() == 1, "one owning paragraph snapshot");
  pagesEqual(run.atlases.front().pages, pages);
  entriesEqual(run.atlases.front().entries, entries);
}

// Compare one mutation against a public update followed by a read-only draw.
auto compare(DokuText &renderer, const auto &layout, TextAtlas &actual,
             TextAtlas &reference, std::size_t added, std::size_t newPages) {
  const auto revision = actual.glyphSetRevision();
  const auto textureRevision = actual.atlasTextureRevision();
  const auto size = actual.entries().size();
  RasterObservation op;
  auto update = op.run([&] { return reference.cache().ensureGlyphs(layout); });
  check(update.newPages.size() == newPages &&
            update.updatedEntries.size() == added,
        "public update counts");
#ifdef DOKU_TEXT_RASTER_PROBES
  using enum profile::Stage;
  const auto &page = actual.options().atlasContext;
  check(op.sample[PageUpdateCopy].calls == newPages &&
            op.sample[PageUpdateCopy].bytes ==
                newPages * page.pageWidth * page.pageHeight * 4,
        "public update page copies");
#endif
  for (const auto &p : update.newPages) {
    const auto info = reference.pageInfo(p.handle);
    const auto &live = reference.pages().at(info.pageIndex).image;
    check(p.image.width == live.width && p.image.height == live.height &&
              p.image.rgba.size() == 4ULL * live.width * live.height &&
              std::ranges::all_of(p.image.rgba, [](auto v) { return v == 0; }),
          "public update owns the pre-blit page");
    check(p.handle.value == info.page.value &&
              p.image.rgba.data() != live.rgba.data() &&
              std::ranges::any_of(live.rgba, [](auto v) { return v != 0; }),
          "live page contains rendered fixture pixels");
  }
  auto expected = draw(renderer, layout, std::as_const(reference.cache()));
  auto result = op.run([&] { return draw(renderer, layout, actual.cache()); });
#ifdef DOKU_TEXT_RASTER_PROBES
  check(op.sample[PageUpdateCopy].calls == 0 &&
            op.sample[PageUpdateCopy].bytes == 0 &&
            op.sample[PageInit].calls == newPages &&
            op.sample[AtlasCopy].calls == added,
        "mutable draw update copies or atlas work");
#endif
  check(actual.entries().size() == size + added &&
            actual.glyphSetRevision() == revision + (added > 0) &&
            actual.atlasTextureRevision() == textureRevision + (added > 0) &&
            actual.glyphSetRevision() == reference.glyphSetRevision() &&
            actual.atlasTextureRevision() == reference.atlasTextureRevision(),
        "cache entry count or revisions");
  pagesEqual(actual.pages(), reference.pages());
  entriesEqual(actual.entries(), reference.entries());
  glyphsEqual(result.glyphs, expected.glyphs);
  expected.diagnostics.insert(expected.diagnostics.end(),
                              update.diagnostics.begin(),
                              update.diagnostics.end());
  diagnosticsEqual(result.diagnostics, expected.diagnostics);
  check(result.diagnosticsSummary.atlasOverflowCount ==
            expected.diagnosticsSummary.atlasOverflowCount +
                update.diagnosticsSummary.atlasOverflowCount,
        "atlas overflow summary");
  if constexpr (requires { result.atlases; }) {
    checkSnapshot(result, reference.pages(), reference.entries());
    check(result.lineOriginsY == expected.lineOriginsY &&
              result.lines.size() == expected.lines.size(),
          "paragraph line placement");
    for (std::size_t i = 0; i < result.lines.size(); ++i) {
      glyphsEqual(result.lines[i].glyphs, expected.lines[i].glyphs);
      diagnosticsEqual(result.lines[i].diagnostics,
                       expected.lines[i].diagnostics);
    }
  }
  return result;
}

void checkRepack(const GlyphAtlasCacheUpdate &update, const TextAtlas &atlas) {
  pagesEqual(update.newPages, atlas.pages());
  entriesEqual(update.updatedEntries, atlas.entries());
  for (const auto &p : update.newPages)
    check(std::ranges::any_of(p.image.rgba, [](auto v) { return v != 0; }),
          "repack returns completed pages");
}

void snapshotLifetime(DokuText &renderer, const TextLayoutContext &context,
                      const TextAtlasOptions &options) {
  TextAtlas actual(options), reference(options);
  const auto first = renderer.layoutText(context, "G\nA");
  compare(renderer, first, actual, reference, 2, 2);
  const auto next = renderer.layoutText(context, "B\nH");
  const auto snapshot = compare(renderer, next, actual, reference, 2, 0);
  const auto pages = reference.pages();
  const auto entries = reference.entries();
  check(entries.size() == 4 && snapshot.glyphs.size() == 2,
        "snapshot includes pre-existing entries outside this request");
  compare(renderer, next, actual, reference, 0, 0);
  compare(renderer, renderer.layoutText(context, "L"), actual, reference, 1, 0);
  checkSnapshot(snapshot, pages, entries);
  const auto evicted = actual.cache().evict({first.glyphs.front().handle});
  check(evicted.evictedHandles.size() == 1 && actual.entries().size() == 4 &&
            !actual.containsGlyph(first.glyphs.front().handle),
        "eviction took effect");
  checkRepack(evicted, actual);
  checkSnapshot(snapshot, pages, entries);
  const auto textureRevision = actual.atlasTextureRevision();
  const auto compacted = actual.cache().compact();
  check(actual.atlasTextureRevision() > textureRevision,
        "compaction took effect");
  checkRepack(compacted, actual);
  checkSnapshot(snapshot, pages, entries);
}

void tooLarge(DokuText &renderer, const auto &layout, std::size_t lastLine,
              TextAtlasOptions options) {
  options.atlasContext = {2, 2, 1};
  TextAtlas actual(options), reference(options);
  auto run = compare(renderer, layout, actual, reference, 0, 0);
  for (auto code : {DiagnosticCode::AtlasEntryMissing,
                    DiagnosticCode::AtlasGlyphTooLarge}) {
    auto matches = [&](const Diagnostic &d) { return d.code == code; };
    check(std::ranges::count_if(run.diagnostics, matches) ==
              layout.glyphs.size(),
          "each unplaceable glyph has both diagnostics");
    auto atLastCluster = [&](const Diagnostic &d) {
      return matches(d) && d.lineIndex == lastLine && d.clusterIndex == 1 &&
             d.clusterText == "B" &&
             d.codePoints == std::vector<std::uint32_t>{'B'};
    };
    check(std::ranges::any_of(run.diagnostics, atLastCluster),
          "unplaceable glyph line, cluster and text");
  }
}
} // namespace

int main() try {
  DokuTextContext fonts;
  const std::string fixture = "tests/fixtures/colr.ttf";
  TextLayoutContext context;
  context.fontChainId =
      fonts.registerFontFallbackChain({{fixture}, {fixture}, {fixture}});
  context.pixelSize = 32;
  DokuText renderer(fonts);
  TextAtlasOptions options;
  options.fontChainId = context.fontChainId;
  options.pixelSize = context.pixelSize;
  options.atlasContext = {128, 128, 1};
  TextAtlas actual(options), reference(options);
  compare(renderer, renderer.layoutLine(context, "GA"), actual, reference, 2,
          2);
  const auto line = renderer.layoutLine(context, "BH");
  compare(renderer, line, actual, reference, 2, 0);
  compare(renderer, line, actual, reference, 0, 0);
  snapshotLifetime(renderer, context, options);
  tooLarge(renderer, renderer.layoutLine(context, "AB"), 0, options);
  tooLarge(renderer, renderer.layoutText(context, "G\nAB"), 1, options);
  context.pixelSize = 128;
  options.pixelSize = context.pixelSize;
  options.atlasContext = {1024, 1024, 1};
  TextAtlas mixed(options), mixedReference(options);
  const auto paragraph = renderer.layoutText(context, "GABH\nJLTU");
  const auto run = compare(renderer, paragraph, mixed, mixedReference, 8, 2);
  const auto &snapshot = run.atlases.front();
  check(snapshot.pages.size() == 2 && snapshot.entries.size() == 8 &&
            snapshot.pages[0].image.rgba.size() == 4 * 1024 * 1024 &&
            snapshot.pages[1].image.rgba.size() == 4 * 1024 * 1024,
        "mixed paragraph owns 8 MiB of page pixels and all eight entries");
  return 0;
} catch (const std::exception &e) {
  std::cerr << "LowLevelAtlasUpdate: " << e.what() << '\n';
  return 1;
}
