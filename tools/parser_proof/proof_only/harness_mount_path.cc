// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The paths of /proc/self/mountinfo (dcfs/mounts_below.cc:
// UnescapeMountinfoPath, as it is), for crux-llvm.
//
// Proved, for any bytes:
// - of a text of up to MOST_BYTES bytes the answer is, from left to right, the
//   byte of each backslash with three octal digits (its low eight bits, for a
//   number above \377, which no kernel writes) and every other byte as it is;
// - a path of up to kMostPath bytes that the kernel has escaped is itself
//   again: a mount point, of which it escapes " \t\n\\" (seq_path_root in
//   show_mountinfo), and a mount's source, of which it escapes '#' too
//   (mangle; both fs/proc_namespace.c, Linux v6.12, v6.18 and v7.3-rc7);
// - nothing outside the text is read.
//
// Not covered: longer texts (the function keeps nothing from one escape to the
// next but its place and the answer so far).
// (VACUITY_REFUSE is a text with no escape in it: there is no refusal.)

#include <array>
#include <cstddef>
#include <string>
#include <string_view>

#include "dcfs/mounts_below.h"
#include "tools/parser_proof/text_harness.h"

namespace dcfs {
namespace {

constexpr size_t kEscape = 4;    // a backslash and three digits
constexpr int kDigitBits = 3;    // of an octal digit
constexpr size_t kMostPath = 3;  // chosen: each kind of byte beside each

bool IsOctal(char c) { return c >= '0' && c <= '7'; }

// Whether an escape starts at `at`.
bool EscapeAt(std::string_view text, size_t at) {
  if (text.size() - at < kEscape) return false;
  bool escape = text[at] == '\\';
  for (size_t i = 1; i < kEscape; ++i) escape = escape && IsOctal(text[at + i]);
  return escape;
}

char ByteOf(std::string_view escape) {
  int value = 0;
  for (size_t i = 1; i < kEscape; ++i) {
    value = (value << kDigitBits) + (escape[i] - '0');
  }
  return static_cast<char>(value);
}

// Texts of kLength bytes, by where an escape starts, which crux then knows: bit
// i of `escapes` says that one starts at byte i.
template <size_t kLength>
void ProveText(size_t escapes) {
  AnyText<kLength> text;
  std::array<char, kLength + 1> expected = {};
  size_t count = 0;
  for (size_t at = 0; at < kLength; ++count) {
    bool escape = ((escapes >> at) & 1) != 0;
    AssumeText(EscapeAt(text.view(), at) == escape);
    expected[count] =
        escape ? ByteOf(text.view().substr(at, kEscape)) : text.bytes[at];
    at += escape ? kEscape : 1;
  }

  std::string path = UnescapeMountinfoPath(text.view());

  CheckText(path.size() == count, "path-length");
  if (path.size() != count) return;
  CheckText(SameText(path, {expected.data(), count}), "path-bytes");
#ifdef VACUITY_ACCEPT
  CheckText(escapes == 0, "vacuity-accept");
#endif
#ifdef VACUITY_REFUSE
  CheckText(escapes != 0, "vacuity-refuse");
#endif
}

// Whether `escapes` names each escape once, and none where it cannot be.
constexpr bool ArePlaces(size_t escapes, size_t length) {
  for (size_t at = 0; at < length; ++at) {
    if (((escapes >> at) & 1) == 0) continue;
    if (at + kEscape > length) return false;
    for (size_t i = 1; i < kEscape; ++i) {
      if (((escapes >> (at + i)) & 1) != 0) return false;
    }
  }
  return true;
}

template <size_t kLength>
void ProveUpTo() {
  if constexpr (kLength != 0) ProveUpTo<kLength - 1>();
  for (size_t escapes = 0; escapes < (size_t{1} << kLength); ++escapes) {
    if (ArePlaces(escapes, kLength)) ProveText<kLength>(escapes);
  }
}

// Paths of kLength bytes as the kernel writes them: bit i of `escaped` says
// that it escapes byte i. For a '#' both are proved, whoever writes it.
template <size_t kLength>
void ProvePath(size_t escaped) {
  AnyText<kLength> path;
  std::array<char, kLength * kEscape> written = {};
  size_t size = 0;
  for (size_t i = 0; i < kLength; ++i) {
    char c = path.bytes[i];
    bool escape = ((escaped >> i) & 1) != 0;
    bool always = c == ' ' || c == '\t' || c == '\n' || c == '\\';
    AssumeText(always == escape || c == '#');
    if (!escape) {
      written[size++] = c;
      continue;
    }
    written[size++] = '\\';
    auto byte = static_cast<unsigned char>(c);
    constexpr int kDigit = (1 << kDigitBits) - 1;
    for (int shift : {2 * kDigitBits, kDigitBits, 0}) {
      written[size++] = static_cast<char>('0' + ((byte >> shift) & kDigit));
    }
  }
  CheckText(
      SameText(UnescapeMountinfoPath({written.data(), size}), path.view()),
      "path-round-trip");
}

template <size_t kLength>
void ProvePathsUpTo() {
  if constexpr (kLength > 1) ProvePathsUpTo<kLength - 1>();
  for (size_t escaped = 0; escaped < (size_t{1} << kLength); ++escaped) {
    ProvePath<kLength>(escaped);
  }
}

}  // namespace
}  // namespace dcfs

int main() {
  dcfs::ProveUpTo<MOST_BYTES>();
  dcfs::ProvePathsUpTo<dcfs::kMostPath>();
  return 0;
}
