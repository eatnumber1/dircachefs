// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/guest/held_handles.h"

#include <asm-generic/errno.h>
#include <fcntl.h>
#include <sys/stat.h>

#include <cstddef>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/log/log.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/strip.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"
#include "bedrock/testonly/files.h"
#include "test/qemu/guest/exported_handle.h"

namespace dcfs {
namespace {

absl::StatusOr<FileDescriptor> OpenMount(const std::string &mount_point) {
  return BackingOpenat(DirFd::kCwd, mount_point, O_RDONLY | O_DIRECTORY);
}

absl::StatusOr<ObjectIdentity> Opened(const FileDescriptor &mount,
                                      const ExportedHandle &handle) {
  ASSIGN_OR_RETURN(FileDescriptor object,
                   BackingOpenByHandleAt(mount, handle.get(), O_PATH));
  ASSIGN_OR_RETURN(struct stat st, BackingFstat(object));
  return ObjectIdentity{.ino = st.st_ino, .type = st.st_mode & S_IFMT};
}

absl::StatusOr<HandleOfObject> Take(const FileDescriptor &mount,
                                    std::string_view path) {
  ASSIGN_OR_RETURN(ExportedHandle handle, ExportedHandle::Of(path));
  ASSIGN_OR_RETURN(ObjectIdentity object, Opened(mount, handle));
  return HandleOfObject{.handle = handle, .object = object};
}

}  // namespace

absl::StatusOr<std::vector<HeldHandle>> TakeHandles(
    const std::string &served_mount, const std::string &backing_mount,
    std::string_view directory) {
  ASSIGN_OR_RETURN(FileDescriptor served, OpenMount(served_mount));
  ASSIGN_OR_RETURN(FileDescriptor backing, OpenMount(backing_mount));
  std::string top = absl::StrCat(served_mount, directory);
  ASSIGN_OR_RETURN(std::vector<std::string> paths, ListTree(top));
  paths.push_back(top);
  std::vector<HeldHandle> held;
  held.reserve(paths.size());
  for (std::string_view path : paths) {
    std::string below(absl::StripPrefix(path, served_mount));
    ASSIGN_OR_RETURN(HandleOfObject through_dcfs, Take(served, path));
    ASSIGN_OR_RETURN(HandleOfObject behind_dcfs,
                     Take(backing, absl::StrCat(backing_mount, below)));
    held.push_back({.path = std::move(below),
                    .served = through_dcfs,
                    .backing = behind_dcfs});
  }
  return held;
}

absl::StatusOr<std::vector<std::string>> HandleProblems(
    const std::string &served_mount, const std::string &backing_mount,
    std::span<const HeldHandle> held) {
  ASSIGN_OR_RETURN(FileDescriptor served, OpenMount(served_mount));
  ASSIGN_OR_RETURN(FileDescriptor backing, OpenMount(backing_mount));
  std::vector<absl::StatusOr<ObjectIdentity>> served_now;
  std::vector<absl::StatusOr<ObjectIdentity>> backing_now;
  for (const HeldHandle &one : held) {
    served_now.push_back(Opened(served, one.served.handle));
    backing_now.push_back(Opened(backing, one.backing.handle));
  }
  std::vector<std::string> problems;
  for (size_t i = 0; i < held.size(); ++i) {
    std::string problem = HandleProblem(held[i], served_now[i], backing_now[i]);
    if (!problem.empty()) problems.push_back(std::move(problem));
  }
  return problems;
}

std::string HandleProblem(const HeldHandle &held,
                          const absl::StatusOr<ObjectIdentity> &served_now,
                          const absl::StatusOr<ObjectIdentity> &backing_now) {
  std::string handle = absl::StrCat("the handle of ", held.path);
  bool still_there = backing_now.ok() && *backing_now == held.backing.object;
  if (!served_now.ok()) {
    if (StatusToErrno(served_now.status()) != ESTALE) {
      return absl::StrCat(handle, " failed with ",
                          ErrnoToErrorName(StatusToErrno(served_now.status())));
    }
    if (still_there) LOG(INFO) << handle << " is stale and its object is there";
    return "";
  }
  if (served_now->type != held.served.object.type) {
    return absl::StrCat(handle, " opened an object of another type");
  }
  if (served_now->ino != held.served.object.ino) {
    return absl::StrCat(handle, " opened inode ", served_now->ino, ", was ",
                        held.served.object.ino);
  }
  if (!still_there) {
    return absl::StrCat(handle, " opened an object that is gone");
  }
  return "";
}

}  // namespace dcfs
