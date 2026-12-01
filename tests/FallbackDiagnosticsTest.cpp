#include <DokuText/DokuText.hpp>

#include <iostream>
#include <string_view>

#include "TestUtils.hpp"

int main() {
  doku_test::skipIfTestFontsMissing();

  std::cout << "[test] fallback diagnostics\n";

  doku::text::DokuTextContext context;
  doku::text::DokuText renderer(context);

  doku::text::TextLayoutContext layoutContext;
  layoutContext.fallbackChain.textFonts = {
      "fonts/Moralerspace_v2.0.0/MoralerspaceKrypton-Regular.ttf",
  };
  layoutContext.fallbackChain.emojiFonts = {
      "fonts/Moralerspace_v2.0.0/MoralerspaceKrypton-Regular.ttf",
      "fonts/Noto_Color_Emoji/NotoColorEmoji-Regular.ttf",
  };
  layoutContext.fallbackChain.symbolFonts = {
      "fonts/Moralerspace_v2.0.0/MoralerspaceKrypton-Regular.ttf",
  };
  layoutContext.pixelSize = 96;

  // Give the shaper a bounded slice with unrelated bytes on both sides.
  const std::string_view text = "A🫨";
  const std::string_view input =
      std::string_view("!A🫨?").substr(1, text.size());
  const doku::text::TextShapeResult shape =
      renderer.shapeLine(layoutContext, input);
  if (shape.text != text || shape.clusters.size() != 3 ||
      shape.fallbackTrace.size() != shape.clusters.size()) {
    std::cerr << "Unexpected shaped text or cluster count\n";
    return 1;
  }
  std::cout << "clusters=" << shape.clusters.size()
            << " diagnostics=" << shape.diagnostics.size() << '\n';
  for (std::size_t i = 0; i < shape.clusters.size(); ++i) {
    const doku::text::ShapedCluster &cluster = shape.clusters[i];
    const auto &trace = shape.fallbackTrace[i];
    const std::size_t length = cluster.endByteOffset - cluster.beginByteOffset;
    if (cluster.text != text.substr(cluster.beginByteOffset, length) ||
        trace.clusterText != cluster.text || cluster.codePoints.empty() ||
        trace.codePoints != cluster.codePoints) {
      std::cerr << "Cluster or fallback trace lost its source text\n";
      return 1;
    }
    std::cout << "cluster[" << i << "] fallback=" << cluster.fallbackApplied
              << " font=" << cluster.fontPath
              << " glyphs=" << cluster.glyphs.size() << '\n';
  }
  for (const doku::text::Diagnostic &diagnostic : shape.diagnostics) {
    std::cout << "diagnostic severity="
              << doku::text::toString(diagnostic.severity)
              << " code=" << doku::text::toString(diagnostic.code)
              << " clusterText=" << diagnostic.clusterText
              << " message=" << diagnostic.message
              << " font=" << diagnostic.fontPath << '\n';
  }
  for (const doku::text::FallbackTraceEntry &entry : shape.fallbackTrace) {
    std::cout << "trace cluster=" << entry.clusterIndex
              << " role=" << doku::text::toString(entry.requestedRole)
              << " text=" << entry.clusterText
              << " fallback=" << entry.fallbackApplied
              << " attempted=" << entry.attemptedFonts.size()
              << " selected=" << entry.selectedFontPath << '\n';
  }
  return shape.clusters.empty() ? 1 : 0;
}
