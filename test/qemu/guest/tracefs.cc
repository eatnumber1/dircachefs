// SPDX-License-Identifier: MIT
#include "test/qemu/guest/tracefs.h"

#include <fcntl.h>

#include <string>
#include <string_view>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/strings/str_cat.h"
#include "dcfs/backing_syscalls.h"
#include "dcfs/fd.h"

namespace dcfs::testonly {
namespace {

std::string InstanceDir(std::string_view instance) {
  if (instance.starts_with("/")) {
    return std::string(instance);
  }
  return absl::StrCat(kTracing, "/instances/", instance);
}

}  // namespace

absl::Status Write(std::string_view path, std::string_view text) {
  ASSIGN_OR_RETURN(auto fd, backing::Openat(DirFd::Cwd(), path,
                                            O_WRONLY | O_TRUNC, kFileMode));
  RETURN_IF_ERROR(backing::Write(fd, text.data(), text.size()).status())
      << " to " << path << ": " << text;
  return absl::OkStatus();
}

std::string Path(std::string_view name) {
  return Path(kDefaultInstance, name);
}

std::string Path(std::string_view instance, std::string_view name) {
  return absl::StrCat(InstanceDir(instance), "/", name);
}

// The guest's init mounts sysfs, not tracefs (tools/nfs_stock_trace.cc has the
// same step).
absl::Status EnsureTracefs() {
  auto st =
      backing::Fstatat(DirFd::Cwd(), absl::StrCat(kTracing, "/instances"));
  if (st.ok()) return absl::OkStatus();
  if (!absl::IsNotFound(st.status())) return st.status();
  return backing::Mount("tracefs", kTracing, "tracefs", 0, nullptr);
}

void RemoveInstance(std::string_view instance) {
  // rmdir removes an instance and disables its events (ftrace.rst,
  // "Instances"); none is there on the first run.
  (void)backing::Unlinkat(DirFd::Cwd(), InstanceDir(instance), AT_REMOVEDIR);
}

absl::Status NewInstance(std::string_view instance) {
  RETURN_IF_ERROR(EnsureTracefs());
  RemoveInstance(instance);
  return backing::Mkdirat(DirFd::Cwd(), InstanceDir(instance), kDirMode);
}

}  // namespace dcfs::testonly
