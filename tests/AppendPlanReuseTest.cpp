#include "core/RasterProfile.hpp"
#include <DokuText/DokuText.hpp>

#include <algorithm>
#include <iostream>
#include <stdexcept>
#include <tuple>

namespace {
using namespace doku::text;

void check(bool ok, const char *message) {
  if (!ok)
    throw std::runtime_error(message);
}

struct Observation {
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

  void work(unsigned draws, unsigned reused, unsigned duplicates = 0) {
#ifdef DOKU_TEXT_RASTER_PROBES
    using enum profile::Stage;
    check(sample[SingleGlyph].calls == draws, "actual glyph draws");
    check(sample[PlanReuse].calls == reused, "planned cluster reuse");
    check(sample[PendingReuse].calls == duplicates, "in-call pending reuse");
#endif
  }

  void retained(unsigned count, std::size_t bytes, bool limit = false) {
#ifdef DOKU_TEXT_RASTER_PROBES
    using enum profile::Stage;
    check(sample[PlanRetained].calls == count &&
              sample[PlanRetained].bytes == bytes,
          "retained cluster payloads");
    check(sample[PlanLimit].calls == unsigned(limit), "retention limit");
#endif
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

void uploadsEqual(const auto &a, const auto &b) {
  check(a.size() == b.size(), "upload plan count");
  for (std::size_t i = 0; i < a.size(); ++i) {
    const auto &x = a[i], &y = b[i];
    check(x.pageHandle.value == y.pageHandle.value &&
              x.pageIndex == y.pageIndex && x.isNewPage == y.isNewPage &&
              std::ranges::equal(x.dirtyRects, y.dirtyRects, {}, rect<Rect>,
                                 rect<Rect>),
          "upload page or dirty rectangles");
  }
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

void updatesEqual(const GlyphAtlasCacheUpdate &a,
                  const GlyphAtlasCacheUpdate &b) {
  entriesEqual(a.updatedEntries, b.updatedEntries);
  pagesEqual(a.newPages, b.newPages);
  auto key = [](const GlyphAtlasDirtyRect &d) {
    return std::tuple{d.pageHandle.value, rect(d.pixelRect)};
  };
  check(std::ranges::equal(a.dirtyRects, b.dirtyRects, {}, key, key),
        "dirty rectangles");
  diagnosticsEqual(a.diagnostics, b.diagnostics);
}

void atlasesEqual(const TextAtlas &a, const TextAtlas &b) {
  pagesEqual(a.pages(), b.pages());
  entriesEqual(a.entries(), b.entries());
  updatesEqual(a.lastUpdate(), b.lastUpdate());
  uploadsEqual(a.lastUploadPlan(), b.lastUploadPlan());
  check(a.glyphSetRevision() == b.glyphSetRevision() &&
            a.atlasTextureRevision() == b.atlasTextureRevision(),
        "atlas revisions");
}

void resultsEqual(const auto &a, const auto &b) {
  auto placed = [](const PositionedGlyph &g) {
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
  };
  auto submitted = [](const PositionedDrawGlyph &g) {
    return std::tuple{
        g.handle.value,          g.advanceX,    g.bearingX, g.bearingY,
        g.atlasPageHandle.value, g.lineIndex,   g.visible,  g.materialKind,
        rect(g.pixelRect),       rect(g.uvRect)};
  };
  check(std::ranges::equal(a.layout.glyphs, b.layout.glyphs, {}, placed,
                           placed) &&
            std::ranges::equal(a.drawRun.glyphs, b.drawRun.glyphs, {}, placed,
                               placed) &&
            std::ranges::equal(a.submission.glyphs, b.submission.glyphs, {},
                               submitted, submitted),
        "placement, metrics or material");
  check(a.missingGlyphs == b.missingGlyphs &&
            a.glyphSetRevision == b.glyphSetRevision &&
            a.atlasTextureRevision == b.atlasTextureRevision,
        "missing glyphs or revisions");
  diagnosticsEqual(a.diagnostics, b.diagnostics);
  diagnosticsEqual(a.submission.diagnostics, b.submission.diagnostics);
  updatesEqual(a.atlasUpdate, b.atlasUpdate);
  uploadsEqual(a.atlasUploadPlan, b.atlasUploadPlan);
}

TextAtlasOptions options(const TextRequest &r) {
  TextAtlasOptions o;
  o.fontChainId = r.fontChainId;
  o.pixelSize = r.pixelSize;
  o.paletteIndex = r.paletteIndex;
  o.foregroundColor = r.foregroundColor;
  return o;
}

TextRequest request(TextSystem &system, const std::string &font) {
  TextRequest r;
  r.fontChainId = system.registerFontFallbackChain({{font}, {font}, {font}});
  r.pixelSize = 32;
  r.verifyMetrics = true;
  return r;
}

std::size_t imageBytes(const Rect &r) {
  return 4ULL * (r.maxX - r.minX) * (r.maxY - r.minY);
}

// A direct append is an independent oracle for successful candidates, their
// insertion order, material classification, and exact packed payload sizes.
void planMatchesAppend(const TextAtlasAppendPlan &plan, const auto &direct) {
  const auto &entries = direct.atlasUpdate.updatedEntries;
  check(plan.estimatedGlyphCount == entries.size() &&
            plan.candidates.size() == entries.size(),
        "plan candidate count");
  unsigned colors = 0;
  std::size_t bytes = 0;
  for (std::size_t i = 0; i < entries.size(); ++i) {
    const auto &e = entries[i];
    const auto &c = plan.candidates[i];
    check(c.handle.value == e.handle.value && c.glyphId == e.glyphId &&
              c.isColorGlyph == e.isColorGlyph &&
              c.materialKind == e.materialKind,
          "plan candidate order or material");
    colors += e.isColorGlyph;
    bytes += imageBytes(e.pixelRect);
  }
  check(plan.estimatedColorGlyphCount == colors &&
            plan.estimatedUploadBytes == bytes,
        "plan color count or exact byte size");
}

template <bool Paragraph>
auto prepare(TextSystem &s, TextAtlas &a, const TextRequest &r) {
  if constexpr (Paragraph)
    return s.prepareText(a, r);
  else
    return s.prepareLine(a, r);
}

template <bool Paragraph>
void compare(TextSystem &s, const TextRequest &r, unsigned reused,
             unsigned draws, unsigned duplicates, bool limit = false) {
  auto reference = s.createAtlas(options(r)),
       target = s.createAtlas(options(r));
  auto direct = prepare<Paragraph>(s, reference, r);
  Observation op;
  auto plan = op.run([&] { return s.buildTextAtlasAppendPlan(target, r); });
  check(!plan.budgetExceeded && plan.diagnostics.empty(), "unlimited plan");
  planMatchesAppend(plan, direct);
  if (!limit)
    op.retained(reused, plan.estimatedUploadBytes);
  else {
#ifdef DOKU_TEXT_RASTER_PROBES
    check(op.sample[profile::Stage::PlanLimit].calls == 1 &&
              op.sample[profile::Stage::PlanRetained].calls == reused &&
              op.sample[profile::Stage::PlanRetained].bytes + r.text.size() <=
                  1024 * 1024,
          "partial retention");
#endif
  }
  atlasesEqual(target, s.createAtlas(options(r)));
  auto planned = op.run([&] { return prepare<Paragraph>(s, target, r); });
  op.work(draws, reused, duplicates);
  resultsEqual(planned, direct);
  atlasesEqual(target, reference);
}

void budgets(TextSystem &s, TextRequest r) {
  r.text = "GAB";
  auto reference = s.createAtlas(options(r));
  const auto direct = s.prepareLine(reference, r);
  const auto bytes = imageBytes(direct.layout.glyphs[0].atlasRect) +
                     imageBytes(direct.layout.glyphs[1].atlasRect) +
                     imageBytes(direct.layout.glyphs[2].atlasRect);
  for (auto budget :
       {TextAtlasAppendBudget{}, TextAtlasAppendBudget{3, 2, bytes},
        TextAtlasAppendBudget{2, 0, 0}, TextAtlasAppendBudget{0, 1, 0},
        TextAtlasAppendBudget{0, 0, bytes - 1}}) {
    auto target = s.createAtlas(options(r));
    (void)s.buildTextAtlasAppendPlan(
        target, r); // An early rejection must replace this plan.
    Observation op;
    auto p =
        op.run([&] { return s.buildTextAtlasAppendPlan(target, r, budget); });
    bool early = budget.maxGlyphs == 2 || budget.maxColorGlyphs == 1;
    bool rejected = early || budget.maxAtlasUploadBytes == bytes - 1;
    check(p.budgetExceeded == rejected &&
              p.estimatedUploadBytes == (early ? 0 : bytes) &&
              p.estimatedGlyphCount == 3 && p.estimatedColorGlyphCount == 2,
          "budget boundaries");
    for (std::size_t i = 0; i < 3; ++i)
      check(p.candidates.at(i).handle.value ==
                direct.atlasUpdate.updatedEntries[i].handle.value,
            "budget candidate order");
    op.work(early ? 0 : 3, 0);
    op.retained(rejected ? 0 : 3, rejected ? 0 : bytes);
    auto prepared = op.run([&] { return s.prepareLine(target, r); });
    op.work(rejected ? 3 : 0, rejected ? 0 : 3);
    resultsEqual(prepared, direct);
  }
}

void requestChanges(TextSystem &s, TextRequest r) {
  r.text = "bcb";
  r.foregroundColor = ForegroundColor{9, 100, 40, 128};
  auto mismatch = [&](const TextRequest &changed) {
    auto previous = s.createAtlas(options(r));
    auto target = s.createAtlas(options(changed)),
         reference = s.createAtlas(options(changed));
    auto direct = s.prepareLine(reference, changed);
    (void)s.buildTextAtlasAppendPlan(previous, r);
    Observation op;
    auto result = op.run([&] { return s.prepareLine(target, changed); });
    op.work(2, 0, 1);
    resultsEqual(result, direct);
    atlasesEqual(target, reference);
    (void)op.run([&] { return s.prepareLine(previous, r); });
    op.work(2, 0, 1);
  };
  auto changed = r;
  changed.foregroundColor->at(0)++;
  mismatch(changed);
  changed = r;
  changed.foregroundColor->at(3)++;
  mismatch(changed);
  changed = r;
  changed.foregroundColor.reset();
  mismatch(changed);
  changed = r;
  changed.pixelSize++;
  mismatch(changed);
  changed = r;
  changed.paletteIndex = 1;
  mismatch(changed);
  changed = r;
  changed.text = "cbc";
  mismatch(changed);
  changed = r;
  changed.verifyMetrics = false;
  mismatch(changed);
  changed = r;
  changed.layoutOptions.wrappingWidth = 100;
  mismatch(changed);
  changed = r;
  changed.fontChainId = request(s, "tests/fixtures/colr.ttf").fontChainId;
  mismatch(changed);
}

void lifetime(TextSystem &s, TextRequest r) {
  r.text = "GAB";
  auto atlas = s.createAtlas(options(r));
  Observation op;
  (void)s.buildTextAtlasAppendPlan(atlas, r);
  auto probe = op.run([&] { return s.probeText(atlas, r); });
  check(probe.missingGlyphCount == 3, "read-only probe");
  op.work(0, 0);
  TextPrepareOptions readOnly;
  readOnly.allowGlyphAppend = false;
  auto ro = op.run([&] { return s.prepareText(atlas, r, readOnly); });
  op.work(0, 0);
  check(ro.atlasUpdate.updatedEntries.empty() && ro.atlasUploadPlan.empty() &&
            atlas.pages().empty(),
        "read-only prepare");
  // An independent producer inserts one glyph after planning.
  TextSystem other;
  auto first = request(other, "tests/fixtures/colr.ttf");
  first.text = "G";
  auto reference = s.createAtlas(options(r));
  (void)other.prepareLine(reference, first);
  (void)other.prepareLine(atlas, first);
  auto result = op.run([&] { return s.prepareText(atlas, r); });
  op.work(0, 2);
#ifdef DOKU_TEXT_RASTER_PROBES
  check(op.sample[profile::Stage::AtlasHit].calls == 1, "atlas hit priority");
#endif
  // Preparing on a fresh atlas cannot resurrect the consumed payloads.
  auto empty = s.createAtlas(options(r));
  (void)op.run([&] { return s.prepareLine(empty, r); });
  op.work(3, 0);
  auto direct = s.prepareText(reference, r);
  resultsEqual(result, direct);
  atlasesEqual(atlas, reference);
  auto hitPlan = op.run([&] { return s.buildTextAtlasAppendPlan(atlas, r); });
  op.work(0, 0);
  op.retained(0, 0);
  atlasesEqual(
      atlas, reference); // Even the previous nonempty updates survive planning.
  planMatchesAppend(hitPlan, s.prepareLine(reference, r));
  auto newer = s.createAtlas(options(r));
  auto replacement = r;
  replacement.text = "AB";
  (void)s.buildTextAtlasAppendPlan(newer, r);
  (void)s.buildTextAtlasAppendPlan(newer, replacement);
  (void)op.run([&] { return s.prepareLine(newer, replacement); });
  op.work(0, 2);
  newer = s.createAtlas(options(r));
  (void)s.buildTextAtlasAppendPlan(newer, r);
  (void)s.buildTextAtlasAppendPlan(atlas,
                                   r); // All hits, replaces previous plan.
  auto hit = op.run([&] { return s.prepareLine(atlas, r); });
  op.work(0, 0);
  check(hit.atlasUpdate.updatedEntries.empty() && hit.atlasUploadPlan.empty(),
        "registered prepare");
  (void)op.run([&] { return s.prepareLine(newer, r); });
  op.work(3, 0);
}

void otherAppendOperations(TextSystem &s, TextRequest r) {
  r.text = "GAB";
  auto target = s.createAtlas(options(r));
  auto other = s.createAtlas(options(r));
  Observation op;
  (void)s.buildTextAtlasAppendPlan(target, r);
  TextSeedRequest seed;
  seed.texts = {"G"};
  (void)s.seedAtlas(other, seed);
  (void)op.run([&] { return s.prepareLine(target, r); });
  op.work(3, 0);

  auto empty = s.createAtlas(options(r));
  (void)s.buildTextAtlasAppendPlan(empty, r);
  TextAtlasBakeRequest bake;
  bake.fontChainId = r.fontChainId;
  bake.pixelSize = r.pixelSize;
  bake.seedTexts = {"A"};
  (void)s.bakeTextAtlas(bake);
  (void)op.run([&] { return s.prepareText(empty, r); });
  op.work(3, 0);
}

void failureAndTransparent(TextSystem &s) {
  auto r = request(s, "tests/fixtures/plan.ttf");
  r.text = "!A\u20e3 !\n!!";
  auto a = s.createAtlas(options(r)), b = s.createAtlas(options(r));
  auto direct = s.prepareText(a, r);
  Observation op;
  auto p = op.run([&] { return s.buildTextAtlasAppendPlan(b, r); });
  planMatchesAppend(p, direct);
  check(p.candidates.size() == 2 && !p.budgetExceeded &&
            !direct.missingGlyphs.empty(),
        "failed candidate");
  op.work(4, 0); // Base + positioned mark, blank outline, unbounded COLRv1.
  op.retained(2, p.estimatedUploadBytes);
  auto result = op.run([&] { return s.prepareText(b, r); });
  op.work(1, 2,
          3); // Retry the failed cluster and preserve all repeat diagnostics.
  resultsEqual(result, direct);
  atlasesEqual(a, b);
  const auto &mark = result.layout.glyphs.at(0);
  const auto &blank = result.drawRun.glyphs.at(1);
  check(mark.glyph.image.height > 10 && blank.glyph.image.width == 1 &&
            blank.glyph.image.height == 1,
        "positioned cluster and blank placeholder");
  const auto &image = b.pages().at(blank.atlasPage).image;
  check(image.rgba.at(
            4ULL * (blank.atlasRect.minY * image.width + blank.atlasRect.minX) +
            3) == 0,
        "transparent 1x1");
  bool lastFailure = false;
  for (const auto &d : result.layout.diagnostics) {
    if (d.code == DiagnosticCode::MissingGlyphCluster && d.clusterText == "!" &&
        d.lineIndex == 1 && d.clusterIndex == 1)
      lastFailure = true;
  }
  check(lastFailure, "current failure position");
}
} // namespace

int main() try {
  TextSystem system;
  auto r = request(system, "tests/fixtures/colr.ttf");
  r.text = "GABHJLTU";
  compare<false>(system, r, 8, 0, 0);
  r.text = "LLLLLLLL";
  compare<false>(system, r, 1, 0, 7);
  r.text = "GLG\nLTNQ";
  compare<true>(system, r, 5, 0, 2); // N and Q paint transparent images.
  budgets(system, r);
  requestChanges(system, r);
  lifetime(system, r);
  otherAppendOperations(system, r);
  r.text = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklz";
  compare<false>(system, r, 32, 7, 0, true);
  r.pixelSize = 650;
  r.text = "HLG";
  compare<false>(system, r, 2, 1, 0, true);
  failureAndTransparent(system);
  return 0;
} catch (const std::exception &e) {
  std::cerr << "AppendPlanReuse: " << e.what() << '\n';
  return 1;
}
