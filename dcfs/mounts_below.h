// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_MOUNTS_BELOW_H_
#define DCFS_MOUNTS_BELOW_H_

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "absl/functional/function_ref.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_format.h"
#include "dcfs/fd.h"

// A standalone startup policy check (see amendment 12 in the plan and the
// README's Limitations): dcfs requires exactly one backing filesystem below
// SOURCE, since backing inode numbers (shown to users as st_ino) are only
// unambiguous within one st_dev. This never touches dcfs's own identity
// machinery (Context, the cache, MountFds) -- it runs once, before any of
// that is even opened, purely to decide whether to refuse to start.
namespace dcfs {

// The mount points, as absolute paths, of every mount in this process's
// mount namespace whose mount point lies strictly below `source_path`
// (i.e. starts with the canonicalized `source_path` plus "/"). A mount
// point equal to `source_path` itself -- a bind mount or another
// filesystem mounted directly onto the source, which is what SOURCE
// always names -- is not "below" it and is not reported. Empty (not an
// error) when nothing is mounted below `source_path`.
//
// Reads /proc/self/mountinfo rather than using listmount(2)/statmount(2)
// (Linux 6.8+; see the header comment in mounts_below.cc for why): both
// give the same answer here, and mountinfo needs no new syscalls this
// glibc/kernel combination might lack a wrapper for.
absl::StatusOr<std::vector<std::string>> MountsBelow(
    std::string_view source_path);

// `field` (a path field of /proc/self/mountinfo) with the kernel's octal
// escapes decoded.
std::string UnescapeMountinfoPath(std::string_view field);

// FailedPrecondition naming the mount points if anything is mounted below
// `source_path` (amendment 12: dcfs serves one backing filesystem; step 15.4
// turns directory mounts into stubs), OK otherwise.
absl::Status RefuseMountsBelow(std::string_view source_path);

// The parsing half of MountsBelow, on the text of /proc/self/mountinfo and
// an already canonical `source` (so it can be tested on canned input):
// every mount point lying strictly below `source`, in file order, with the
// kernel's octal escapes (\040 space, \011 tab, \012 newline, \134
// backslash) decoded. A line with fewer than the five leading fields is
// ignored, not an error.
std::vector<std::string> MountPointsBelow(std::string_view mountinfo,
                                          std::string_view source);

// Whether, in the text of /proc/self/mountinfo, the mount `mount_id`
// (field 1, statx's STATX_MNT_ID) is read-write while its superblock is
// read-only (or, on ext4, marked "emergency_ro"): the filesystem went
// read-only by itself, after an error (ext4 errors=remount-ro, a btrfs
// transaction abort), not by a mount option. Its
// memory may still show changes its disk never got, and it answers syncfs
// with success from a descriptor opened after it went read-only (step
// 11.5). False if the mount is not listed or the line is malformed.
bool ForcedReadOnlyIn(std::string_view mountinfo, uint64_t mount_id);

// ForcedReadOnlyIn for the mount `fd` is on, in this process's mount
// namespace.
absl::StatusOr<bool> ForcedReadOnly(const FileDescriptor &fd);

// FailedPrecondition, with the reason and what to do, if ForcedReadOnly says
// so for `fd`; OK otherwise. `source` is the user's SOURCE, for the message.
absl::Status RefuseIfForcedReadOnly(const FileDescriptor &fd,
                                    std::string_view source);

// What dcfs learned of a filesystem's stack depth: the kernel's
// s_stack_depth of its superblock, which /proc/self/mountinfo does not show
// and which dcfs therefore works out from the stacking filesystems' mount
// options (StackDepthIn).
struct StackDepth {
  // The depth when `exact`; otherwise the least it can be.
  int at_least = 0;
  // False when some layer's depth could not be learned: a FUSE filesystem's
  // is the value its daemon declared at INIT, which nothing shows (F169's
  // probe is not built), and a stacking filesystem's layer whose path does
  // not name it in this mount namespace.
  bool exact = true;

  friend bool operator==(const StackDepth &, const StackDepth &) = default;

  // "1", or ">=1" when not exact.
  template <typename Sink>
  friend void AbslStringify(Sink &sink, const StackDepth &depth) {
    absl::Format(&sink, "%s%d", depth.exact ? "" : ">=", depth.at_least);
  }
};

// The mount id (STATX_MNT_ID, mountinfo's field 1) of the mount an absolute
// path resolves to in this process's mount namespace, or an error.
using MountIdOfPath =
    absl::FunctionRef<absl::StatusOr<uint64_t>(const std::string &path)>;

// The stack depth of mount `mount_id`'s superblock, from the text of
// /proc/self/mountinfo, following each stacking filesystem's layer paths with
// `mount_id_of`: overlayfs is one above its deepest layer, ecryptfs one above
// its lower directory, a FUSE filesystem unknown, anything else 0
// (docs/design.md, "The stack depth dcfs declares", has the kernel's rules).
// A layer path that is relative, does not resolve, or resolves to a mount
// already being followed (a later mount hides it) is unknown, and so is a
// mount not listed.
StackDepth StackDepthIn(std::string_view mountinfo, uint64_t mount_id,
                        MountIdOfPath mount_id_of);

// StackDepthIn for the mount `fd` is on, in this process's mount namespace,
// with each layer path resolved by statx(2).
absl::StatusOr<StackDepth> BackingStackDepth(const FileDescriptor &fd);

}  // namespace dcfs

#endif  // DCFS_MOUNTS_BELOW_H_
