// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What a member of a directory's group changes there, over NFS: shared by the
// test of nfsd over a disk and that of nfsd over dcfs, which expect the same.
#ifndef DCFS_TEST_QEMU_GUEST_GROUP_MEMBER_CHANGES_H_
#define DCFS_TEST_QEMU_GUEST_GROUP_MEMBER_CHANGES_H_

#include <array>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/statusor.h"

namespace dcfs {

// Makes a setgid and sticky directory of root's in `where` and has one who is
// in its group by a supplementary group alone change what is there. Of each
// change "<what> <errno>", and of what it left the mode and the group.
absl::StatusOr<std::vector<std::string>> ChangesByAGroupMember(
    const std::string &where);

// Those over a disk.
inline constexpr std::array<std::string_view, 11> kChangesByAGroupMember = {
    "create 0 102775 2000",
    "mknod 0 102664 2000",
    "mkdir 0 42755 2000",
    "symlink 0 120777 2000",
    "chgrp to its own 0 100775 1000",
    "chgrp to the shared 0 100775 2000",
    "rename 0 100775 2000",
    "unlink 0",
    "rmdir 0",
    "touch 0 100660 2000",
    "unlink root's 1 100660 2000"};

// Makes a setgid directory that anyone may write to in `where`, and has one who
// is not in its group make a setgid file in it in two ways. Its own kernel lets
// it (CAP_FSETID), so that the request asks for setgid. Of each "<what>
// <errno>" and the mode and the group that the file has in `on_disk`, which is
// `where` behind the server.
absl::StatusOr<std::vector<std::string>> SetgidFilesByAnother(
    const std::string &where, const std::string &on_disk);

// Those over a disk.
inline constexpr std::array<std::string_view, 2> kSetgidFilesByAnother = {
    "create 0 100775 2000", "mknod 0 100775 2000"};

}  // namespace dcfs

#endif  // DCFS_TEST_QEMU_GUEST_GROUP_MEMBER_CHANGES_H_
