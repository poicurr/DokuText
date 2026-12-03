#include "core/RasterProfile.hpp"
#include <DokuText/DokuText.hpp>
#include <ft2build.h>
#include FT_FREETYPE_H
#include <hb.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <iomanip>
#include <iostream>
#include <map>
#include <stdexcept>
#include <string>
#include <tuple>
#include <vector>

namespace {
using namespace doku::text;
using Clock = std::chrono::steady_clock;
using Count = std::uint64_t;

struct Input {
  std::string font, first, second;
  unsigned clusters, ordinary, v0, v1;
  unsigned unique() const { return ordinary + v0 + v1; }
};

struct Sample {
  Count ns{};
  // -1 means that the API does not produce this kind of result.
  int added = -1, pages = -1, uploads = -1;
#ifdef DOKU_TEXT_RASTER_PROBES
  profile::Sample probes;
#endif
};

void require(bool condition, const std::string &message) {
  if (!condition)
    throw std::runtime_error(message);
}

void checkDiagnostics(const std::vector<Diagnostic> &diagnostics) {
  for (const auto &d : diagnostics) {
    require(d.severity == DiagnosticSeverity::Info, d.message);
  }
}

template <class F> auto measure(Sample &s, F call) {
#ifdef DOKU_TEXT_RASTER_PROBES
  s.probes.glyphs.reserve(16); // The largest fixed input has eight glyphs.
  profile::active = &s.probes;
  struct Reset {
    ~Reset() { profile::active = nullptr; }
  } reset;
#endif
  auto begin = Clock::now();
  auto result = call();
  auto end = Clock::now();
  s.ns =
      std::chrono::duration_cast<std::chrono::nanoseconds>(end - begin).count();
  return result;
}

void checkWork(const Sample &s, const Input &input, bool draws, bool cold) {
#ifdef DOKU_TEXT_RASTER_PROBES
  using enum profile::Stage;
  auto calls = [&](profile::Stage stage) {
    return s.probes.metrics[static_cast<std::size_t>(stage)].calls;
  };
  require(calls(FaceInit) == unsigned(cold) &&
              calls(SingleGlyph) == (draws ? input.unique() : 0) &&
              calls(Ordinary) == (draws ? input.ordinary : 0) &&
              calls(ColrV0) == (draws ? input.v0 : 0) &&
              calls(ColrV1) == (draws ? input.v1 : 0) &&
              calls(EmbeddedBitmap) == 0,
          "unexpected face initialization or actual glyph path");
#endif
}

void checkGlyphs(const auto &result, const Input &input) {
  checkDiagnostics(result.diagnostics);
  require(result.glyphs.size() == input.clusters, "missing output cluster");
  for (const auto &g : result.glyphs) {
    require(g.glyphId && g.glyph.fontPath == input.font &&
                g.glyph.image.width > 0 && g.glyph.image.height > 0,
            "wrong font or empty glyph");
  }
}

void checkPrepared(const auto &result, const Input &input, bool registered,
                   Sample &s) {
  checkDiagnostics(result.diagnostics);
  checkGlyphs(result.layout, input);
  require(result.missingGlyphs.empty() &&
              result.submission.glyphs.size() == input.clusters,
          "incomplete submission");
  for (const auto &g : result.submission.glyphs) {
    require(g.atlasPage >= 0 && g.visible, "unpacked glyph");
  }
  s.added = static_cast<int>(result.atlasUpdate.updatedEntries.size());
  s.pages = static_cast<int>(result.atlasUpdate.newPages.size());
  for (const auto &page : result.atlasUpdate.newPages)
    require(page.image.rgba.empty(), "high-level update copied page pixels");
  s.uploads = static_cast<int>(result.atlasUploadPlan.size());
  require(s.added == (registered ? 0 : input.unique()) &&
              (registered == (s.uploads == 0)) &&
              (registered == (s.pages == 0)),
          "unexpected atlas update");
}

constexpr int WARMUPS = 3;
Count quantile(std::vector<Count> values, unsigned percent) {
  std::sort(values.begin(), values.end());
  return values[(values.size() - 1) * percent / 100];
}

using GlyphKey = std::tuple<std::string, unsigned, unsigned>;
using SlowGlyphs = std::map<GlyphKey, std::vector<Count>>;

bool g_emitSamples = false;
#ifdef DOKU_TEXT_RASTER_PROBES
bool g_emitStageSamples = false;
#endif

struct Results {
  const Input &input;
  unsigned px;
  bool paragraph;
  int repeats;
  std::map<std::pair<std::string, std::string>, std::vector<Sample>> series;

  void add(std::string api, std::string state, int iteration, Sample s) {
    if (iteration >= 0)
      series[{api, state}].push_back(std::move(s));
  }
  void print(SlowGlyphs &slow) const {
    const std::string shown =
        input.first + (paragraph ? "\\n" : "") + input.second;
    for (const auto &[key, samples] : series) {
      const auto &[api, state] = key;
      require(samples.size() == static_cast<std::size_t>(repeats),
              "sample count");
      const auto &s = samples.front();
      std::vector<Count> times;
      for (const auto &sample : samples) {
        require(sample.added == s.added && sample.pages == s.pages &&
                    sample.uploads == s.uploads,
                "unstable atlas work");
        times.push_back(sample.ns);
      }
      std::cout << "{\"api\":" << std::quoted(api)
                << ",\"state\":" << std::quoted(state)
                << ",\"font\":" << std::quoted(input.font) << ",\"input\":\""
                << shown << "\",\"px\":" << px << ",\"n\":" << repeats
                << ",\"palette\":0,\"foreground\":null,\"ns_p10_p50_p90\":["
                << quantile(times, 10) << ',' << quantile(times, 50) << ','
                << quantile(times, 90) << "],\"added\":" << s.added
                << ",\"pages\":" << s.pages
                << ",\"upload_plans\":" << s.uploads;
#ifdef DOKU_TEXT_RASTER_PROBES
      std::cout << ",\"stages\":{";
      bool comma = false;
      for (std::size_t i = 0; i < s.probes.metrics.size(); ++i) {
        const auto &m = s.probes.metrics[i];
        std::vector<Count> totals;
        for (const auto &sample : samples) {
          const auto &v = sample.probes.metrics[i];
          require(v.calls == m.calls && v.bytes == m.bytes &&
                      v.pixels == m.pixels,
                  "unstable stage work");
          totals.push_back(v.ns);
        }
        if (!m.calls && !m.bytes && !m.pixels)
          continue;
        if (comma)
          std::cout << ',';
        comma = true;
        std::cout << std::quoted(profile::names[i]) << ":[" << m.calls << ','
                  << quantile(totals, 50) << ',' << m.pixels << ',' << m.bytes
                  << ',' << m.maxWidth << ',' << m.maxHeight;
        if (g_emitStageSamples) {
          std::cout << ",[";
          for (std::size_t j = 0; j < totals.size(); ++j)
            std::cout << (j ? "," : "") << totals[j];
          std::cout << ']';
        }
        std::cout << ']';
      }
      std::cout << '}';
      if (api == "DokuText::rasterizeLine") {
        for (const auto &sample : samples)
          for (const auto &g : sample.probes.glyphs)
            slow[{input.font, px, g.id}].push_back(g.ns);
      }
#endif
      if (g_emitSamples) {
        std::cout << ",\"ns_samples\":[";
        for (std::size_t j = 0; j < times.size(); ++j)
          std::cout << (j ? "," : "") << times[j];
        std::cout << ']';
      }
      std::cout << "}\n";
    }
  }
};

FontFallbackChain chain(const Input &i) {
  return {{i.font}, {i.font}, {i.font}};
}

template <bool Paragraph>
auto prepare(TextSystem &system, TextAtlas &atlas, const TextRequest &request) {
  if constexpr (Paragraph)
    return system.prepareText(atlas, request);
  else
    return system.prepareLine(atlas, request);
}

enum class PrepareState { Empty, Registered, AfterPlan };

void checkPrepareWork(const Sample &s, const Input &input, PrepareState state,
                      bool cold = false) {
  checkWork(s, input, state == PrepareState::Empty, cold);
#ifdef DOKU_TEXT_RASTER_PROBES
  using enum profile::Stage;
  auto count = [&](profile::Stage stage) {
    return s.probes.metrics[static_cast<std::size_t>(stage)].calls;
  };
  const bool hit = state == PrepareState::Registered;
  const bool planned = state == PrepareState::AfterPlan;
  require(count(AtlasHit) == (hit ? input.clusters : 0) &&
              count(PlanReuse) == (planned ? input.unique() : 0) &&
              count(PendingReuse) ==
                  (hit ? 0 : input.clusters - input.unique()) &&
              count(ClusterInit) == 0 && count(ClusterBlit) == 0 &&
              count(ClusterCopy) == (hit || planned ? 0 : input.unique()) &&
              count(ClusterNormalize) == count(ClusterCopy),
          "unexpected atlas, planned image, or cluster composition work");
#endif
}

template <bool Paragraph> void runSystem(Results &r, TextRequest request, bool directOnly) {
  const auto &input = r.input;
  const char *api =
      Paragraph ? "TextSystem::prepareText" : "TextSystem::prepareLine";
  auto options = [&](FontChainId id) {
    TextAtlasOptions o;
    o.fontChainId = id;
    o.pixelSize = request.pixelSize;
    return o;
  };
  // Every cold sample creates a fresh system. Context construction and chain
  // registration are setup; lazy face creation is inside the first prepare.
  for (int i = 0; !directOnly && i < r.repeats; ++i) {
    TextSystem fresh;
    request.fontChainId = fresh.registerFontFallbackChain(chain(input));
    auto atlas = fresh.createAtlas(options(request.fontChainId));
    Sample s;
    auto result =
        measure(s, [&] { return prepare<Paragraph>(fresh, atlas, request); });
    checkPrepared(result, input, false, s);
    checkPrepareWork(s, input, PrepareState::Empty, true);
    r.add(api, "first", i, std::move(s));
  }
  TextSystem system;
  request.fontChainId = system.registerFontFallbackChain(chain(input));
  auto o = options(request.fontChainId);
  auto registered = system.createAtlas(o);
  Sample seed;
  checkPrepared(prepare<Paragraph>(system, registered, request), input, false,
                seed);

  for (int i = -WARMUPS; i < r.repeats; ++i) {
    auto run = [&](TextAtlas &atlas, PrepareState state) {
      Sample s;
      auto result = measure(
          s, [&] { return prepare<Paragraph>(system, atlas, request); });
      checkPrepared(result, input, state == PrepareState::Registered, s);
      checkPrepareWork(s, input, state);
      return s;
    };
    {
      auto empty = system.createAtlas(o);
      r.add(api, "empty", i, run(empty, PrepareState::Empty));
    }
    if (directOnly)
      continue;
    r.add(api, "registered", i, run(registered, PrepareState::Registered));
    auto planned = system.createAtlas(o);
    Sample plan;
    auto estimate = measure(plan, [&] {
      return system.buildTextAtlasAppendPlan(planned, request);
    });
    checkDiagnostics(estimate.diagnostics);
    require(estimate.estimatedGlyphCount == input.unique() &&
                estimate.estimatedUploadBytes > 0 && planned.pages().empty(),
            "incomplete or mutating plan");
    checkWork(plan, input, true, false);
    plan.added = plan.pages = 0;
    auto afterPlan = run(planned, PrepareState::AfterPlan);
#ifdef DOKU_TEXT_RASTER_PROBES
    const auto &held = plan.probes[profile::Stage::PlanRetained];
    require(held.calls == input.unique() &&
                held.bytes == estimate.estimatedUploadBytes &&
                plan.probes[profile::Stage::PlanLimit].calls == 0 &&
                afterPlan.probes[profile::Stage::PlanReuse].bytes == held.bytes,
            "plan handoff volume");
#endif
    Sample pair = afterPlan;
    pair.ns += plan.ns;
#ifdef DOKU_TEXT_RASTER_PROBES
    for (std::size_t j = 0; j < pair.probes.metrics.size(); ++j) {
      auto &m = pair.probes.metrics[j];
      const auto &p = plan.probes.metrics[j];
      m.calls += p.calls;
      m.ns += p.ns;
      m.pixels += p.pixels;
      m.bytes += p.bytes;
      m.maxWidth = std::max(m.maxWidth, p.maxWidth);
      m.maxHeight = std::max(m.maxHeight, p.maxHeight);
    }
#endif
    r.add(api, "after-plan", i, std::move(afterPlan));
    r.add("TextSystem::buildTextAtlasAppendPlan", "empty", i, std::move(plan));
    r.add(std::string("TextSystem::buildTextAtlasAppendPlan+") + api, "pair", i,
          std::move(pair));
  }
}

template <bool Paragraph> void runLow(Results &r, TextRequest request, bool directOnly) {
  DokuTextContext context;
  DokuText renderer(context);
  request.fontChainId = context.registerFontFallbackChain(chain(r.input));
  TextLayoutContext layout;
  layout.fontChainId = request.fontChainId;
  layout.pixelSize = request.pixelSize;
  auto shape = [&] {
    if constexpr (Paragraph)
      return renderer.shapeText(layout, request.text);
    else
      return renderer.shapeLine(layout, request.text);
  }();
  checkDiagnostics(shape.diagnostics);
  auto prepareLow = [&](GlyphAtlasCache &cache) {
    if constexpr (Paragraph)
      return renderer.prepareText(request, cache);
    else
      return renderer.prepareLine(request, cache);
  };
  GlyphAtlasCache registered;
  checkGlyphs(prepareLow(registered), r.input);
  for (int i = -WARMUPS; i < r.repeats; ++i) {
    {
      Sample s;
      auto raster = measure(s, [&] {
        if constexpr (Paragraph)
          return renderer.rasterizeText(layout, shape);
        else
          return renderer.rasterizeLine(layout, shape);
      });
      checkGlyphs(raster, r.input);
      for (const auto &g : raster.glyphs) {
        const auto &image = g.glyph.image;
        require(image.rgba.size() == 4ULL * image.width * image.height,
                "incomplete raster image");
        if (i == -WARMUPS) {
          bool painted = false;
          for (std::size_t a = 3; a < image.rgba.size() && !painted; a += 4)
            painted = image.rgba[a] != 0;
          require(painted, "unpainted output");
        }
      }
      checkWork(s, r.input, true, false);
      r.add(Paragraph ? "DokuText::rasterizeText" : "DokuText::rasterizeLine",
            "shaped", i, std::move(s));
    }
    if (directOnly)
      continue;
    for (bool hit : {false, true}) {
      GlyphAtlasCache empty;
      auto &atlas = hit ? registered : empty;
      auto entries = atlas.entries().size();
      auto pages = atlas.pages().size();
      Sample s;
      auto result = measure(s, [&] { return prepareLow(atlas); });
      checkGlyphs(result, r.input);
      for (const auto &g : result.glyphs)
        require(g.atlasPage >= 0, "missing atlas entry");
      s.added = static_cast<int>(atlas.entries().size() - entries);
      s.pages = static_cast<int>(atlas.pages().size() - pages);
      require(s.added == (hit ? 0 : r.input.unique()), "low-level atlas count");
#ifdef DOKU_TEXT_RASTER_PROBES
      using enum profile::Stage;
      require(s.probes[PageUpdateCopy].calls == 0 &&
                  s.probes[PageUpdateCopy].bytes == 0,
              "low-level prepare copied update page pixels");
      require(s.probes[PageInit].calls == static_cast<Count>(s.pages) &&
                  s.probes[AtlasCopy].calls == static_cast<Count>(s.added),
              "low-level page initialization or glyph transfer count");
      Count snapshotBytes = 0;
      if constexpr (Paragraph) {
        for (const auto &page : atlas.pages())
          snapshotBytes += page.image.rgba.size();
      }
      require(s.probes[Snapshot].calls == (Paragraph ? 1 : 0) &&
                  s.probes[Snapshot].bytes == snapshotBytes,
              "low-level snapshot page bytes");
#endif
      checkWork(s, r.input, true, false);
      r.add(Paragraph ? "DokuText::prepareText" : "DokuText::prepareLine",
            hit ? "registered" : "empty", i, std::move(s));
    }
  }
}

template <bool Paragraph>
void run(const Input &input, unsigned px, int repeats, SlowGlyphs &slow,
         bool directOnly = false) {
  TextRequest request;
  request.text = input.first + (Paragraph ? "\n" : "") + input.second;
  request.pixelSize = px;
  Results results{input, px, Paragraph, repeats};
  runSystem<Paragraph>(results, request, directOnly);
  if (!directOnly || !Paragraph)
    runLow<Paragraph>(results, request, directOnly);
  results.print(slow);
}

void gradientControls(const std::string &font, int repeats, SlowGlyphs &slow) {
  DokuTextContext context;
  DokuText renderer(context);
  TextLayoutContext layout;
  layout.fontChainId =
      context.registerFontFallbackChain({{font}, {font}, {font}});
  layout.pixelSize = 128;
  for (char ch : std::string("HPJKLO")) {
    Input input{font, std::string(1, ch), "", 1, 0, 0, 1};
    const auto shape = renderer.shapeLine(layout, input.first);
    Results r{input, 128, false, repeats};
    for (int i = -WARMUPS; i < repeats; ++i) {
      Sample s;
      const auto result =
          measure(s, [&] { return renderer.rasterizeLine(layout, shape); });
      checkGlyphs(result, input);
      checkWork(s, input, true, false);
      r.add("DokuText::rasterizeLine", "gradient-control", i, std::move(s));
    }
    r.print(slow);
  }
}

} // namespace

int main(int argc, char **argv) try {
  if (argc != 4 && argc != 5)
    throw std::runtime_error("Usage from repository root: DokuTextRasterBench "
                             "repetitions source-commit cpu-model [--samples|--stage-samples|--samples-32|--first-radial-32|--first-radial-128]");
  const int repeats = std::stoi(argv[1]);
  require(repeats >= 3 && repeats % 2 == 1, "use an odd sample count >= 3");
  FT_Library library{};
  require(FT_Init_FreeType(&library) == 0, "FreeType init");
  int major, minor, patch;
  FT_Library_Version(library, &major, &minor, &patch);
  FT_Done_FreeType(library);
#ifdef DOKU_TEXT_RASTER_PROBES
  constexpr bool probes = true;
#else
  constexpr bool probes = false;
#endif
  std::cout << "{\"commit\":" << std::quoted(argv[2])
            << ",\"cpu\":" << std::quoted(argv[3]) << ",\"compiler\":\""
            << DOKU_BENCH_COMPILER << "\",\"config\":\"" << DOKU_BENCH_CONFIG
            << "\",\"freetype\":\"" << major << '.' << minor << '.' << patch
            << "\",\"harfbuzz\":\"" << hb_version_string()
            << "\",\"probes\":" << std::boolalpha << probes
            << ",\"warmups\":" << WARMUPS << "}\n";
  const std::string fixture = "tests/fixtures/colr.ttf";
  const Input inputs[] = {
      {fixture, "GABH", "JLTU", 8, 1, 1, 6},
      {fixture, "LLLL", "LLLL", 8, 0, 0, 1},
      {"fonts/Inter/static/Inter_18pt-Regular.ttf", "Doku", "Text", 8, 8, 0, 0},
      {"fonts/Noto_Color_Emoji/NotoColorEmoji-Regular.ttf", "😀🌈", "🍎🚀", 4,
       0, 0, 4},
  };
  if (argc == 5) {
    const std::string mode = argv[4];
#ifdef DOKU_TEXT_RASTER_PROBES
    if (mode == "--clip-depth") {
      g_emitSamples = g_emitStageSamples = true;
      SlowGlyphs slow;
      const Input depth{"tests/fixtures/clip.ttf", "A", "F", 2, 0, 0, 2};
      for (unsigned px : {32U, 128U})
        run<false>(depth, px, repeats, slow, true);
      return 0;
    }
#endif
    if (mode == "--solid-noto" || mode == "--solid-apis") {
      g_emitSamples = true;
      SlowGlyphs slow;
      for (const auto &input : inputs) {
        if (mode == "--solid-noto" && input.font != inputs[3].font)
          continue;
        for (unsigned px : {32U, 128U}) {
          run<false>(input, px, repeats, slow, true);
          run<true>(input, px, repeats, slow, true);
        }
      }
      return 0;
    }
    const bool firstSolid = mode == "--first-solid-32" || mode == "--first-solid-128";
    if (firstSolid || mode == "--first-radial-32" || mode == "--first-radial-128") {
      const Input input = firstSolid ? Input{fixture, "h", "", 1, 0, 0, 1} : inputs[3];
      DokuTextContext context;
      DokuText renderer(context);
      TextLayoutContext layout;
      layout.fontChainId = context.registerFontFallbackChain(chain(input));
      layout.pixelSize = mode.ends_with("-32") ? 32 : 128;
      auto shape = renderer.shapeLine(layout, input.first + input.second);
      checkDiagnostics(shape.diagnostics);
      for (int pass = 0; pass < 2; ++pass) {
        Sample s;
        const auto result = measure(s, [&] { return renderer.rasterizeLine(layout, shape); });
        checkGlyphs(result, input);
        checkWork(s, input, true, false);
        std::cout << "{\"pass\":" << pass << ",\"ns\":" << s.ns << "}\n";
      }
      return 0;
    }
    if (mode == "--samples-32") {
      g_emitSamples = true;
      SlowGlyphs slow;
      for (const auto &input : {inputs[2], inputs[3]}) {
        run<false>(input, 32, repeats, slow);
        run<true>(input, 32, repeats, slow);
      }
      return 0;
    }
#ifdef DOKU_TEXT_RASTER_PROBES
    g_emitStageSamples = mode == "--stage-samples";
    require(g_emitStageSamples || mode == "--samples", "unknown benchmark mode");
#else
    require(mode == "--samples", "unknown benchmark mode");
#endif
    g_emitSamples = true;
  }
  SlowGlyphs slow;
  for (const auto &input : inputs) {
    if (!std::filesystem::is_regular_file(input.font)) {
      require(input.font != fixture, "missing required fixture");
      std::cout << "{\"not_run\":" << std::quoted(input.font) << "}\n";
      continue;
    }
    for (unsigned px : {32U, 128U}) {
      run<false>(input, px, repeats, slow);
      run<true>(input, px, repeats, slow);
    }
  }
  gradientControls(fixture, repeats, slow);
  std::vector<std::pair<Count, GlyphKey>> ranking;
  for (const auto &[key, times] : slow)
    ranking.emplace_back(quantile(times, 50), key);
  std::sort(ranking.rbegin(), ranking.rend());
  for (std::size_t i = 0; i < std::min<std::size_t>(10, ranking.size()); ++i) {
    const auto &[ns, key] = ranking[i];
    const auto &[font, px, id] = key;
    std::cout << "{\"slow_glyph\":" << id << ",\"font\":" << std::quoted(font)
              << ",\"px\":" << px << ",\"median_ns\":" << ns << "}\n";
  }
  return 0;
} catch (const std::exception &e) {
  std::cerr << "Raster benchmark failed: " << e.what() << '\n';
  return 1;
}
