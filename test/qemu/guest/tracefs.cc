// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/guest/tracefs.h"

#include <fcntl.h>

#include <string>
#include <string_view>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/strings/str_cat.h"
#include "dcfs/backing_syscalls.h"
#include "dcfs/fd.h"

namespace dcfs {
namespace {

std::string InstanceDir(std::string_view instance) {
  return absl::StrCat(kTracing, "/instances/", instance);
}

}  // namespace

absl::Status Write(std::string_view path, std::string_view text) {
  ASSIGN_OR_RETURN(
      auto fd, backing::BackingOpenat(DirFd::Cwd(), path, O_WRONLY | O_TRUNC,
                                      kFileMode));
  RETURN_IF_ERROR(backing::BackingWrite(fd, text.data(), text.size()).status())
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

// The guest's init mounts sysfs, not tracefs (tools/nfs_stock_trace.cc has the
// same step).
absl::Status EnsureTracefs() {
  auto st = backing::BackingFstatat(DirFd::Cwd(),
                                    absl::StrCat(kTracing, "/instances"));
  if (st.ok()) return absl::OkStatus();
  if (!absl::IsNotFound(st.status())) return st.status();
  return backing::BackingMount("tracefs", kTracing, "tracefs", 0, nullptr);
}

void RemoveInstance(std::string_view instance) {
  // rmdir removes an instance and disables its events
  // (Documentation/trace/ftrace.rst, "Instances", Linux v6.18.59); none is
  // there on the first run.
  (void)backing::BackingUnlinkat(DirFd::Cwd(), InstanceDir(instance),
                                 AT_REMOVEDIR);
}

absl::Status NewInstance(std::string_view instance) {
  RETURN_IF_ERROR(EnsureTracefs());
  RemoveInstance(instance);
  return backing::BackingMkdirat(DirFd::Cwd(), InstanceDir(instance), kDirMode);
}

}  // namespace dcfs
