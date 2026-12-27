// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "bedrock/proc_status.h"

#include <sys/stat.h>
#include <sys/types.h>

#include <cstddef>
#include <cstdint>
#include <iterator>
#include <optional>
#include <string_view>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "bedrock/capability_set.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"

namespace bedrock {
namespace {

// The decimal numbers of a status line's value ("\t0 10 " -> {0, 10}).
absl::StatusOr<std::vector<uint32_t>> Numbers(std::string_view value) {
  std::vector<uint32_t> numbers;
  for (std::string_view number :
       absl::StrSplit(value, absl::ByAnyChar(" \t"), absl::SkipEmpty())) {
    uint32_t parsed = 0;
    if (!absl::SimpleAtoi(number, &parsed)) {
      return InvalidArgumentErrorBuilder()
             << "Not a decimal number in a status file line: " << number;
    }
    numbers.push_back(parsed);
  }
  return numbers;
}

constexpr uint64_t kPfKthread = 0x00200000;

// The PF_ flags in `stat`, the contents of a task's stat file.
absl::StatusOr<uint64_t> TaskFlags(std::string_view stat) {
  // proc_pid_stat(5): the flags are field 9, and the name, field 2, stands in
  // parentheses and may hold any byte.
  constexpr size_t kFlagsAfterName = 9 - 3;
  size_t name_end = stat.rfind(')');
  uint64_t flags = 0;
  if (name_end != std::string_view::npos) {
    std::vector<std::string_view> fields =
        absl::StrSplit(stat.substr(name_end + 1), ' ', absl::SkipEmpty());
    if (fields.size() > kFlagsAfterName &&
        absl::SimpleAtoi(fields[kFlagsAfterName], &flags)) {
      return flags;
    }
  }
  return InvalidArgumentErrorBuilder() << "Not a task's stat file: " << stat;
}

}  // namespace

// The kernel writes these lines for every task (proc_pid_status:
// task_state's "Uid:" (real, effective, saved, filesystem) and "Groups:",
// task_cap's "CapEff:", fs/proc/array.c:188, :198 and :327 (Linux
// v7.3-rc7)), in decimal but the capabilities in hex; anything else is not
// a status file.
// Pinned: StatusFactsTest.AStatusShowsUidsGroupsAndCapabilities
absl::StatusOr<ProcCredentials> ParseProcStatus(std::string_view status) {
  std::optional<std::vector<uint32_t>> uids;
  std::optional<std::vector<uint32_t>> groups;
  std::optional<CapabilitySet> cap_effective;
  for (std::string_view line : absl::StrSplit(status, '\n')) {
    if (absl::ConsumePrefix(&line, "Uid:")) {
      ASSIGN_OR_RETURN(uids, Numbers(line));
    } else if (absl::ConsumePrefix(&line, "Groups:")) {
      ASSIGN_OR_RETURN(groups, Numbers(line));
    } else if (absl::ConsumePrefix(&line, "CapEff:")) {
      uint64_t bits = 0;
      if (!absl::SimpleHexAtoi(absl::StripAsciiWhitespace(line), &bits)) {
        return InvalidArgumentErrorBuilder()
               << "Not a hex capability set in a status file's CapEff line: "
               << line;
      }
      cap_effective = CapabilitySet::FromKernel(bits);
    }
  }
  if (!uids.has_value() || uids->size() != 4) {
    return InvalidArgumentErrorBuilder()
           << "A status file without a Uid line of four uids";
  }
  if (!groups.has_value()) {
    return InvalidArgumentErrorBuilder() << "A status file with no Groups line";
  }
  if (!cap_effective.has_value()) {
    return InvalidArgumentErrorBuilder() << "A status file with no CapEff line";
  }
  return ProcCredentials{
      .fsuid = (*uids)[3],
      .groups = std::vector<gid_t>(groups->begin(), groups->end()),
      .cap_effective = *cap_effective};
}

absl::StatusOr<std::optional<std::vector<uint32_t>>> ParseNsPids(
    std::string_view status) {
  for (std::string_view line : absl::StrSplit(status, '\n')) {
    if (absl::ConsumePrefix(&line, "NSpid:")) return Numbers(line);
  }
  return std::nullopt;
}

absl::StatusOr<bool> IsKernelThreadStat(std::string_view stat) {
  ASSIGN_OR_RETURN(uint64_t flags, TaskFlags(stat));
  return (flags & kPfKthread) != 0;
}

absl::StatusOr<bool> ShowsItsOwnSyscallStat(std::string_view stat) {
  constexpr uint64_t kPfIoWorker = 0x10;
  constexpr uint64_t kPfUserWorker = 0x4000;
  ASSIGN_OR_RETURN(uint64_t flags, TaskFlags(stat));
  return (flags & (kPfKthread | kPfIoWorker | kPfUserWorker)) == 0;
}

absl::StatusOr<std::optional<ProcSyscall>> ParseProcSyscall(
    std::string_view text) {
  text = absl::StripAsciiWhitespace(text);
  if (text == "running") return std::nullopt;
  std::vector<std::string_view> words = absl::StrSplit(text, ' ');
  ProcSyscall call;
  bool understood = absl::SimpleAtoi(words[0], &call.number);
  // Then the arguments, but of no call, the stack pointer and the program
  // counter.
  size_t arguments = call.number == -1 ? 0 : call.args.size();
  constexpr size_t kOtherWords = 3;
  understood = understood && words.size() == arguments + kOtherWords;
  for (size_t i = 0; understood && i < arguments; ++i) {
    understood = absl::SimpleHexAtoi(words[i + 1], &call.args[i]);
  }
  if (understood) return call;
  return InvalidArgumentErrorBuilder() << "Not a task's syscall file: " << text;
}

absl::StatusOr<bool> IdMapMaps(std::string_view map_text, uint32_t outer_id) {
  // The columns of an id map line: inside, outside, count.
  constexpr size_t kMapColumns = 3;
  constexpr size_t kOutsideColumn = 1;
  constexpr size_t kCountColumn = 2;
  for (std::string_view line :
       absl::StrSplit(map_text, '\n', absl::SkipWhitespace())) {
    ASSIGN_OR_RETURN(std::vector<uint32_t> fields, Numbers(line));
    if (fields.size() != kMapColumns) {
      return InvalidArgumentErrorBuilder()
             << "Not three numbers in an id map line: " << line;
    }
    // [outside, outside + count) in 64 bits: a range may end at 2^32.
    uint64_t first = fields[kOutsideColumn];
    uint64_t end = first + fields[kCountColumn];
    if (outer_id >= first && outer_id < end) return true;
  }
  return false;
}

absl::StatusOr<bool> ListsIdmappedOverlay(std::string_view mountinfo) {
  // A line's fields: the sixth is the mount's options, then come optional ones,
  // "-", and the type.
  constexpr size_t kMountOptions = 5;
  for (std::string_view line :
       absl::StrSplit(mountinfo, '\n', absl::SkipWhitespace())) {
    std::vector<std::string_view> fields = absl::StrSplit(line, ' ');
    auto separator = absl::c_find(fields, "-");
    if (separator - fields.begin() <= ptrdiff_t{kMountOptions} ||
        fields.end() - separator < 2) {
      return InvalidArgumentErrorBuilder() << "Not a mountinfo line: " << line;
    }
    std::vector<std::string_view> options =
        absl::StrSplit(fields[kMountOptions], ',');
    if (*std::next(separator) == "overlay" &&
        absl::c_linear_search(options, "idmapped")) {
      return true;
    }
  }
  return false;
}

absl::StatusOr<bool> InInitUserNamespace() {
  // USER_NS_INIT_INO; the sysroot's <linux/nsfs.h> (6.12) predates it. Its
  // NS_GET_PARENT cannot stand in: it fails with EPERM in every user
  // namespace, not only the init one (kernel_facts_test's
  // NsGetParentFailsWithEpermInEveryUserNamespace).
  constexpr ino_t kInitUserNamespaceInode = 0xEFFFFFFDU;
  ASSIGN_OR_RETURN(struct stat mine, syscalls::stat("/proc/self/ns/user"));
  return mine.st_ino == kInitUserNamespaceInode;
}

}  // namespace bedrock
