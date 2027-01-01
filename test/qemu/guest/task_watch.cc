// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/guest/task_watch.h"

#include <sys/mman.h>
#include <sys/types.h>

#include <cerrno>
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "bedrock/context_switches.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/files.h"

namespace dcfs {
namespace {

constexpr size_t kPerfBufferPages = 2;
constexpr size_t kStatAfterNameOffset = 2;
constexpr size_t kPpidFieldIndex = 1;

}  // namespace

absl::StatusOr<SwitchWatch> SwitchWatch::Open(pid_t tid) {
  absl::StatusOr<FileDescriptor> opened = PerfEventOpenContextSwitches(tid);
  if (StatusToErrno(opened.status()) == ESRCH) return SwitchWatch();
  ASSIGN_OR_RETURN(FileDescriptor event, std::move(opened));
  size_t size = kPerfBufferPages * syscalls::page_size();
  ASSIGN_OR_RETURN(
      void *absl_nonnull buffer,
      syscalls::mmap(nullptr, size, PROT_READ, MAP_SHARED, event, 0));
  return SwitchWatch(std::move(event), buffer, size);
}

void SwitchWatch::Reset() {
  if (buffer_ != nullptr) {
    LogIfFailed(syscalls::munmap(buffer_, size_), "unmapping perf buffer");
    buffer_ = nullptr;
  }
  event_ = FileDescriptor();
}

absl::StatusOr<std::optional<std::string>> ReadProcField(
    pid_t pid, std::string_view name) {
  absl::StatusOr<std::string> text =
      ReadFileToString(absl::StrCat("/proc/", pid, "/", name));
  if (!text.ok()) {
    // ESRCH: it went between the open and the read.
    int error = StatusToErrno(text.status());
    if (error == ENOENT || error == ESRCH) return std::nullopt;
    return text.status();
  }
  return std::string(absl::StripAsciiWhitespace(*text));
}

absl::StatusOr<std::optional<pid_t>> FindChildOf(pid_t parent) {
  ASSIGN_OR_RETURN(std::vector<std::string> entries, ListDirectory("/proc"));
  for (const std::string &name : entries) {
    pid_t pid = 0;
    if (!absl::SimpleAtoi(name, &pid) || pid <= 0) continue;
    ASSIGN_OR_RETURN(std::optional<std::string> stat,
                     ReadProcField(pid, "stat"));
    if (!stat.has_value()) continue;
    size_t close = stat->rfind(')');
    if (close == std::string::npos ||
        close + kStatAfterNameOffset >= stat->size()) {
      continue;
    }
    std::vector<std::string_view> fields = absl::StrSplit(
        std::string_view(*stat).substr(close + kStatAfterNameOffset), ' ');
    pid_t ppid = 0;
    if (fields.size() > kPpidFieldIndex &&
        absl::SimpleAtoi(fields[kPpidFieldIndex], &ppid) && ppid == parent) {
      return pid;
    }
  }
  return std::nullopt;
}

}  // namespace dcfs
