// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The arguments of mount's helper: ParseHelperArgs (dcfs/mount_dcfs.cc, as it
// is), for crux-llvm, over the words of kCases, most of whose bytes may be any.
// One run is of one PART of PARTS of them.
//
// Proved:
// - no word and no option of a -o list is dropped in silence: a word is SOURCE,
//   MOUNTPOINT, a bundle of flags or a flag's argument, or it is refused; and
//   each option of each list is in the answer, whole and in its order, but for
//   an empty one. Only -t's argument, which names nothing that dcfs needs, is
//   passed over, and with -V the operands are, and a later -N replaces an
//   earlier one;
// - a list is split at each comma but those between the double quote right
//   after an option's first `=` and the next one;
// - which flags there are, and what each sets, is the reference's, which reads
//   one byte after another;
// - a refusal is InvalidArgument, marked as a usage error (exit status 1).
//
// Not covered: more or longer words than those of kCases (from one word to the
// next the answer so far is all that is kept); the words of a refusal; that no
// byte is read before it is written (any_heap_stub.cc and ANY_STACK_REWRITE
// give such a byte any value).

#include <cstddef>
#include <initializer_list>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "dcfs/mount_dcfs.h"
#include "tools/parser_proof/text_harness.h"
#include "tools/parser_proof/usage_ghost.h"
#include "tools/parser_proof/words_harness.h"

namespace dcfs {
namespace {

// What the words so far come to.
struct Expected {
  std::vector<std::string> operands;
  HelperArgs parsed;
  bool refused = false;
  // The flag whose argument the next word is, or 0.
  char awaits = 0;
};

// Where in an option of a -o list a byte stands.
enum class Place { kName, kEquals, kQuoted, kValue };

// The place after the byte `c` at `place`.
Place After(Place place, char c) {
  switch (place) {
    case Place::kName:
      return c == '=' ? Place::kEquals : Place::kName;
    case Place::kEquals:
      return c == '"' ? Place::kQuoted : Place::kValue;
    case Place::kQuoted:
      return c == '"' ? Place::kValue : Place::kQuoted;
    case Place::kValue:
      return Place::kValue;
  }
}

// The options of a -o list, byte by byte.
void TakeList(Expected &expected, std::string_view list) {
  Place place = Place::kName;
  std::string option;
  for (char c : list) {
    if (c != ',' || place == Place::kQuoted) {
      option.push_back(c);
      place = After(place, c);
      continue;
    }
    if (!option.empty()) expected.parsed.options.push_back(option);
    option.clear();
    place = Place::kName;
  }
  if (!option.empty()) expected.parsed.options.push_back(option);
  if (place == Place::kQuoted) expected.refused = true;
}

void TakeArgument(Expected &expected, char flag, std::string_view argument) {
  if (flag == 'o') TakeList(expected, argument);
  if (flag == 'N') expected.parsed.mount_namespace = std::string(argument);
}

void TakeFlags(Expected &expected, std::string_view word) {
  HelperArgs &parsed = expected.parsed;
  for (size_t i = 1; i < word.size(); ++i) {
    char flag = word[i];
    if (flag == 'o' || flag == 'N' || flag == 't') {
      if (i + 1 == word.size()) {
        expected.awaits = flag;
      } else {
        TakeArgument(expected, flag, word.substr(i + 1));
      }
      return;
    }
    if (flag == 's') {
      parsed.sloppy = true;
    } else if (flag == 'f') {
      parsed.fake = true;
    } else if (flag == 'n') {
      parsed.no_mtab = true;
    } else if (flag == 'v') {
      ++parsed.verbose;
    } else if (flag == 'V') {
      parsed.version = true;
    } else {
      expected.refused = true;
      return;
    }
  }
}

void Take(Expected &expected, const std::string &word) {
  if (expected.refused) return;
  if (expected.awaits != 0) {
    TakeArgument(expected, expected.awaits, word);
    expected.awaits = 0;
  } else if (word.size() < 2 || word[0] != '-') {
    expected.operands.push_back(word);
  } else {
    TakeFlags(expected, word);
  }
}

void CheckArgs(const HelperArgs &told, const Expected &expected) {
  const HelperArgs &parsed = expected.parsed;
  CheckText(told.sloppy == parsed.sloppy, "sloppy");
  CheckText(told.fake == parsed.fake, "fake");
  CheckText(told.no_mtab == parsed.no_mtab, "no-mtab");
  CheckText(told.verbose == parsed.verbose, "verbose");
  CheckText(told.version == parsed.version, "version");
  CheckText(
      told.mount_namespace.has_value() == parsed.mount_namespace.has_value(),
      "namespace");
  if (told.mount_namespace.has_value() && parsed.mount_namespace.has_value()) {
    CheckText(SameText(*told.mount_namespace, *parsed.mount_namespace),
              "namespace");
  }
  CheckTexts(told.options, parsed.options, "options");
  if (parsed.version) return;
  CheckText(SameText(told.source, expected.operands[0]), "source");
  CheckText(SameText(told.spec, expected.operands[0]), "spec");
  CheckText(SameText(told.mountpoint, expected.operands[1]), "mountpoint");
}

void Prove(const std::vector<std::string> &words) {
  Expected expected;
  for (const std::string &word : words) Take(expected, word);
  bool refused = expected.refused || expected.awaits != 0 ||
                 (!expected.parsed.version && expected.operands.size() != 2);

  int marked = g_usage.marked;
  absl::StatusOr<HelperArgs> told = ParseHelperArgs(words);

  CheckText(told.ok() != refused, "verdict");
  if (!told.ok()) {
    CheckText(told.status().code() == absl::StatusCode::kInvalidArgument,
              "code");
  }
  CheckText(g_usage.marked - marked == (told.ok() ? 0 : 1), "usage-error");
#ifdef VACUITY_REFUSE
  if (!told.ok()) CheckText(false, "vacuity-refuse");
#endif
  if (!told.ok() || refused) return;
  CheckArgs(*told, expected);
#ifdef VACUITY_ACCEPT
  CheckText(false, "vacuity-accept");
#endif
}

constexpr std::initializer_list<std::initializer_list<Word>> kCases = {
    {},
    // Any words.
    {{"", 1}},
    {{"", 2}},
    {{"", 3}},
    {{"", 2}, {"", 2}},
    {{"", 1}, {"", 2}, {"", 2}},
    {{"", 2}, {"", 2}, {"", 1}},
    {{"", 3}, {"", 1}, {"b"}},
    // Any bundle and any argument of the flags that take one.
    {{"-", 2}, {"a"}, {"b"}},
    {{"-N", 2}, {"a"}, {"b"}},
    {{"-N"}, {"", 2}, {"a"}, {"b"}},
    {{"-t"}, {"", 2}, {"a"}, {"b"}},
    // Any list.
    {{"-o", 3}, {"a"}, {"b"}},
    {{"-o", 4}, {"a"}, {"b"}},
    {{"-o"}, {"", 3}, {"a"}, {"b"}},
    {{"-oc=\"", 3}, {"a"}, {"b"}},
    {{"-oc=\"x,", 3}, {"a"}, {"b"}},
    {{"-oro", 1}, {"a"}, {"b"}, {"-o", 2}},
    // Two of a flag, and empty words.
    {{"-N", 1}, {"-N", 1}, {"a"}, {"b"}},
    {{"-o"}, {""}, {"a"}, {"b"}},
    {{""}, {"b"}},
    {{"-N"}, {""}, {"a"}, {"b"}},
};

}  // namespace
}  // namespace dcfs

int main() {
  dcfs::ForEachWords(
      dcfs::kCases, PART, PARTS,
      [](const std::vector<std::string> &words) { dcfs::Prove(words); });
  return 0;
}
