// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What a task's stat and syscall files say of it (bedrock/proc_status.cc:
// IsKernelThreadStat, ShowsItsOwnSyscallStat and ParseProcSyscall, as they
// are), for crux-llvm.
//
// Proved of the first two, for a pid, a name of up to two bytes, each any,
// and up to 8 fields after it that hold neither a ' ' nor a ')':
// - the file is refused exactly if it has fewer than seven such fields, if the
//   seventh is not a decimal number, or if it has no ')'. So a name that holds
//   parentheses, spaces and numbers moves no field;
// - of any other it is a kernel thread exactly if the flags have PF_KTHREAD,
//   and shows its own call exactly if they have none of PF_KTHREAD,
//   PF_IO_WORKER and PF_USER_WORKER: for any flags of three digits, and for the
//   ten numbers that differ in their last digit around 0x4000, 0x200000 and
//   2^32 - 1.
// Proved of the last, with SYSCALL:
// - "running" has no call;
// - a number of up to three digits with six hex arguments and two more words
//   is that call, for arguments of one and of four digits and for the 16
//   highest of 64 bits, and "-1" with two more words is no call;
// - with any other number of words up to ten it is refused, and with a byte in
//   the number or in an argument that is no digit; so is any one word of up to
//   three bytes, and "running" with any other byte in one place.
// Of all three, that nothing outside the text is read.
//
// Not covered: a sign but that of "-1", an 'x' in an argument but that of its
// "0x", white space other than ' ', more than one space between two words,
// longer names and fields, and a string_view that has no address, of which
// ParseProcSyscall would read a word that is not there (its callers pass a
// std::string).

#include <cstddef>
#include <cstdint>
#include <string_view>

#include "absl/status/statusor.h"
#include "bedrock/proc_status.h"
#include "tools/parser_proof/part.h"
#include "tools/parser_proof/text_harness.h"
#include "tools/parser_proof/written_text.h"
#ifdef SYSCALL
#include <array>
#include <optional>
#endif

namespace dcfs {
namespace {

#ifndef SYSCALL

constexpr size_t kFlagsField = 6;  // the flags', counted from 0 after the name

struct StatFile {
  // The name, a character for each byte: ')' and ' ' are themselves, which crux
  // then knows, and 'x' is any other.
  std::string_view name = "x";
  size_t fields = kFlagsField + 1;
  // The flags: these digits, and then any `digits`.
  std::string_view first = {};
  size_t digits = 1;
  bool wrong = false;  // Whether the flags have a byte that is no digit.
};

void CheckStat(const WrittenText &text, bool understood, uint64_t flags) {
  constexpr uint64_t kThread = 0x00200000;  // PF_KTHREAD
  constexpr uint64_t kIoWorker = 0x10;      // PF_IO_WORKER
  constexpr uint64_t kUserWorker = 0x4000;  // PF_USER_WORKER
  absl::StatusOr<bool> thread = IsKernelThreadStat(ExactText(text).view());
  absl::StatusOr<bool> own = ShowsItsOwnSyscallStat(ExactText(text).view());
  CheckText(thread.ok() == understood, "thread-verdict");
  CheckText(own.ok() == understood, "own-verdict");
#ifdef VACUITY_ACCEPT
  CheckText(!thread.ok(), "vacuity-accept");
#endif
#ifdef VACUITY_REFUSE
  CheckText(thread.ok(), "vacuity-refuse");
#endif
  if (!thread.ok() || !own.ok()) return;
  CheckText(*thread == ((flags & kThread) != 0), "thread");
  CheckText(*own == ((flags & (kThread | kIoWorker | kUserWorker)) == 0),
            "own");
}

void ProveStat(const StatFile &file) {
  WrittenText text;
  text.Add("7 (");
  for (char kind : file.name) {
    char byte = kind == 'x' ? AnyByte() : kind;
    AssumeText(kind != 'x' || (byte != ')' && byte != ' '));
    text.Add(byte);
  }
  text.Add(')');
  uint64_t flags = 0;
  for (size_t i = 0; i < file.fields; ++i) {
    text.Add(' ');
    if (i == kFlagsField) {
      flags = text.AddNumberAfter(file.first, file.digits);
      if (file.wrong) text.AddNoDigit();
    } else {
      text.AddWord(1, ')');
    }
  }
  CheckStat(text, file.fields > kFlagsField && !file.wrong, flags);
}

void ProveStatFiles() {
  for (std::string_view name : {"", "x", ")", " ", "xx", "x)", "x ", ")x", "))",
                                ") ", " x", " )", "  "}) {
    ProveStat({.name = name});
  }
  constexpr size_t kMostFields = 8;
  for (size_t fields = 0; fields <= kMostFields; ++fields) {
    ProveStat({.fields = fields});
  }
  constexpr size_t kFewDigits = 3;
  ProveStat({.digits = kFewDigits});
  // Around 0x4000, 0x200000 and 2^32 - 1.
  for (std::string_view first : {"1638", "209715", "429496729"}) {
    ProveStat({.first = first});
  }
  for (size_t digits : {size_t{0}, size_t{1}}) {
    ProveStat({.digits = digits, .wrong = true});
  }
  // No name.
  constexpr size_t kMostOther = 3;
  for (size_t size = 0; size <= kMostOther; ++size) {
    WrittenText text;
    text.AddWord(size, ')');
    CheckStat(text, /*understood=*/false, 0);
  }
}

#else

constexpr size_t kArguments = 6;
constexpr size_t kOthers = 2;  // the stack pointer and the program counter

struct SyscallFile {
  size_t number_digits = 1;             // 0 for "-1"
  size_t words = kArguments + kOthers;  // after the number
  // An argument: these digits, and then any `argument_digits`.
  std::string_view first = {};
  size_t argument_digits = 1;
  size_t wrong = SIZE_MAX;  // The word that has a byte that is no digit.
};

void CheckRefused(const WrittenText &text) {
  absl::StatusOr<std::optional<ProcSyscall> > call =
      ParseProcSyscall(ExactText(text).view());
  CheckText(!call.ok(), "syscall-refused");
#ifdef VACUITY_REFUSE
  CheckText(call.ok(), "vacuity-refuse");
#endif
}

void ProveCall(const SyscallFile &file) {
  if (!IsOfPart<PART, PARTS>()) return;
  WrittenText text;
  std::array<uint64_t, kArguments> arguments = {};
  bool none = file.number_digits == 0;
  int64_t number = -1;
  if (none) {
    text.Add("-1");
  } else {
    number = static_cast<int64_t>(text.AddNumber(file.number_digits));
  }
  if (file.wrong == 0) text.AddNoDigit();
  for (size_t i = 0; i < file.words; ++i) {
    text.Add(" 0x");
    uint64_t argument =
        text.AddNumberAfter(file.first, file.argument_digits, kHex);
    if (i + 1 == file.wrong) text.AddNoDigit(kHex);
    if (!none && i < kArguments) arguments[i] = argument;
  }
  text.Add('\n');
  if (file.wrong != SIZE_MAX ||
      file.words != (none ? 0 : kArguments) + kOthers) {
    CheckRefused(text);
    return;
  }

  absl::StatusOr<std::optional<ProcSyscall> > call =
      ParseProcSyscall(ExactText(text).view());

  bool there = call.ok() && call->has_value();
  CheckText(there, "syscall-there");
#ifdef VACUITY_ACCEPT
  CheckText(!there, "vacuity-accept");
#endif
  if (!there) return;
  CheckText((*call)->number == number, "syscall-number");
#pragma clang loop vectorize(disable) interleave(disable) unroll(disable)
  for (size_t i = 0; i < kArguments; ++i) {
    CheckText((*call)->args[i] == arguments[i], "syscall-argument");
  }
}

void ProveRunning(std::string_view end) {
  if (!IsOfPart<PART, PARTS>()) return;
  WrittenText text;
  text.Add("running");
  text.Add(end);
  absl::StatusOr<std::optional<ProcSyscall> > call =
      ParseProcSyscall(ExactText(text).view());
  CheckText(call.ok() && !call->has_value(), "syscall-running");
}

void ProveSyscallFiles() {
  constexpr size_t kNumberDigits = 3;  // the calls of x86-64 have up to three
  for (size_t digits = 0; digits <= kNumberDigits; ++digits) {
    ProveCall({.number_digits = digits,
               .words = (digits == 0 ? 0 : kArguments) + kOthers});
  }
  constexpr size_t kMostWords = 9;
  for (size_t words = 0; words <= kMostWords; ++words) {
    ProveCall({.words = words});
    ProveCall({.number_digits = 0, .words = words});
  }
  constexpr size_t kFewDigits = 4;
  ProveCall({.argument_digits = kFewDigits});
  ProveCall({.first = "fffffffffffffff"});  // and one: 64 bits
  for (size_t wrong = 0; wrong <= kArguments; ++wrong) {
    ProveCall({.wrong = wrong});
  }
  ProveRunning("");
  ProveRunning("\n");
  constexpr size_t kMostOther = 3;
  for (size_t size = 0; size <= kMostOther; ++size) {
    WrittenText text;
    text.AddWord(size);
    CheckRefused(text);
  }
  constexpr std::string_view kRunning = "running";
  for (size_t other = 0; other < kRunning.size(); ++other) {
    WrittenText text;
    text.Add(kRunning.substr(0, other));
    text.AddWord(1, kRunning[other]);
    text.Add(kRunning.substr(other + 1));
    CheckRefused(text);
  }
}

#endif  // SYSCALL

}  // namespace
}  // namespace dcfs

int main() {
#ifdef SYSCALL
  dcfs::ProveSyscallFiles();
#else
  dcfs::ProveStatFiles();
#endif
  return 0;
}
