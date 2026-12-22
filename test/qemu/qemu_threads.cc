// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/qemu_threads.h"

#include <fcntl.h>
#include <sys/types.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/container/flat_hash_map.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_split.h"
#include "absl/time/time.h"
#include "dcfs/backing_syscalls.h"
#include "dcfs/fd.h"
#include "dcfs/proc_file.h"
#include "dcfs/syscalls.h"

namespace dcfs {
namespace {

// The fields of stat after the name's closing bracket: the state is the
// first, utime and stime (fields 14 and 15) are the 12th and 13th.
constexpr size_t kUtimeAfterName = 11;
constexpr size_t kStimeAfterName = 12;
// A vCPU's name is "CPU " and a number before the accelerator.
constexpr std::string_view kVcpuPrefix = "CPU ";
// The stamp of a kernel line: "[" spaces seconds "." fraction "]".
constexpr std::string_view kStampOpen = "[";

std::optional<int64_t> Number(std::string_view text) {
  int64_t value = 0;
  if (!absl::SimpleAtoi(text, &value)) return std::nullopt;
  return value;
}

std::string Field(const std::optional<int64_t> &value) {
  return value.has_value() ? absl::StrCat(*value) : "?";
}

// Fills `thread`'s state and times from the text of its stat.
void ParseStat(std::string_view stat, QemuThread &thread) {
  size_t open = stat.find('(');
  size_t close = stat.rfind(')');
  if (open == std::string_view::npos || close == std::string_view::npos) {
    return;
  }
  thread.comm = std::string(stat.substr(open + 1, close - open - 1));
  std::vector<std::string_view> rest =
      absl::StrSplit(absl::StripAsciiWhitespace(stat.substr(close + 1)), ' ');
  if (!rest.empty() && !rest[0].empty()) thread.state = rest[0][0];
  if (rest.size() > kStimeAfterName) {
    thread.utime_ticks = Number(rest[kUtimeAfterName]);
    thread.stime_ticks = Number(rest[kStimeAfterName]);
  }
}

// Fills the schedstat fields: run time, run-queue wait, slices.
void ParseSchedstat(std::string_view text, QemuThread &thread) {
  std::vector<std::string_view> words =
      absl::StrSplit(absl::StripAsciiWhitespace(text), ' ', absl::SkipEmpty());
  constexpr size_t kFields = 3;
  if (words.size() < kFields) return;
  thread.run_ns = Number(words[0]);
  thread.wait_ns = Number(words[1]);
  thread.slices = Number(words[2]);
}

// The tids of the task directory `tasks`, in numeric order.
absl::StatusOr<std::vector<pid_t>> ListTids(std::string_view tasks) {
  absl::StatusOr<FileDescriptor> dir =
      BackingOpenat(DirFd::Cwd(), tasks, O_RDONLY | O_DIRECTORY);
  if (!dir.ok()) return dir.status();
  std::vector<pid_t> tids;
  constexpr size_t kBufferBytes = 8192;
  std::vector<char> buffer(kBufferBytes);
  for (;;) {
    absl::StatusOr<ssize_t> got =
        BackingGetdents64(*dir, buffer.data(), buffer.size());
    if (!got.ok()) return got.status();
    if (*got == 0) break;
    for (ssize_t at = 0; at < *got;) {
      const auto *entry = reinterpret_cast<const syscalls::linux_dirent64 *>(
          buffer.data() + at);
      at += entry->d_reclen;
      int32_t tid = 0;
      if (absl::SimpleAtoi(std::string_view(entry->d_name), &tid)) {
        tids.push_back(tid);
      }
    }
  }
  absl::c_sort(tids);
  return tids;
}

// What `now`'s CPU ticks and, if both were read, its run time and wait grew
// by since `then`, as the fields a line ends with.
std::string Growth(const QemuThread &now, const QemuThread &then) {
  std::string fields;
  if (now.utime_ticks && now.stime_ticks && then.utime_ticks &&
      then.stime_ticks) {
    absl::StrAppend(&fields, " d_cpu_ticks=",
                    *now.utime_ticks + *now.stime_ticks - *then.utime_ticks -
                        *then.stime_ticks);
  }
  if (now.run_ns && then.run_ns && now.wait_ns && then.wait_ns) {
    absl::StrAppend(&fields, " d_run_ns=", *now.run_ns - *then.run_ns,
                    " d_wait_ns=", *now.wait_ns - *then.wait_ns);
  }
  return fields;
}

}  // namespace

bool IsVcpuThread(std::string_view comm) {
  if (!absl::StartsWith(comm, kVcpuPrefix)) return false;
  comm.remove_prefix(kVcpuPrefix.size());
  size_t slash = comm.find('/');
  if (slash == std::string_view::npos || slash == 0 ||
      slash + 1 >= comm.size()) {
    return false;
  }
  return std::all_of(comm.begin(), comm.begin() + static_cast<ptrdiff_t>(slash),
                     [](char c) { return absl::ascii_isdigit(c); });
}

absl::StatusOr<std::vector<QemuThread>> ReadQemuThreads(std::string_view proc,
                                                        pid_t pid) {
  std::string tasks = absl::StrCat(proc, "/", pid, "/task");
  absl::StatusOr<std::vector<pid_t>> tids = ListTids(tasks);
  if (!tids.ok()) return tids.status();
  std::vector<QemuThread> threads;
  for (pid_t tid : *tids) {
    QemuThread thread = {.tid = tid};
    std::string base = absl::StrCat(tasks, "/", tid);
    if (absl::StatusOr<std::string> stat =
            ReadProcFile(absl::StrCat(base, "/stat"));
        stat.ok()) {
      ParseStat(*stat, thread);
    }
    if (absl::StatusOr<std::string> sched =
            ReadProcFile(absl::StrCat(base, "/schedstat"));
        sched.ok()) {
      ParseSchedstat(*sched, thread);
    }
    threads.push_back(std::move(thread));
  }
  return threads;
}

std::string_view WithoutKernelStamp(std::string_view line) {
  if (!absl::StartsWith(line, kStampOpen)) return line;
  size_t close = line.find(']');
  double seconds = 0;
  if (close == std::string_view::npos ||
      !absl::SimpleAtod(absl::StripAsciiWhitespace(line.substr(1, close - 1)),
                        &seconds)) {
    return line;
  }
  line.remove_prefix(close + 1);
  return absl::StripLeadingAsciiWhitespace(line);
}

std::optional<double> LastGuestStamp(std::string_view log) {
  std::optional<double> last;
  for (std::string_view line : absl::StrSplit(log, '\n')) {
    while (absl::StartsWith(line, "^_")) line.remove_prefix(2);
    if (!absl::StartsWith(line, kStampOpen)) continue;
    size_t close = line.find(']');
    if (close == std::string_view::npos) continue;
    double seconds = 0;
    std::string_view inside =
        absl::StripAsciiWhitespace(line.substr(1, close - 1));
    if (absl::SimpleAtod(inside, &seconds)) last = seconds;
  }
  return last;
}

std::vector<std::string> QemuThreadLines(
    int sample, absl::Duration host_wall, std::optional<double> guest_stamp,
    const std::vector<QemuThread> &threads,
    const std::vector<QemuThread> *earlier) {
  std::vector<std::string> lines;
  lines.push_back(absl::StrFormat(
      "%s sample=%d host_wall_s=%.2f guest_stamp_s=%s", kThreadsPrefix, sample,
      absl::ToDoubleSeconds(host_wall),
      guest_stamp.has_value() ? absl::StrFormat("%.2f", *guest_stamp) : "?"));
  absl::flat_hash_map<pid_t, const QemuThread *> before;
  if (earlier != nullptr) {
    for (const QemuThread &thread : *earlier) before[thread.tid] = &thread;
  }
  for (const QemuThread &thread : threads) {
    std::string line = absl::StrCat(
        kThreadsPrefix, " sample=", sample, " tid=", thread.tid, " comm=\"",
        thread.comm, "\" vcpu=", IsVcpuThread(thread.comm) ? "yes" : "no",
        " state=", std::string(1, thread.state),
        " utime=", Field(thread.utime_ticks),
        " stime=", Field(thread.stime_ticks), " run_ns=", Field(thread.run_ns),
        " wait_ns=", Field(thread.wait_ns), " slices=", Field(thread.slices));
    auto was = before.find(thread.tid);
    if (was != before.end()) {
      absl::StrAppend(&line, Growth(thread, *was->second));
    }
    lines.push_back(std::move(line));
  }
  return lines;
}

}  // namespace dcfs
