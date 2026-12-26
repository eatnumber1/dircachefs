// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef TEST_QEMU_GUEST_SOURCE_CLONE_H_
#define TEST_QEMU_GUEST_SOURCE_CLONE_H_

// Clones of a mount made as dcfs will make its clone of SOURCE
// (docs/plan/notes/clone-of-source-plan-2026-12-15.md; russ's answer to its
// Q1, 2026-12-15): open_tree(OPEN_TREE_CLONE) from a mount namespace of its
// own whose mounts are private, entered by a thread that ends before the
// caller goes on. For the kernel facts tests that pin what dcfs relies on
// (kernel_facts_clone_test.cc, kernel_facts_btrfs_subvol_test.cc).

#include <sched.h>

#include <cstdint>
#include <future>
#include <string_view>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "bedrock/fd.h"
#include "bedrock/syscalls.h"

namespace dcfs {

// A detached, non-recursive clone of the mount at `path` (with AT_RECURSIVE
// in `flags`, of the mount and everything mounted below it), made as dcfs
// makes it: from a descriptor of the path, with AT_EMPTY_PATH.
absl::StatusOr<FileDescriptor> CloneOf(std::string_view path,
                                       unsigned int flags = 0);

// Makes the clone `clone` private: no peer group, so that no mount
// propagates to it (mount_setattr(2), MOUNT_ATTR propagation).
absl::Status MakePrivate(const FileDescriptor &clone);

// A directory descriptor of the clone's root, which reads and writes: the
// clone's own descriptor is O_PATH
// (kernel_facts_clone_test.cc:CloneFactsTest.TheCloneIsAnOPathDescriptor).
absl::StatusOr<FileDescriptor> OpenRoot(const FileDescriptor &clone);

// A new mount namespace, a copy of the caller's, and with `make_private`
// every mount of it made private, as dcfs makes its own before it clones:
// the descriptor of its /proc namespace file, which keeps it alive after the
// thread that made it has ended (fs/namespace.c:mntns_get takes a reference).
// The copy's mounts are peers of the caller's shared ones
// (fs/namespace.c:copy_mnt_ns, copy_tree without CL_PRIVATE) until made
// private (fs/namespace.c:do_change_type).
absl::StatusOr<FileDescriptor> NewNamespace(bool make_private);

// Runs `fn` on a thread in the namespace `ns`, and returns what it returned.
// setns(2) into a mount namespace needs a thread whose filesystem information
// is its own (fs/namespace.c:mntns_install refuses one whose fs->users is not
// 1), so the thread unshares CLONE_FS first.
template <typename Fn>
auto InNamespace(const FileDescriptor &ns, Fn fn) -> decltype(fn()) {
  return std::async(std::launch::async,
                    [&ns, &fn]() -> decltype(fn()) {
                      RETURN_IF_ERROR(syscalls::unshare(CLONE_FS));
                      RETURN_IF_ERROR(syscalls::setns(ns, CLONE_NEWNS));
                      return fn();
                    })
      .get();
}

// The mount id of `path` under `dir` (`dir` itself for an empty path), the
// one /proc/self/mountinfo lists first on each line (statx(2), STATX_MNT_ID).
absl::StatusOr<uint64_t> MountId(DirFd dir, std::string_view path);

// The clone of the mount at `path` that dcfs will read SOURCE through: made
// in a new namespace whose mounts are private (NewNamespace), and made
// private itself. The namespace's descriptor is closed before this returns;
// the clone keeps an anonymous namespace of its own
// (fs/namespace.c:get_detached_copy).
absl::StatusOr<FileDescriptor> CloneInPrivateNamespace(std::string_view path);

}  // namespace dcfs

#endif  // TEST_QEMU_GUEST_SOURCE_CLONE_H_
