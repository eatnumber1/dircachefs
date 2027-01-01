// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/guest/group_member_changes.h"

#include <fcntl.h>
#include <sys/stat.h>
#include <sys/types.h>

#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "test/qemu/guest/guest.h"

namespace dcfs {

absl::StatusOr<std::vector<std::string>> ChangesByAGroupMember(
    const std::string &where) {
  // chosen: a user other than root, and a group that is not the user's own.
  constexpr uid_t kMember = 1000;
  constexpr gid_t kShared = 2000;
  constexpr mode_t kSetgid = 02775;
  constexpr mode_t kSetgidNotRun = 02664;
  std::string directory = absl::StrCat(where, "/of-the-group");
  std::string roots = absl::StrCat(directory, "/roots");
  RETURN_IF_ERROR(Mkdir(directory));
  RETURN_IF_ERROR(WriteFile(roots, "text"));
  for (const std::string &path : {directory, roots}) {
    RETURN_IF_ERROR(BackingFchownat(DirFd::kCwd, path, 0, kShared, 0));
  }
  RETURN_IF_ERROR(syscalls::chmod(roots, 0660));
  // Sticky too: that is the owner's to pass by, whatever the group.
  RETURN_IF_ERROR(syscalls::chmod(directory, 03770));
  ASSIGN_OR_RETURN(
      std::string answers,
      InChild(
          [&]() -> absl::StatusOr<std::string> {
            std::vector<std::string> steps;
            auto note = [&](std::string_view what, const absl::Status &made,
                            const std::string &path) {
              absl::StatusOr<struct stat> st =
                  BackingFstatat(DirFd::kCwd, path, AT_SYMLINK_NOFOLLOW);
              steps.push_back(absl::StrCat(
                  what, " ", StatusToErrno(made),
                  st.ok() ? absl::StrFormat(" %o %d", st->st_mode, st->st_gid)
                          : ""));
            };
            syscalls::umask(0);
            std::string made = absl::StrCat(directory, "/made");
            std::string node = absl::StrCat(directory, "/node");
            std::string below = absl::StrCat(directory, "/below");
            std::string link = absl::StrCat(directory, "/link");
            note("create",
                 syscalls::open(made, O_CREAT | O_EXCL | O_WRONLY, kSetgid)
                     .status(),
                 made);
            note("mknod",
                 BackingMknodat(DirFd::kCwd, node, S_IFREG | kSetgidNotRun, 0),
                 node);
            note("mkdir", syscalls::mkdir(below, 0755), below);
            note("symlink", syscalls::symlink("target", link), link);
            auto give = [&](gid_t group) {
              return BackingFchownat(DirFd::kCwd, made, static_cast<uid_t>(-1),
                                     group, 0);
            };
            note("chgrp to its own", give(kMember), made);
            note("chgrp to the shared", give(kShared), made);
            note("rename", syscalls::rename(made, node), node);
            note("unlink", syscalls::unlink(node), node);
            note("rmdir", syscalls::rmdir(below), below);
            note("touch", BackingUtimensat(DirFd::kCwd, roots, nullptr, 0),
                 roots);
            note("unlink root's", syscalls::unlink(roots), roots);
            return absl::StrJoin(steps, ", ");
          },
          Identity{.uid = kMember, .gid = kMember, .groups = {kShared}}));
  return absl::StrSplit(answers, ", ");
}

}  // namespace dcfs
