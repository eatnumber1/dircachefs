// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/guest/daemon_calls.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/no_destructor.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "re2/re2.h"

namespace dcfs {
namespace {

constexpr std::array<CallKind, 8> kKinds = {
    CallKind::kBacking, CallKind::kProcfd,   CallKind::kOther,
    CallKind::kCache,   CallKind::kProc,     CallKind::kFuse,
    CallKind::kLog,     CallKind::kSanitizer};

// The calls whose object is their first argument, a descriptor: a string in
// their line is data.
constexpr auto kOfDescriptors =
    std::to_array<std::string_view>({"poll",
                                     "read",
                                     "write",
                                     "readv",
                                     "writev",
                                     "pread64",
                                     "pwrite64",
                                     "pwritev2",
                                     "close",
                                     "fsync",
                                     "fdatasync",
                                     "fstat",
                                     "fstatfs",
                                     "ioctl",
                                     "getdents64",
                                     "getdents",
                                     "copy_file_range",
                                     "fallocate",
                                     "ftruncate",
                                     "fchmod",
                                     "fchown",
                                     "flistxattr",
                                     "fgetxattr",
                                     "fsetxattr",
                                     "fremovexattr",
                                     "lseek",
                                     "syncfs",
                                     "fcntl",
                                     "flock",
                                     "sendfile",
                                     "splice",
                                     "fadvise64",
                                     "readahead",
                                     "dup",
                                     "dup2",
                                     "dup3",
                                     "mmap",
                                     "msync"});

std::string_view NameOf(CallKind kind) {
  switch (kind) {
    case CallKind::kBacking:
      return "backing";
    case CallKind::kProcfd:
      return "procfd";
    case CallKind::kOther:
      return "other";
    case CallKind::kCache:
      return "cache";
    case CallKind::kProc:
      return "proc";
    case CallKind::kFuse:
      return "fuse";
    case CallKind::kDiskStat:
      return "diskstat";
    case CallKind::kLog:
      return "log";
    case CallKind::kSanitizer:
      return "sanitizer";
  }
}

bool IsUnder(std::string_view path, std::string_view directory) {
  return absl::ConsumePrefix(&path, directory) &&
         (path.empty() || path.starts_with('/'));
}

CallKind KindOfPath(std::string_view path, const DaemonPaths &paths) {
  static const absl::NoDestructor<RE2> kProcfd(
      R"(/proc/(?:self|\d+)/fd(?:/.*)?)");
  if (IsUnder(path, paths.source) || path == "/") return CallKind::kBacking;
  if (IsUnder(path, paths.cache)) return CallKind::kCache;
  if (RE2::FullMatch(path, *kProcfd)) return CallKind::kProcfd;
  if (IsUnder(path, "/proc")) return CallKind::kProc;
  if (path == "/dev/fuse") return CallKind::kFuse;
  return CallKind::kOther;
}

CallKind KindOfDescriptor(std::string_view path, const DaemonPaths &paths) {
  bool of_the_source = path.starts_with('/') && !IsUnder(path, "/proc") &&
                       !IsUnder(path, "/dev") && !IsUnder(path, paths.cache);
  return of_the_source ? CallKind::kBacking : KindOfPath(path, paths);
}

// `line` without the pid before it.
std::optional<DaemonCall> CallIn(std::string_view line,
                                 const DaemonPaths &paths) {
  static const absl::NoDestructor<RE2> kName(R"(^([a-z_0-9]+)\()");
  static const absl::NoDestructor<RE2> kDescriptor(
      R"(^(?:[a-z_0-9]+\(|poll\(\[\{fd=)\d+<([^>]*)>)");
  static const absl::NoDestructor<RE2> kQuoted(R"re("((?:[^"\\]|\\.)*)")re");
  static const absl::NoDestructor<RE2> kError(R"( = -1 (E[A-Z0-9]+))");
  static const absl::NoDestructor<RE2> kLogged(R"(^writev?\(2<)");
  static const absl::NoDestructor<RE2> kCounters(R"(/sys/devices/.*/stat)");
  DaemonCall call;
  if (!RE2::PartialMatch(line, *kName, &call.name)) return std::nullopt;
  std::string descriptor;
  RE2::PartialMatch(line, *kDescriptor, &descriptor);
  if (call.name == "mmap" && descriptor.empty()) return std::nullopt;
  std::string quoted;
  RE2::PartialMatch(line, *kQuoted, &quoted);
  RE2::PartialMatch(line, *kError, &call.error);
  if (RE2::PartialMatch(line, *kLogged)) {
    call.kind = CallKind::kLog;
  } else if (call.name == "pread64" && RE2::FullMatch(descriptor, *kCounters)) {
    call.kind = CallKind::kDiskStat;
  } else if (quoted.starts_with('/') &&
             !absl::c_linear_search(kOfDescriptors, call.name)) {
    call.kind = KindOfPath(quoted, paths);
  } else {
    call.kind = KindOfDescriptor(descriptor, paths);
  }
  return call;
}

// The calls of a probe of UBSan's.
constexpr size_t kProbeCalls = 6;

// Whether `lines` start with one: a pipe, made non-blocking, 16 bytes into it,
// and both ends closed.
bool IsProbe(std::span<const std::string> lines) {
  static const absl::NoDestructor<RE2> kPipe(
      R"(pipe2\(\[(\d+)<pipe:\[\d+\]>, (\d+)<pipe:\[\d+\]>\], 0\) += 0)");
  if (lines.size() < kProbeCalls) return false;
  std::string reader;
  std::string writer;
  if (!RE2::FullMatch(lines[0], *kPipe, &reader, &writer)) return false;
  std::string of_writer = absl::StrCat(writer, R"(<pipe:\[\d+\]>)");
  std::array<std::string, kProbeCalls - 1> rest = {
      absl::StrCat(R"(fcntl\()", of_writer, R"(, F_GETFL\) += 0x.*)"),
      absl::StrCat(R"(fcntl\()", of_writer,
                   R"(, F_SETFL, O_WRONLY\|O_NONBLOCK\) += 0)"),
      absl::StrCat(R"(write\()", of_writer, R"(, .*, 16\) += 16)"),
      absl::StrCat(R"(close\()", reader, R"(<pipe:\[\d+\]>\) += 0)"),
      absl::StrCat(R"(close\()", of_writer, R"(\) += 0)")};
  for (size_t i = 0; i < rest.size(); ++i) {
    if (!RE2::FullMatch(lines[i + 1], rest[i])) return false;
  }
  return true;
}

}  // namespace

std::string DaemonCall::Line() const {
  return absl::StrCat(name, "(", NameOf(kind), ")", error.empty() ? "" : " !",
                      error);
}

std::vector<DaemonCall> DaemonCallsIn(std::string_view log,
                                      const DaemonPaths &paths, bool ubsan) {
  static const absl::NoDestructor<RE2> kPid(R"(^(?:\[pid +\d+\] |\d+ +))");
  std::vector<std::string> lines;
  std::vector<DaemonCall> calls;
  for (std::string_view line : absl::StrSplit(log, '\n')) {
    RE2::Consume(&line, *kPid);
    std::optional<DaemonCall> call = CallIn(line, paths);
    if (!call.has_value()) continue;
    lines.emplace_back(line);
    calls.push_back(*call);
  }
  if (!ubsan) return calls;
  for (size_t i = 0; i < calls.size();) {
    if (!IsProbe(std::span(lines).subspan(i))) {
      ++i;
      continue;
    }
    for (DaemonCall &call : std::span(calls).subspan(i, kProbeCalls)) {
      call.kind = CallKind::kSanitizer;
    }
    i += kProbeCalls;
  }
  return calls;
}

std::vector<std::string> GoldenLines(std::span<const DaemonCall> calls) {
  std::vector<std::string> lines;
  for (const DaemonCall &call : calls) {
    if (call.kind == CallKind::kBacking || call.kind == CallKind::kProcfd ||
        call.kind == CallKind::kOther) {
      lines.push_back(call.Line());
    }
  }
  return lines;
}

CallCounts CountCalls(std::span<const DaemonCall> calls) {
  CallCounts counts = {{"sync", 0}};
  for (CallKind kind : kKinds) counts[NameOf(kind)] = 0;
  for (const DaemonCall &call : calls) {
    if (call.kind == CallKind::kDiskStat) continue;
    ++counts[NameOf(call.kind)];
    if (call.name == "fsync" || call.name == "fdatasync" ||
        call.name == "syncfs") {
      ++counts["sync"];
    }
  }
  return counts;
}

std::vector<std::string> BudgetProblems(std::string_view budgets,
                                        std::string_view operation,
                                        const CallCounts &counts) {
  constexpr size_t kMost = 2;  // the word of a line
  std::vector<std::string> problems;
  bool budgeted = false;
  for (std::string_view line : absl::StrSplit(budgets, '\n')) {
    std::vector<std::string_view> words =
        absl::StrSplit(line, ' ', absl::SkipEmpty());
    if (words.empty() || words[0] != operation) continue;
    budgeted = true;
    int64_t most = 0;
    if (words.size() <= kMost || !absl::SimpleAtoi(words[kMost], &most)) {
      problems.push_back(absl::StrCat("no budget: ", line));
      continue;
    }
    auto count = counts.find(words[1]);
    if (count == counts.end()) {
      problems.push_back(
          absl::StrCat(operation, " ", words[1], ": it was not counted"));
    } else if (count->second > most) {
      problems.push_back(absl::StrCat(
          operation, " ", words[1], ": count rose from ", most, " to ",
          count->second,
          "; raising a budget is a deliberate edit of syscall_budgets.txt "
          "whose commit says why"));
    }
  }
  if (!budgeted) {
    problems.push_back(absl::StrCat(operation, ": it has no budget"));
  }
  return problems;
}

}  // namespace dcfs
