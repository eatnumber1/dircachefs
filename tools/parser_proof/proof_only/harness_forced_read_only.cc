// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Whether a mount's filesystem went read-only by itself, and the options that
// it shows, from the text of /proc/self/mountinfo (dcfs/mounts_below.cc:
// ForcedReadOnlyIn and SuperblockOptionsIn, as they are), for crux-llvm.
//
// Proved, for any bytes but ' ' and '\n' in the fields:
// - of two lines, with numbers of one or two bytes, both functions take the
//   first that is a line of a mount and whose number is `mount_id` in decimal,
//   of any `mount_id` below 100. SuperblockOptionsIn gives the last field of
//   that line, and an error if there is none; ForcedReadOnlyIn is then false;
//   either line, or both, may be malformed;
// - ForcedReadOnlyIn is true exactly if "ro" is not among the mount's options
//   and "ro" or "emergency_ro" is among the superblock's: for options of up to
//   MOST_BYTES bytes, with ',' at any places, on one side and two bytes on the
//   other, and for options that have room for "emergency_ro", alone or after
//   two bytes and a ',', on either side. SuperblockOptionsIn gives all of the
//   superblock's in each of these runs, its ',' included;
// - nothing outside the text is read.
//
// The first of these is a proof of its own, without MOST_BYTES, to run beside
// the other, with a run (part.h) for each pair of the numbers' lengths.
//
// Not covered: larger numbers and more lines (nothing is kept from one line to
// the next), longer options (nor from one option to the next), and how a line
// is taken apart, which harness_mountinfo_line.cc proves.

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

#include "absl/status/statusor.h"
#include "bedrock/proof/crucible.h"
#include "dcfs/mounts_below.h"
#include "tools/parser_proof/part.h"
#include "tools/parser_proof/text_harness.h"

namespace dcfs {
namespace {

// The fields of a line without optional ones, by their numbers.
constexpr size_t kFields = 10;
constexpr size_t kId = 0;
constexpr size_t kMountOptions = 5;
constexpr size_t kSeparator = 6;
constexpr size_t kSuperblockOptions = 9;

constexpr uint64_t kTen = 10;
constexpr std::string_view kRo = "ro";

// The sizes of the fields of a line that this proof varies; the others have one
// byte.
struct Sizes {
  size_t id = 1;
  size_t mount_options = 2;
  size_t superblock_options = 2;

  constexpr size_t Of(size_t field) const {
    if (field == kId) return id;
    if (field == kMountOptions) return mount_options;
    if (field == kSuperblockOptions) return superblock_options;
    return 1;
  }
  // With its newline.
  constexpr size_t OfLine() const {
    size_t size = 0;
    for (size_t i = 0; i < kFields; ++i) size += Of(i) + 1;
    return size;
  }
};

// What the proof asks of a line.
struct Line {
  std::string_view id;
  std::string_view mount_options;
  std::string_view superblock_options;
};

// Assumes that `text` is a line of `sizes`, of a mount if `whole`, and
// otherwise one without a separator.
Line AssumeLine(std::string_view text, Sizes sizes, bool whole) {
  Line line;
  size_t at = 0;
  for (size_t i = 0; i < kFields; ++i) {
    std::string_view field = text.substr(at, sizes.Of(i));
    for (char c : field) AssumeText(c != ' ' && c != '\n');
    if (i == kSeparator) AssumeText((field[0] == '-') == whole);
    if (i == kId) line.id = field;
    if (i == kMountOptions) line.mount_options = field;
    if (i == kSuperblockOptions) line.superblock_options = field;
    at += field.size();
    AssumeText(text[at] == (i + 1 < kFields ? ' ' : '\n'));
    ++at;
  }
  return line;
}

bool At(size_t places, size_t i) { return ((places >> i) & 1) != 0; }

// Assumes that `options` has its ',' at `commas`, and nowhere else.
void AssumeCommas(std::string_view options, size_t commas) {
  for (size_t i = 0; i < options.size(); ++i) {
    AssumeText((options[i] == ',') == At(commas, i));
  }
}

void CheckForced(bool forced, bool expected) {
  CheckText(forced == expected, "forced-read-only");
#ifdef VACUITY_ACCEPT
  CheckText(!forced, "vacuity-accept");
#endif
#ifdef VACUITY_REFUSE
  CheckText(forced, "vacuity-refuse");
#endif
}

// Any number of kDigits digits, and those digits.
template <size_t kDigits>
struct AnyNumber {
  uint64_t value = 0;
  std::array<char, kDigits> digits = {};
  AnyNumber() {
    CrucibleHavocMemory(digits.data(), digits.size());
    for (char digit : digits) {
      AssumeText(digit >= '0' && digit <= '9');
      value = (value * kTen) + static_cast<uint64_t>(digit - '0');
    }
    AssumeText(kDigits == 1 || digits[0] != '0');
  }
  std::string_view text() const { return {digits.begin(), digits.end()}; }
};

#ifndef MOST_BYTES

// Two lines with numbers of kFirst and kSecond bytes, the first of a mount if
// kWhole, the second if kWholeSecond.
template <size_t kFirst, size_t kSecond, size_t kDigits, bool kWhole,
          bool kWholeSecond>
void ProveWhichLine() {
  constexpr Sizes kSizes = {.id = kFirst};
  constexpr Sizes kSecondSizes = {.id = kSecond};
  AnyText<kSizes.OfLine() + kSecondSizes.OfLine()> text;
  Line first =
      AssumeLine(text.view().substr(0, kSizes.OfLine()), kSizes, kWhole);
  Line second = AssumeLine(text.view().substr(kSizes.OfLine()), kSecondSizes,
                           kWholeSecond);
  for (std::string_view options :
       {first.mount_options, first.superblock_options, second.mount_options,
        second.superblock_options}) {
    AssumeCommas(options, 0);
  }
  AnyNumber<kDigits> number;
  bool is_first = kWhole && SameText(first.id, number.text());
  bool is_second =
      kWholeSecond && !is_first && SameText(second.id, number.text());

  absl::StatusOr<std::string> options =
      SuperblockOptionsIn(text.view(), number.value);

  CheckText(options.ok() == (is_first || is_second), "options-verdict");
  if (options.ok()) {
    CheckText(SameText(*options, is_first ? first.superblock_options
                                          : second.superblock_options),
              "options-text");
  }
  auto forced = [](const Line &line) {
    return !SameText(line.mount_options, kRo) &&
           SameText(line.superblock_options, kRo);
  };
  CheckForced(ForcedReadOnlyIn(text.view(), number.value),
              (is_first && forced(first)) || (is_second && forced(second)));
}

template <size_t kFirst, size_t kSecond, size_t kDigits>
void ProveWhichLineOfDigits() {
  ProveWhichLine<kFirst, kSecond, kDigits, true, true>();
  ProveWhichLine<kFirst, kSecond, kDigits, true, false>();
  ProveWhichLine<kFirst, kSecond, kDigits, false, true>();
  ProveWhichLine<kFirst, kSecond, kDigits, false, false>();
}

template <size_t kFirst, size_t kSecond>
void ProveWhichLines() {
  ProveWhichLineOfDigits<kFirst, kSecond, 1>();
  ProveWhichLineOfDigits<kFirst, kSecond, 2>();
}

#else  // MOST_BYTES

constexpr std::string_view kEmergencyRo = "emergency_ro";

// Whether `option` is one of `options`, whose ',' are at `commas`: the plain
// reference.
bool Has(std::string_view options, size_t commas, std::string_view option) {
  bool has = false;
  size_t start = 0;
  for (size_t end = 0; end <= options.size(); ++end) {
    if (end < options.size() && !At(commas, end)) continue;
    has |= SameText(options.substr(start, end - start), option);
    start = end + 1;
  }
  return has;
}

// The line of the mount, with options of these sizes and with ',' there.
template <size_t kMount, size_t kSuperblock>
void ProveOptions(size_t mount_commas, size_t superblock_commas) {
  constexpr Sizes kSizes = {.mount_options = kMount,
                            .superblock_options = kSuperblock};
  AnyText<kSizes.OfLine()> text;
  Line line = AssumeLine(text.view(), kSizes, true);
  AssumeCommas(line.mount_options, mount_commas);
  AssumeCommas(line.superblock_options, superblock_commas);
  AnyNumber<1> number;
  AssumeText(line.id[0] == number.digits[0]);
  CheckForced(
      ForcedReadOnlyIn(text.view(), number.value),
      !Has(line.mount_options, mount_commas, kRo) &&
          (Has(line.superblock_options, superblock_commas, kRo) ||
           Has(line.superblock_options, superblock_commas, kEmergencyRo)));
  absl::StatusOr<std::string> options =
      SuperblockOptionsIn(text.view(), number.value);
  CheckText(options.ok(), "options-verdict");
  if (options.ok()) {
    CheckText(SameText(*options, line.superblock_options), "options-text");
  }
}

template <size_t kBytes>
void ProveOptionsUpTo() {
  if constexpr (kBytes > 1) ProveOptionsUpTo<kBytes - 1>();
  for (size_t commas = 0; commas < (size_t{1} << kBytes); ++commas) {
    ProveOptions<kBytes, 2>(commas, 0);
    ProveOptions<2, kBytes>(0, commas);
  }
}

void ProveEmergency() {
  constexpr size_t kAlone = kEmergencyRo.size();
  constexpr size_t kAfterAnother = 2 + 1 + kAlone;
  constexpr size_t kComma = size_t{1} << 2;
  ProveOptions<2, kAlone>(0, 0);
  ProveOptions<2, kAfterAnother>(0, kComma);
  ProveOptions<kAlone, 2>(0, 0);
  ProveOptions<kAfterAnother, 2>(kComma, 0);
}

#endif  // MOST_BYTES

}  // namespace
}  // namespace dcfs

int main() {
#ifndef MOST_BYTES
  if (dcfs::IsOfPart<PART, PARTS>()) dcfs::ProveWhichLines<1, 1>();
  if (dcfs::IsOfPart<PART, PARTS>()) dcfs::ProveWhichLines<1, 2>();
  if (dcfs::IsOfPart<PART, PARTS>()) dcfs::ProveWhichLines<2, 1>();
  if (dcfs::IsOfPart<PART, PARTS>()) dcfs::ProveWhichLines<2, 2>();
#else
  dcfs::ProveOptionsUpTo<MOST_BYTES>();
  dcfs::ProveEmergency();
#endif
  return 0;
}
