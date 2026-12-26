// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/guest/tracefs.h"

#include <fcntl.h>

#include <array>
#include <cstddef>
#include <initializer_list>
#include <string>
#include <string_view>

#include "absl/algorithm/container.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "dcfs/backing_syscalls.h"
#include "dcfs/fd.h"
#include "dcfs/status.h"

namespace dcfs {
namespace {

// chosen: one page, within the cap that a read of trace_pipe puts on its
// count (TRACE_SEQ_BUFFER_SIZE in kernel/trace/trace.c:tracing_read_pipe,
// Linux v6.18).
constexpr size_t kPipeRead = 4096;

std::string InstanceDir(std::string_view instance) {
  return absl::StrCat(kTracing, "/instances/", instance);
}

}  // namespace

absl::Status Write(std::string_view path, std::string_view text) {
  ASSIGN_OR_RETURN(auto fd, BackingOpenat(DirFd::Cwd(), path,
                                          O_WRONLY | O_TRUNC, kFileMode));
  RETURN_IF_ERROR(BackingWrite(fd, text.data(), text.size()).status())
      << " to " << path << ": " << text;
  return absl::OkStatus();
}

Tracefs::Tracefs(std::string_view instance) : instance_(instance) {}

std::string Tracefs::Path(std::string_view name) const {
  return absl::StrCat(InstanceDir(instance_), "/", name);
}

std::string TracefsPath(std::string_view name) { return Tracefs().Path(name); }

std::string TracefsPath(std::string_view instance, std::string_view name) {
  return Tracefs(instance).Path(name);
}

// The guest's init mounts sysfs, not tracefs (tools/base/nfs_stock_trace.cc has
// the same step).
absl::Status EnsureTracefs() {
  auto st = BackingFstatat(DirFd::Cwd(), absl::StrCat(kTracing, "/instances"));
  if (st.ok()) return absl::OkStatus();
  if (!absl::IsNotFound(st.status())) return st.status();
  return BackingMount("tracefs", kTracing, "tracefs", 0, nullptr);
}

void RemoveInstance(std::string_view instance) {
  // rmdir removes an instance and disables its events
  // (Documentation/trace/ftrace.rst, "Instances", Linux v6.18.59); none is
  // there on the first run.
  (void)BackingUnlinkat(DirFd::Cwd(), InstanceDir(instance), AT_REMOVEDIR);
}

absl::Status NewInstance(std::string_view instance) {
  RETURN_IF_ERROR(EnsureTracefs());
  RemoveInstance(instance);
  return BackingMkdirat(DirFd::Cwd(), InstanceDir(instance), kDirMode);
}

absl::Status TraceLines::Open(std::string_view instance) {
  ASSIGN_OR_RETURN(
      pipe_, BackingOpenat(DirFd::Cwd(), TracefsPath(instance, "trace_pipe"),
                           O_RDONLY));
  return absl::OkStatus();
}

absl::StatusOr<std::string> TraceLines::NextWith(
    std::initializer_list<std::string_view> parts) {
  while (true) {
    size_t end = pending_.find('\n');
    if (end == std::string::npos) {
      std::array<char, kPipeRead> buf = {};
      ASSIGN_OR_RETURN(size_t n, BackingRead(pipe_, buf.data(), buf.size()));
      if (n == 0) return InternalErrorBuilder() << "trace_pipe ended";
      pending_.append(buf.data(), n);
      continue;
    }
    std::string line = pending_.substr(0, end);
    pending_.erase(0, end + 1);
    if (absl::c_all_of(parts, [&line](std::string_view part) {
          return absl::StrContains(line, part);
        })) {
      return line;
    }
  }
}

}  // namespace dcfs
