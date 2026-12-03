#pragma once

#include "adapter/render/OpaqueRadialEncoder.hpp"
#include "core/RasterProfile.hpp"

#include <bit>
#include <iostream>
#include <set>
#include <stdexcept>
#include <string_view>

namespace solidStudy {
using namespace doku::text;
using profile::Count;
using profile::SolidInput;
using profile::SolidPixel;

// Mirrors ColorMath.hpp for the table experiment. Keep direct stores, comparisons,
// arithmetic order and alpha rounding identical to the reference call.
template <typename DecodeSource, typename Encode>
inline void alternateOver(SolidPixel &dst, const SolidPixel &src, float coverage,
                          DecodeSource decodeSource, Encode encode) {
  const float alpha = src[3] / 255.0F * coverage;
  if (alpha == 0.0F)
    return;
  if (dst[3] == 0 || alpha == 1.0F) {
    std::copy_n(src.begin(), 3, dst.begin());
    dst[3] = detail::unitByte(alpha);
    return;
  }
  const float remaining = dst[3] / 255.0F * (1.0F - alpha);
  const float out = alpha + remaining;
  for (unsigned c = 0; c < 3; ++c) {
    if (src[c] != dst[c])
      dst[c] = encode((decodeSource(c) * alpha +
                               detail::linearChannel(dst[c]) * remaining) / out);
  }
  dst[3] = detail::unitByte(out);
}

struct Channel {
  std::size_t pixel;
  unsigned channel;
};

// Also used as a separately timed kernel. The outputs are consumed after timing.
inline void prepareLinear(const std::vector<SolidInput> &inputs,
                          std::vector<float> &linear, std::vector<SolidPixel> &out) {
  std::size_t j = 0;
  for (std::size_t i = 0; i < inputs.size(); ++i) {
    const auto &in = inputs[i];
    const float alpha = in.source[3] / 255.0F * in.coverage;
    const float remaining = in.before[3] / 255.0F * (1.0F - alpha);
    const float sum = alpha + remaining;
    for (unsigned c = 0; c < 3; ++c) {
      if (in.source[c] != in.before[c])
        linear[j++] = (detail::linearChannel(in.source[c]) * alpha +
                       detail::linearChannel(in.before[c]) * remaining) / sum;
    }
    out[i][3] = detail::unitByte(sum);
  }
}

template <typename F> Count nanoseconds(F run) {
  const auto start = profile::Clock::now();
  run();
  return std::chrono::duration_cast<std::chrono::nanoseconds>(
             profile::Clock::now() - start).count();
}

inline void replay(profile::Sample &sample, std::string_view label, unsigned px,
                   int warmups, int repeats, bool reverse) {
  using enum profile::Stage;
  const auto &in = sample.solidInputs;
  std::vector<SolidPixel> before, expected;
  std::vector<Channel> channels;
  std::set<std::pair<Count, unsigned>> paintChannels;
  Count equal = 0, digest = 14695981039346656037ULL;
  auto hashByte = [&](unsigned byte) { digest = (digest ^ (byte & 255U)) * 1099511628211ULL; };
  for (std::size_t i = 0; i < in.size(); ++i) {
    const auto &v = in[i];
    before.push_back(v.before);
    expected.push_back(v.expected);
    for (auto pixel : {v.before, v.source, v.expected})
      for (auto byte : pixel)
        hashByte(byte);
    const auto bits = std::bit_cast<std::uint32_t>(v.coverage);
    for (unsigned shift : {0U, 8U, 16U, 24U})
      hashByte(bits >> shift);
    for (unsigned c = 0; c < 3; ++c) {
      if (v.source[c] == v.before[c]) {
        ++equal;
      } else {
        channels.push_back({i, c});
        paintChannels.emplace(v.paint, c);
      }
    }
  }
  const auto scanned = sample[SolidPixels].pixels, calls = sample[SolidCalls].calls;
  if (in.empty() || scanned != sample[SolidUncovered].calls + calls ||
      calls != sample[SolidZero].calls + sample[SolidDstClear].calls +
               sample[SolidOpaque].calls + sample[SolidMixed].calls ||
      sample[SolidMixed].calls != in.size() || sample[SolidChannels].calls != channels.size() ||
      equal + channels.size() != 3 * in.size())
    throw std::runtime_error("inconsistent Solid branch counts");

  const char *order = reverse ? "reverse" : "forward";
  std::cout << "{\"kind\":\"work\",\"case\":\"" << label << "\",\"px\":" << px
            << ",\"order\":\"" << order << "\",\"paints\":" << sample[SolidPixels].calls
            << ",\"draws\":" << sample[SingleGlyph].calls << ",\"scanned\":" << scanned
            << ",\"uncovered\":" << sample[SolidUncovered].calls << ",\"calls\":" << calls
            << ",\"alpha_zero\":" << sample[SolidZero].calls
            << ",\"dst_clear\":" << sample[SolidDstClear].calls
            << ",\"opaque\":" << sample[SolidOpaque].calls << ",\"general\":" << in.size()
            << ",\"equal\":" << equal << ",\"encode\":" << channels.size()
            << ",\"paint_channels\":" << paintChannels.size()
            << ",\"capture_fnv64\":\"" << std::hex << digest << std::dec << "\"}\n";

  // Real paints include paints with no general pixels. Preserve those groups
  // and charge all three source LUT reads to the eager per-paint experiment.
  const auto &colors = sample.solidColors;
  if (colors.size() != sample[SolidPixels].calls)
    throw std::runtime_error("paint capture mismatch");
  std::vector<std::size_t> ends;
  std::size_t end = 0;
  for (std::size_t p = 0; p < colors.size(); ++p) {
    while (end < in.size() && in[end].paint == p + 1) {
      if (in[end].source != colors[p])
        throw std::runtime_error("paint color mismatch");
      ++end;
    }
    ends.push_back(end);
  }
  if (end != in.size())
    throw std::runtime_error("paint order mismatch");
  const detail::OpaqueRadialEncoder table;
  auto output = before;
  auto prefix = before;
  std::vector<float> linear(channels.size());
  std::vector<std::uint8_t> encoded(channels.size());
  prepareLinear(in, linear, prefix);
  auto check = [&] {
    if (output != expected)
      throw std::runtime_error("RGBA replay mismatch");
  };
  auto combine = [&] {
    output = prefix;
    for (std::size_t j = 0; j < channels.size(); ++j)
      output[channels[j].pixel][channels[j].channel] = encoded[j];
    check();
  };
  for (int iteration = -warmups; iteration < repeats; ++iteration) {
    std::array<Count, 6> ns{};
    for (unsigned step = 0; step < ns.size(); ++step) {
      const unsigned op = reverse ? 5 - step : step;
      output = before;
      if (op == 0 || op == 3) {
        if (op == 0)
          ns[op] = nanoseconds([&] {
            for (std::size_t i = 0; i < in.size(); ++i)
              detail::sourceOver(output[i].data(), in[i].source.data(), in[i].coverage);
          });
        else
          ns[op] = nanoseconds([&] {
            for (std::size_t i = 0; i < in.size(); ++i)
              alternateOver(output[i], in[i].source, in[i].coverage,
                            [&](unsigned c) { return detail::linearChannel(in[i].source[c]); },
                            [&](float value) { return table.encode(value); });
          });
        check();
      } else if (op == 1) {
        ns[op] = nanoseconds([&] { prepareLinear(in, linear, output); });
        prefix = output;
        for (std::size_t j = 0; j < linear.size(); ++j)
          encoded[j] = detail::srgbChannel(linear[j]);
        combine();
      } else if (op == 4 || op == 5) {
        // Matched grouped control isolates the change in source decoding from
        // the different input traversal. Group construction is outside timing.
        auto grouped = [&]<bool predecode>() {
          std::size_t i = 0;
          for (std::size_t p = 0; p < colors.size(); ++p) {
            const auto &src = colors[p];
            if constexpr (predecode) {
              const std::array rgb{detail::linearChannel(src[0]), detail::linearChannel(src[1]),
                                   detail::linearChannel(src[2])};
              for (; i < ends[p]; ++i)
                alternateOver(output[i], src, in[i].coverage, [&](unsigned c) { return rgb[c]; },
                              detail::srgbChannel);
            } else {
              for (; i < ends[p]; ++i)
                detail::sourceOver(output[i].data(), src.data(), in[i].coverage);
            }
          }
        };
        if (op == 4)
          ns[op] = nanoseconds([&] { grouped.template operator()<false>(); });
        else
          ns[op] = nanoseconds([&] { grouped.template operator()<true>(); });
        check();
      } else if (!channels.empty()) {
        ns[op] = nanoseconds([&] {
          for (std::size_t j = 0; j < linear.size(); ++j)
            encoded[j] = detail::srgbChannel(linear[j]);
        });
        combine();
      }
    }
    if (iteration >= 0)
      std::cout << "{\"kind\":\"replay\",\"case\":\"" << label << "\",\"px\":" << px
                << ",\"order\":\"" << order << "\",\"i\":" << iteration
                << ",\"full_ns\":" << ns[0] << ",\"linear_ns\":" << ns[1]
                << ",\"encode_ns\":" << ns[2] << ",\"table_full_ns\":" << ns[3]
                << ",\"grouped_full_ns\":" << ns[4] << ",\"paint_full_ns\":" << ns[5]
                << ",\"rgba_mismatches\":0}\n";
  }
}
} // namespace solidStudy
