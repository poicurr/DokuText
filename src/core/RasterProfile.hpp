#pragma once

// Private probes for the single-thread raster benchmark. Production builds
// discard both the probes and the expressions used to calculate work volumes.
#ifdef DOKU_TEXT_RASTER_PROBES
#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <vector>

namespace doku::text::profile {
using Clock = std::chrono::steady_clock;
using Count = std::uint64_t;

struct Metric {
  Count calls{}, ns{}, pixels{}, bytes{};
  Count maxWidth{}, maxHeight{};
};

#define DOKU_RASTER_METRICS(X) \
  X(FaceInit) X(ShapeLine) X(ShapeText) X(Clusters) \
  X(AtlasLookup) X(AtlasHit) X(AtlasMiss) X(PendingReuse) \
  X(GlyphLookup) X(GlyphHit) X(GlyphMiss) X(SingleGlyph) \
  X(Ordinary) X(ColrV0) X(ColrV1) X(EmbeddedBitmap) X(PaletteLoad) \
  X(ColorSlotLoad) X(OutlineLoad) X(OutlineRender) X(BitmapExpand) X(V0Layer) X(V0Blit) \
  X(ClusterInit) X(ClusterBlit) X(ClusterCopy) X(ClusterNormalize) \
  X(RasterLine) X(RasterText) \
  X(RasterFlatten) X(LayoutLine) X(LayoutText) X(DrawLine) X(DrawText) \
  X(Ensure) X(EnsureHit) X(EnsureMiss) X(Pack) X(PageInit) X(PageUpdateCopy) X(AtlasCopy) X(CacheImageCopy) \
  X(Submission) X(Snapshot) X(UploadPlan) \
  X(PlanRetained) X(PlanLimit) X(PlanReuse) \
  X(PlanLookup) X(Paint) X(GraphBounds) X(BoundsLoad) X(RootImage) X(RootMask) X(MaskInit) X(MaskLoad) \
  X(MaskRender) X(MaskCopy) X(ClipSave) X(ClipMultiply) X(ClipChildReuse) X(ClipRestore) X(GroupInit) \
  X(CompositeInit) X(LinearStops) X(RadialStops) X(SweepStops) \
  X(LinearPixels) X(RadialPixels) X(SweepPixels) X(SolidPixels) \
  X(SolidSourceDecode) X(RadialInterpolated) X(RadialOpaque) \
  X(ComposePixels) X(BlendPixels) X(GroupBlit) X(ClipBoxMask) X(ClipBoxFT) X(ClipBoxAlpha)

enum class Stage {
#define DOKU_STAGE(name) name,
  DOKU_RASTER_METRICS(DOKU_STAGE)
#undef DOKU_STAGE
  Size
};
inline constexpr const char *names[] = {
#define DOKU_NAME(name) #name,
  DOKU_RASTER_METRICS(DOKU_NAME)
#undef DOKU_NAME
};
#undef DOKU_RASTER_METRICS

struct GlyphTime {
  unsigned id;
  Count ns;
};

struct Sample {
  std::array<Metric, static_cast<std::size_t>(Stage::Size)> metrics{};
  std::vector<GlyphTime> glyphs;
  Metric &operator[](Stage s) { return metrics[static_cast<std::size_t>(s)]; }
};

inline thread_local Sample *active = nullptr;

class Scope {
public:
  explicit Scope(Stage stage, std::int64_t width = 0, std::int64_t height = 0,
                 Count bytesPerPixel = 0, unsigned glyph = 0)
      : m_sample(active), m_stage(stage), m_glyph(glyph) {
    if (m_sample) {
      auto &m = (*m_sample)[stage];
      ++m.calls;
      m.maxWidth = std::max<Count>(m.maxWidth, width);
      m.maxHeight = std::max<Count>(m.maxHeight, height);
      m.pixels += width * height;
      m.bytes += width * height * bytesPerPixel;
      m_start = Clock::now();
    }
  }
  ~Scope() {
    if (m_sample) {
      const Count ns = std::chrono::duration_cast<std::chrono::nanoseconds>(
                           Clock::now() - m_start).count();
      (*m_sample)[m_stage].ns += ns;
      if (m_stage == Stage::SingleGlyph) {
        m_sample->glyphs.push_back({m_glyph, ns});
      }
    }
  }
private:
  Sample *m_sample;
  Stage m_stage;
  unsigned m_glyph;
  Clock::time_point m_start;
};
} // namespace doku::text::profile

#define RASTER_SCOPE(name, ...) \
  ::doku::text::profile::Scope rasterScope##name{ \
      ::doku::text::profile::Stage::name, __VA_ARGS__}
#define RASTER_TIME(name, expr) ([&]() -> decltype(auto) { \
  RASTER_SCOPE(name); return (expr); }())
#define RASTER_RECORD(name, field, value) do { \
  if (auto *s = ::doku::text::profile::active) \
    (*s)[::doku::text::profile::Stage::name].field += (value); \
} while (false)
#else
#define RASTER_SCOPE(...) ((void)0)
#define RASTER_TIME(name, expr) (expr)
#define RASTER_RECORD(...) ((void)0)
#endif
