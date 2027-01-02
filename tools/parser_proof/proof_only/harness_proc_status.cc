// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What a task's status file says of its credentials and its pids
// (bedrock/proc_status.cc: ParseProcStatus and ParseNsPids, as they are), for
// crux-llvm.
//
// Proved of ParseNsPids, for a "NSpid:" line between two others:
// - any value of up to three bytes, each a digit, a space, a tab or a byte that
//   no number has, gives the numbers that spaces and tabs part, in their order,
//   and is refused exactly if one of them has a byte that is no digit;
// - so does one of three numbers of up to 7 digits, as a pid has, and a number
//   from 4294967290 to 4294967299 is refused exactly if it is above 2^32 - 1;
// - a text of one line of up to 7 bytes that does not start so has no answer.
// Proved of ParseProcStatus, with LINES:
// - whatever the order of the three lines, the fsuid is the fourth number of
//   "Uid:", the groups are the numbers of "Groups:", and the capabilities are
//   the number of "CapEff:", in hex;
// - a text without one of the lines is refused;
// - other lines, before, between and after them, change nothing.
// Proved of ParseProcStatus, with NUMBERS:
// - the same for none to three groups and for capabilities of 16 digits;
// - fewer or more than four uids, a byte in a number that is no digit, and an
//   empty set of capabilities are refused.
// Of both, that nothing outside the text is read.
//
// Not covered: a sign, white space but ' ', '\t' and '\n', and in a hex number
// an 'x', which absl's readers take and the kernel never writes; two lines of
// one name, which the kernel does not write either (it escapes a newline in
// "Name:"; proc_task_name, fs/proc/array.c); longer ids of the credentials,
// which are read as pids are, and more numbers in a line.

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string_view>
#include <vector>

#include "absl/status/statusor.h"
#include "bedrock/proc_status.h"
#include "tools/parser_proof/part.h"
#include "tools/parser_proof/text_harness.h"
#include "tools/parser_proof/written_text.h"

namespace dcfs {
namespace {

// The numbers of a line, by the plain reference.
struct Expected {
  static constexpr size_t kMost = 8;  // chosen: room for any of this proof
  std::array<uint64_t, kMost> numbers = {};
  size_t count = 0;
  bool understood = true;

  void Add(uint64_t number) {
    numbers[count++] = number;
    understood = understood && number <= UINT32_MAX;
  }
};

void CheckNumbers(const std::vector<uint32_t> &got, const Expected &want,
                  std::string_view what) {
  CheckText(got.size() == want.count, what);
  if (got.size() != want.count) return;
#pragma clang loop vectorize(disable) interleave(disable) unroll(disable)
  for (size_t i = 0; i < want.count; ++i) {
    CheckText(got[i] == want.numbers[i], what);
  }
}

#if !defined(LINES) && !defined(NUMBERS)

// The kinds of byte of a value: any digit, two that part numbers, and any that
// no number has. In a longer value a digit may also be itself, so that crux
// need not solve for each of many.
constexpr std::string_view kKinds = "d \t?";

// Adds the value of `shape`, a kind for each byte, to `text`.
Expected AddValue(std::string_view shape, WrittenText &text) {
  Expected want;
  for (size_t i = 0; i < shape.size();) {
    if (shape[i] == ' ' || shape[i] == '\t') {
      text.Add(shape[i++]);
      continue;
    }
    uint64_t number = 0;
    for (; i < shape.size() && shape[i] != ' ' && shape[i] != '\t'; ++i) {
      number *= kDecimal;
      if (shape[i] == 'd') {
        number += text.AddNumber(1);
      } else if (shape[i] == '?') {
        text.AddNoDigit();
        want.understood = false;
      } else {
        text.Add(shape[i]);
        number += DigitValue(shape[i]);
      }
    }
    want.Add(number);
  }
  return want;
}

void ProvePids(std::string_view shape) {
  if (!IsOfThisRun()) return;
  WrittenText text;
  text.Add("Pid:\t1\nNSpid:");
  Expected want = AddValue(shape, text);
  text.Add("\nNSsid:\t2");

  absl::StatusOr<std::optional<std::vector<uint32_t>>> pids =
      ParseNsPids(ExactText(text).view());

  CheckText(pids.ok() == want.understood, "pids-verdict");
#ifdef VACUITY_ACCEPT
  CheckText(!pids.ok(), "vacuity-accept");
#endif
#ifdef VACUITY_REFUSE
  CheckText(pids.ok(), "vacuity-refuse");
#endif
  if (!pids.ok() || !want.understood) return;
  CheckText(pids->has_value(), "pids-there");
  if (pids->has_value()) CheckNumbers(**pids, want, "pids");
}

// Each shape of `size` bytes.
void ProveShapes(size_t size) {
  size_t count = 1;
  for (size_t i = 0; i < size; ++i) count *= kKinds.size();
  for (size_t number = 0; number < count; ++number) {
    WrittenText shape;
    for (size_t i = 0, rest = number; i < size; ++i, rest /= kKinds.size()) {
      shape.Add(kKinds[rest % kKinds.size()]);
    }
    ProvePids(shape.view());
  }
}

void ProveNoPids(size_t size) {
  if (!IsOfThisRun()) return;
  WrittenText text;
  text.AddWord(size);
  AssumeText(!text.view().starts_with("NSpid:"));
  absl::StatusOr<std::optional<std::vector<uint32_t>>> pids =
      ParseNsPids(ExactText(text).view());
  CheckText(pids.ok() && !pids->has_value(), "no-pids");
}

#else

// The lines of a status file, a character for each: 'U', 'G' and 'C' are the
// three that count, 'o' is another.
struct StatusFile {
  std::string_view lines = "UGC";
  size_t uids = 4;
  size_t groups = 1;
  size_t capability_digits = 2;
  char wrong = ' ';  // The line whose first number has a byte that is no digit.
};

constexpr size_t kUids = 4;

// Adds `count` numbers of one digit, each after a tab.
Expected AddNumbers(size_t count, WrittenText &text) {
  Expected want;
  for (size_t i = 0; i < count; ++i) {
    text.Add('\t');
    want.Add(text.AddNumber(1));
  }
  return want;
}

bool Has(std::string_view lines, char line) {
  return lines.find(line) != std::string_view::npos;
}

void ProveStatus(const StatusFile &file) {
  if (!IsOfThisRun()) return;
  WrittenText text;
  Expected uids;
  Expected groups;
  uint64_t capabilities = 0;
  for (char line : file.lines) {
    if (line == 'U') {
      text.Add("Uid:");
      uids = AddNumbers(file.uids, text);
    } else if (line == 'G') {
      text.Add("Groups:");
      groups = AddNumbers(file.groups, text);
    } else if (line == 'C') {
      text.Add("CapEff:\t");
      capabilities = text.AddNumber(file.capability_digits, kHex);
    } else {
      text.Add("Gid:\t");
      text.AddWord(1);
    }
    if (line == file.wrong) text.AddNoDigit(line == 'C' ? kHex : kDecimal);
    text.Add('\n');
  }
  bool whole = Has(file.lines, 'U') && Has(file.lines, 'G') &&
               Has(file.lines, 'C') && file.uids == kUids &&
               file.capability_digits != 0 && file.wrong == ' ';

  absl::StatusOr<ProcCredentials> read =
      ParseProcStatus(ExactText(text).view());

  CheckText(read.ok() == whole, "status-verdict");
#ifdef VACUITY_ACCEPT
  CheckText(!read.ok(), "vacuity-accept");
#endif
#ifdef VACUITY_REFUSE
  CheckText(read.ok(), "vacuity-refuse");
#endif
  if (!read.ok() || !whole) return;
  CheckText(read->fsuid == uids.numbers[kUids - 1], "status-fsuid");
  CheckNumbers(read->groups, groups, "status-groups");
  CheckText(read->cap_effective.ToKernel() == capabilities,
            "status-capabilities");
}

#ifdef LINES
void ProveStatusFiles() {
  for (std::string_view lines : {"UGC", "UCG", "GUC", "GCU", "CUG", "CGU",
                                 "oUoGoCo", "UG", "UC", "GC", "o", ""}) {
    ProveStatus({.lines = lines});
  }
}
#else
void ProveStatusFiles() {
  for (size_t uids = 0; uids <= kUids + 1; ++uids) ProveStatus({.uids = uids});
  constexpr size_t kMostGroups = 3;  // chosen: more than two are alike
  for (size_t groups = 0; groups <= kMostGroups; ++groups) {
    ProveStatus({.groups = groups});
  }
  constexpr size_t kSetDigits = 16;  // render_cap_t, fs/proc/array.c
  for (size_t digits : {size_t{0}, size_t{1}, kSetDigits}) {
    ProveStatus({.capability_digits = digits});
  }
  for (char wrong : {'U', 'G', 'C'}) ProveStatus({.wrong = wrong});
}
#endif  // LINES

#endif  // !LINES && !NUMBERS

}  // namespace
}  // namespace dcfs

int main() {
#if defined(LINES) || defined(NUMBERS)
  dcfs::ProveStatusFiles();
#else
  constexpr size_t kFewBytes = 3;  // chosen: each kind of byte beside each
  for (size_t size = 0; size <= kFewBytes; ++size) dcfs::ProveShapes(size);
  dcfs::ProvePids("\td19430d\tdd\td");
  dcfs::ProvePids("\t429496729d");
  constexpr size_t kMostOther = 7;  // one more than the line's name has
  for (size_t size = 0; size <= kMostOther; ++size) dcfs::ProveNoPids(size);
#endif
  return 0;
}
