// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The verdict of //test/qemu:fds_never_paths_test: which syscalls of a
// daemon's strace log resolve a path from the current directory or from /
// after its mount is up (docs/rules/design/fds-never-paths.md: after startup
// the daemon holds no path, so a dcfs mounted over its own SOURCE never walks
// back into itself). A plain function of the log's text, so the test checks
// it on canned lines too.
#ifndef TEST_QEMU_GUEST_PATH_SYSCALLS_H_
#define TEST_QEMU_GUEST_PATH_SYSCALLS_H_

#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/statusor.h"

namespace dcfs {

// The lines of `log` (strace -f -qq, tracing %file and the socket calls that
// take an address) after the first mount(2) that returned 0 whose syscall
// resolves a path from the current directory or from /: an absolute path, a
// relative one with no directory argument or with AT_FDCWD, or an AF_UNIX
// socket path (unix(7) resolves it as a file name). /proc/self/fd/N (the
// rule's item 5), an empty path (AT_EMPTY_PATH) and an abstract or unnamed
// socket address are not uses. An error if no mount(2) succeeded, or for a
// %file syscall kPathArguments does not place: an unclassified syscall is
// never passed silently.
absl::StatusOr<std::vector<std::string>> PathUsesAfterMount(
    std::string_view log);

// `uses` without libfuse's mtab calls, the rule's one exemption
// (docs/rules/design/fds-never-paths.md, item 7; russ, 2026-12-11), of a
// daemon whose canonical mount point is `mountpoint`, and nothing broader:
// newfstatat(AT_FDCWD, "/etc/mtab", ..., AT_SYMLINK_NOFOLLOW); access (or
// faccessat with AT_FDCWD) of "/etc/mtab" with W_OK and of
// "/run/mount/utab" with F_OK; readlink of a proper ancestor of
// `mountpoint` other than /; and add_mount's exec, exactly as
// lib/mount_util.c makes it: /bin/mount --no-canonicalize -i -f -t fuse.dcfs
// -o OPTIONS SPEC `mountpoint`. Not remove_mount's /bin/umount --fake: only
// fuse_mnt_remove_mount runs it, which nothing dcfs calls reaches.
std::vector<std::string> WithoutLibfuseMtab(
    const std::vector<std::string> &uses, std::string_view mountpoint);

// Who fixes a finding (russ, 2026-12-11: "Agreed. FDs only."): the
// caller-credentials reads are Product's, the rest Mechanization's.
enum class FindingOwner { kProduct, kMechanization };

// A post-mount path use the rule does not allow but that today's daemon
// makes: an interim row until its owner fixes it. It matches a use whose
// syscall is `syscall` and whose quoted path is `path` with each run of
// digits written as "#" (a pid, a device number), so that no row is tied to
// one run.
struct KnownFinding {
  std::string_view syscall;
  std::string_view path;
  FindingOwner owner;
};

// `uses` without the lines a row of `known` matches (`unexplained`), and the
// rows that matched no line (`unseen`, as "syscall path"): a fixed finding
// must leave the list, which only shrinks.
struct Explained {
  std::vector<std::string> unexplained;
  std::vector<std::string> unseen;
};
Explained ExplainUses(const std::vector<std::string> &uses,
                      std::span<const KnownFinding> known);

}  // namespace dcfs

#endif  // TEST_QEMU_GUEST_PATH_SYSCALLS_H_
