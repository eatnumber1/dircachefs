// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The arguments of fsck.dcfs: ParseFsckArgs, IsFsckHelperName and
// CombineFsckStatus (dcfs/fsck.cc, as it is), for crux-llvm, over the words of
// kCases, most of whose bytes may be any, and of kLongerCases. One run is of
// one PART of PARTS of the first, or of the second.
//
// Proved:
// - no word is dropped: each is the one device, -o's argument (the last one's
//   is told), -V, --with-source, or it is among the backing's flags, whole and
//   in its order;
// - it repairs only with -a, -p or -y and without -n, wherever that stands;
// - a refusal is only for -o without an argument, for another number of devices
//   than one (none is well with -V), and for --with-source where -a or -p has
//   it repair; it is InvalidArgument, and its text says which of these;
// - fsck.dcfs alone is its name, and two statuses, which are those of fsck(8),
//   are combined bit by bit.
//
// Not covered: more or longer words than those (from one word to the
// next the answer so far is all that is kept); that the refusal of a second
// device names it; that no byte is read before it is written (any_heap_stub.cc
// and ANY_STACK_REWRITE give such a byte any value).

#include <cstddef>
#include <initializer_list>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/proof/crucible.h"
#include "dcfs/fsck.h"
#include "tools/parser_proof/added_text.h"
#include "tools/parser_proof/text_harness.h"
#include "tools/parser_proof/words_harness.h"

namespace dcfs {
namespace {

// The first text of a refusal; empty: none.
std::string_view g_said;

// Why the words are refused.
enum class Refusal {
  kNone,
  kNoArgument,
  kTwoDevices,
  kNoDevice,
  kRepairsAtABoot
};

// What the words so far come to.
struct Expected {
  FsckArgs parsed;
  int devices = 0;
  bool awaits_options = false;
  bool repairs = false;
  bool repairs_at_a_boot = false;
  bool changes_nothing = false;
};

void Take(Expected &expected, const std::string &word) {
  if (expected.awaits_options) {
    expected.awaits_options = false;
    expected.parsed.options = word;
    return;
  }
  if (word.size() < 2 || word[0] != '-') {
    if (expected.devices++ == 0) expected.parsed.device = word;
    return;
  }
  if (SameText(word, "--with-source")) {
    expected.parsed.with_source = true;
    return;
  }
  char flag = word.size() == 2 ? word[1] : '-';
  if (flag == 'V') {
    expected.parsed.version = true;
    return;
  }
  if (flag == 'o') {
    expected.awaits_options = true;
    return;
  }
  if (flag == 'n') expected.changes_nothing = true;
  if (flag == 'a' || flag == 'p') expected.repairs_at_a_boot = true;
  if (flag == 'y' || flag == 'a' || flag == 'p') expected.repairs = true;
  expected.parsed.backing_flags.push_back(word);
}

Refusal WhyRefused(const Expected &expected) {
  if (expected.devices > 1) return Refusal::kTwoDevices;
  if (expected.awaits_options) return Refusal::kNoArgument;
  if (expected.devices == 0 && !expected.parsed.version) {
    return Refusal::kNoDevice;
  }
  if (expected.parsed.with_source && expected.repairs_at_a_boot &&
      !expected.changes_nothing) {
    return Refusal::kRepairsAtABoot;
  }
  return Refusal::kNone;
}

// The first text of a refusal.
std::string_view TextOf(Refusal why) {
  switch (why) {
    case Refusal::kNone:
      return "";
    case Refusal::kNoArgument:
      return "-o needs its options";
    case Refusal::kRepairsAtABoot:
      return "--with-source repairs with -y, not with -a or -p";
    case Refusal::kTwoDevices:
      return "fsck.dcfs checks one device at a time, not ";
    case Refusal::kNoDevice:
      return "a device to check is needed";
  }
}

void Prove(const std::vector<std::string> &words) {
  Expected expected;
  for (const std::string &word : words) Take(expected, word);
  Refusal why = WhyRefused(expected);

  absl::StatusOr<FsckArgs> told = ParseFsckArgs(words);

  CheckText(told.ok() == (why == Refusal::kNone), "verdict");
  CheckText(SameText(g_said, TextOf(why)), "another-reason");
#ifdef VACUITY_REFUSE
  if (!told.ok()) CheckText(false, "vacuity-refuse");
#endif
  if (!told.ok()) {
    CheckText(told.status().code() == absl::StatusCode::kInvalidArgument,
              "code");
    return;
  }
  if (why != Refusal::kNone) return;
  const FsckArgs &parsed = expected.parsed;
  CheckText(SameText(told->device, parsed.device), "device");
  bool repairs = expected.repairs && !expected.changes_nothing;
  CheckText((told->mode == FsckMode::kRepair) == repairs, "mode");
  CheckText(told->version == parsed.version, "version");
  CheckText(told->with_source == parsed.with_source, "with-source");
  CheckText(told->options.has_value() == parsed.options.has_value(), "options");
  if (told->options.has_value() && parsed.options.has_value()) {
    CheckText(SameText(*told->options, *parsed.options), "options");
  }
  CheckTexts(told->backing_flags, parsed.backing_flags, "backing-flags");
#ifdef VACUITY_ACCEPT
  CheckText(false, "vacuity-accept");
#endif
}

// chosen: up to four words, of up to three bytes or about the one long option.
constexpr std::initializer_list<std::initializer_list<Word>> kCases = {
    {},
    // Any words.
    {{"", 0}},
    {{"", 1}},
    {{"", 2}},
    {{"", 3}},
    {{"", 1}, {"", 1}},
    {{"", 2}, {"", 1}},
    {{"", 1}, {"", 2}},
    {{"", 2}, {"", 2}},
    {{"", 2}, {"", 3}, {"", 1}},
    {{"", 2}, {"", 2}, {"", 1}},
    {{"", 2}, {"", 1}, {"", 2}},
    {{"-", 1}, {"-", 1}, {"-", 1}, {"m"}},
    // Its one long option.
    {{"--with-source"}},
    {{"--with-sourc", 1}, {"m"}},
    {{"--with-source", 1}, {"m"}},
    {{"--with-source"}, {"", 2}, {"", 1}},
    {{"", 2}, {"--with-source"}, {"m"}},
    {{"", 2}, {"", 2}, {"--with-source"}, {"m"}},
};

// chosen: longer words, and more of them, as fsck(8) and its callers give them.
constexpr std::initializer_list<std::initializer_list<Word>> kLongerCases = {
    {{"-a"}, {"-C3"}, {"-T"}, {"/srv/x"}},
    {{"-y"}, {"-n"}, {"--with-source"}, {"/srv/x"}},
    {{"-p"}, {"-y"}, {"--with-source"}, {"/srv/x"}},
    {{"/srv/x"}, {"-V"}, {"-o"}, {"cache_db=/c"}},
    {{"/srv/x"}, {"-f"}, {"-o"}},
    {{"/srv/x"}, {"/srv/y"}},
    {{"--with-source"}, {"-f"}},
};

// The statuses are fsck(8)'s, a bit each, from the lowest.
static_assert(kFsckOk == 0 && kFsckCorrected == 1 &&
              kFsckReboot == kFsckCorrected << 1 &&
              kFsckUncorrected == kFsckReboot << 1 &&
              kFsckOperational == kFsckUncorrected << 1 &&
              kFsckUsage == kFsckOperational << 1);

// The two that are no words.
void ProveTheRest() {
  AnyText<kFsckHelperName.size()> name;
  CheckText(IsFsckHelperName(name.view()) == SameText(name.view(), "fsck.dcfs"),
            "name");
  CheckText(!IsFsckHelperName("fsck") && !IsFsckHelperName("fsck.dcfs2"),
            "name");
  auto one = static_cast<int>(CrucibleInt64("one"));
  auto other = static_cast<int>(CrucibleInt64("other"));
  CheckText(CombineFsckStatus(one, other) == (one | other), "combined");
}

}  // namespace

void NoteAdded(std::string_view text) {
  if (g_said.empty()) g_said = text;
}

}  // namespace dcfs

int main() {
  if (PART == 0 || PART == PARTS) dcfs::ProveTheRest();
  // The last part is of the longer words, and tells which lines are run
  // (BUILD.bazel).
  constexpr bool kLonger = PART == PARTS;
  dcfs::ForEachWords(
      kLonger ? dcfs::kLongerCases : dcfs::kCases, PART % PARTS,
      kLonger ? 1 : PARTS,
      [](const std::vector<std::string> &words) { dcfs::Prove(words); });
  return 0;
}
