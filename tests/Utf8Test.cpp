#include <DokuText/LowLevel.hpp>

#include <cstdint>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

int main() {
  doku::text::TextSeedRequest request;
  // The seed API returns distinct code points in ascending order.
  request.texts = {std::string(1, '\0') +
                   "\x7f\xc2\x80\xdf\xbf"
                   "\xe0\xa0\x80\xed\x9f\xbf\xee\x80\x80\xef\xbf\xbf"
                   "\xf0\x90\x80\x80\xf4\x8f\xbf\xbf"};
  const std::vector<std::uint32_t> expected = {
      0, 0x7f, 0x80, 0x7ff, 0x800, 0xd7ff, 0xe000, 0xffff, 0x10000, 0x10ffff};
  if (doku::text::makeTextSeedCodepoints(request) != expected) {
    std::cerr << "Valid UTF-8 boundary values decoded incorrectly\n";
    return 1;
  }

  struct InvalidSequence {
    const char *bytes;
    const char *description;
  };
  const InvalidSequence invalidSequences[] = {
      {"\xc1\x81", "overlong ASCII"},
      {"\xc0\x80", "overlong NUL"},
      {"\xe0\x9f\xbf", "overlong three-byte sequence"},
      {"\xf0\x8f\xbf\xbf", "overlong four-byte sequence"},
      {"\xed\xa0\x80", "first surrogate"},
      {"\xed\xbf\xbf", "last surrogate"},
      {"\xf4\x90\x80\x80", "above Unicode range"},
      {"\xf5\x80\x80\x80", "invalid four-byte lead"},
      {"\xff", "invalid lead"},
      {"\x80", "isolated continuation"},
      {"\xc2", "truncated two-byte sequence"},
      {"\xe1\x80", "truncated three-byte sequence"},
      {"\xf1\x80\x80", "truncated four-byte sequence"},
      {"\xc2!", "invalid second byte"},
      {"\xe1\x80!", "invalid third byte"},
      {"\xf1\x80\x80!", "invalid fourth byte"}};
  for (const auto &[bytes, description] : invalidSequences) {
    request.texts = {std::string("abc") + bytes};
    try {
      (void)doku::text::makeTextSeedCodepoints(request);
    } catch (const std::runtime_error &) {
      continue;
    }
    std::cerr << "Accepted " << description << '\n';
    return 1;
  }
}
