// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/uml_host_procs.h"

#include <fcntl.h>
#include <sys/types.h>

#include <cstddef>
#include <cstdint>
#include <deque>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "absl/container/flat_hash_set.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/testonly/files.h"

namespace dcfs {
namespace {

// utime and stime are the 14th and 15th fields of stat; the state is the 3rd,
// the first after the name, so they are the 12th and 13th after it.
constexpr std::size_t kUtimeAfterName = 11;
constexpr std::size_t kStimeAfterName = 12;
// minflt and majflt are fields 10 and 12 (not the children's, 11 and 13).
constexpr std::size_t kMinFltAfterName = 7;
constexpr std::size_t kMajFltAfterName = 9;
// The start time is field 22.
constexpr std::size_t kStartAfterName = 19;

// One read of at most kHostProcReadBytes of `path`: a /proc file is made whole
// by its one read, or it is too long to want.
absl::StatusOr<std::string> ReadProcFile(std::string_view path) {
  absl::StatusOr<FileDescriptor> fd =
      BackingOpenat(DirFd::kCwd, path, O_RDONLY);
  if (!fd.ok()) return fd.status();
  std::string text(kHostProcReadBytes, '\0');
  absl::StatusOr<std::size_t> got = BackingRead(*fd, text.data(), text.size());
  if (!got.ok()) return got.status();
  text.resize(*got);
  return text;
}

std::string Why(const absl::Status &status) {
  return absl::StatusCodeToString(status.code());
}

void Note(HostProcSample *sample, std::string_view field,
          const absl::Status &status) {
  sample->notes.push_back(absl::StrCat(field, ": ", Why(status)));
}

// Reads the children of one task into `children`; a failure is noted on
// `sample`, the process's own.
void ScanTask(const std::string &task, HostProcSample *sample,
              std::vector<pid_t> *children) {
  absl::StatusOr<std::string> text =
      ReadProcFile(absl::StrCat(task, "/children"));
  if (!text.ok()) {
    Note(sample, "children", text.status());
    return;
  }
  for (std::string_view word :
       absl::StrSplit(*text, absl::ByAnyChar(" \n"), absl::SkipEmpty())) {
    int32_t child = 0;
    if (absl::SimpleAtoi(word, &child) && child > 0) children->push_back(child);
  }
}

// Reads `pid` and its tasks; the task directory failing is noted too.
HostProcSample ReadSample(std::string_view proc, pid_t pid,
                          std::vector<pid_t> *children) {
  HostProcSample sample = {.pid = pid};
  std::string base = absl::StrCat(proc, "/", pid);
  absl::StatusOr<std::string> stat = ReadProcFile(absl::StrCat(base, "/stat"));
  if (!stat.ok()) {
    Note(&sample, "stat", stat.status());
  } else if (std::optional<HostProcStat> parsed = ParseHostProcStat(*stat);
             parsed.has_value()) {
    sample.comm = parsed->comm;
    sample.state = parsed->state;
    sample.cpu_ticks = parsed->cpu_ticks;
    sample.start_ticks = parsed->start_ticks;
    sample.min_faults = parsed->min_faults;
    sample.maj_faults = parsed->maj_faults;
  } else {
    sample.notes.emplace_back("stat: unparsable");
  }
  absl::StatusOr<std::string> syscall =
      ReadProcFile(absl::StrCat(base, "/syscall"));
  if (syscall.ok()) {
    sample.syscall = std::string(absl::StripTrailingAsciiWhitespace(*syscall));
  } else {
    Note(&sample, "syscall", syscall.status());
  }
  absl::StatusOr<std::string> wchan =
      ReadProcFile(absl::StrCat(base, "/wchan"));
  if (wchan.ok()) {
    sample.wchan = std::string(absl::StripTrailingAsciiWhitespace(*wchan));
  } else {
    Note(&sample, "wchan", wchan.status());
  }
  std::string tasks = absl::StrCat(base, "/task");
  absl::StatusOr<std::vector<std::string>> tids = ListDirectory(tasks);
  if (!tids.ok()) {
    Note(&sample, "task", tids.status());
    return sample;
  }
  for (const std::string &tid : *tids) {
    ScanTask(absl::StrCat(tasks, "/", tid), &sample, children);
  }
  return sample;
}

std::string Or(std::string_view text, std::string_view none) {
  return std::string(text.empty() ? none : text);
}

// The last word of a syscall line that has a program counter.
std::string Rip(const HostProcSample &sample) {
  if (sample.syscall.empty() || sample.syscall == "running") return "-";
  return std::string(
      sample.syscall.substr(sample.syscall.find_last_of(' ') + 1));
}

std::string Count(std::optional<int64_t> count) {
  return count.has_value() ? absl::StrCat(*count) : "?";
}

std::string Seconds(std::optional<double> seconds) {
  return seconds.has_value() ? absl::StrFormat("%.2f", *seconds) : "?";
}

std::optional<double> TickSeconds(std::optional<int64_t> ticks) {
  if (!ticks.has_value()) return std::nullopt;
  return static_cast<double>(*ticks) / kClockTicksPerSecond;
}

std::string Line(const HostProcSample &sample, const HostProcSample &root,
                 std::optional<double> root_age_seconds) {
  std::optional<double> cpu = TickSeconds(sample.cpu_ticks);
  std::optional<double> start = TickSeconds(sample.start_ticks);
  std::optional<double> root_start = TickSeconds(root.start_ticks);
  std::optional<double> age;
  if (root_age_seconds.has_value() && start.has_value() &&
      root_start.has_value()) {
    age = *root_age_seconds - (*start - *root_start);
  }
  std::string share = "?";
  if (age.has_value() && *age > 0 && cpu.has_value()) {
    share = absl::StrFormat("%.2f", *cpu / *age);
  }
  std::string notes =
      sample.notes.empty()
          ? ""
          : absl::StrCat(" notes=[", absl::StrJoin(sample.notes, "; "), "]");
  return absl::StrCat(
      "UML-HOST-PROC pid=", sample.pid, " comm=", Or(sample.comm, "?"),
      " state=", std::string(1, sample.state),
      " syscall=", Or(sample.syscall, "?"), " wchan=", Or(sample.wchan, "?"),
      " rip=", Rip(sample), " min_flt=", Count(sample.min_faults),
      " maj_flt=", Count(sample.maj_faults), " cpu_s=", Seconds(cpu),
      " age_s=", Seconds(age), " share=", share, notes);
}

}  // namespace

std::optional<HostProcStat> ParseHostProcStat(std::string_view stat) {
  std::size_t open = stat.find('(');
  std::size_t close = stat.rfind(')');
  if (open == std::string_view::npos || close == std::string_view::npos ||
      close < open) {
    return std::nullopt;
  }
  std::vector<std::string_view> rest = absl::StrSplit(
      stat.substr(close + 1), absl::ByAnyChar(" \n"), absl::SkipEmpty());
  if (rest.size() <= kStartAfterName || rest[0].size() != 1) {
    return std::nullopt;
  }
  int64_t utime = 0;
  int64_t stime = 0;
  int64_t start = 0;
  int64_t minflt = 0;
  int64_t majflt = 0;
  if (!absl::SimpleAtoi(rest[kMinFltAfterName], &minflt) ||
      !absl::SimpleAtoi(rest[kMajFltAfterName], &majflt) ||
      !absl::SimpleAtoi(rest[kUtimeAfterName], &utime) ||
      !absl::SimpleAtoi(rest[kStimeAfterName], &stime) ||
      !absl::SimpleAtoi(rest[kStartAfterName], &start)) {
    return std::nullopt;
  }
  return HostProcStat{
      .comm = std::string(stat.substr(open + 1, close - open - 1)),
      .state = rest[0][0],
      .cpu_ticks = utime + stime,
      .start_ticks = start,
      .min_faults = minflt,
      .maj_faults = majflt};
}

HostProcSnapshot TakeHostProcSnapshot(std::string_view proc, pid_t root,
                                      std::optional<double> root_age_seconds) {
  HostProcSnapshot snapshot;
  snapshot.root_age_seconds = root_age_seconds;
  absl::flat_hash_set<pid_t> seen = {root};
  std::deque<pid_t> queue = {root};
  while (!queue.empty()) {
    pid_t pid = queue.front();
    queue.pop_front();
    if (snapshot.procs.size() >= kMaxHostProcs) {
      snapshot.truncated = true;
      break;
    }
    std::vector<pid_t> children;
    snapshot.procs.push_back(ReadSample(proc, pid, &children));
    for (pid_t child : children) {
      if (seen.insert(child).second) queue.push_back(child);
    }
  }
  return snapshot;
}

std::vector<std::string> HostProcLines(const HostProcSnapshot &snapshot) {
  std::vector<std::string> lines;
  lines.reserve(snapshot.procs.size() + 1);
  for (const HostProcSample &sample : snapshot.procs) {
    lines.push_back(
        Line(sample, snapshot.procs.front(), snapshot.root_age_seconds));
  }
  if (snapshot.truncated) {
    lines.push_back(absl::StrCat("UML-HOST-PROC truncated at ", kMaxHostProcs,
                                 " processes"));
  }
  return lines;
}

std::string HostCpuLine(std::string_view cpuinfo,
                        std::optional<uint32_t> xsave_bytes) {
  std::string model = "unknown";
  for (std::string_view line : absl::StrSplit(cpuinfo, '\n')) {
    if (!absl::StartsWith(line, "model name")) continue;
    std::size_t colon = line.find(':');
    if (colon == std::string_view::npos) continue;
    model = std::string(absl::StripAsciiWhitespace(line.substr(colon + 1)));
    break;
  }
  std::string text = absl::StrCat("uml_runner: host CPU: ", model);
  if (xsave_bytes.has_value()) {
    absl::StrAppend(&text, ", XSAVE area ", *xsave_bytes, " bytes");
  }
  return absl::StrCat(text, "\n");
}

}  // namespace dcfs
