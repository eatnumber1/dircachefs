// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_MOUNTS_BELOW_H_
#define DCFS_MOUNTS_BELOW_H_

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/functional/function_ref.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_format.h"
#include "bedrock/fd.h"

// What dcfs reads of /proc/self/mountinfo at startup, before the mount:
// whether SOURCE's own mount went read-only by itself (ForcedReadOnly), and
// the stack depth of its filesystem (BackingStackDepth). Both read SOURCE's
// own mount, held as a HeldSourceMount, and never the clone dcfs serves
// from, which is not in this process's mountinfo. ListsIdmappedOverlay reads
// another task's, while dcfs serves. mount_dcfs.cc reads
// mountinfo's path fields with UnescapeMountinfoPath.
namespace dcfs {

// `field` (a path field of /proc/self/mountinfo) with the kernel's octal
// escapes (\040 space, \011 tab, \012 newline, \134 backslash) decoded.
std::string UnescapeMountinfoPath(std::string_view field);

// Whether, in the text of /proc/self/mountinfo, the mount `mount_id`
// (field 1, statx's STATX_MNT_ID) is read-write while its superblock is
// read-only (or, on ext4, marked "emergency_ro"): the filesystem went
// read-only by itself, after an error (ext4 errors=remount-ro, a btrfs
// transaction abort), not by a mount option. Its
// memory may still show changes its disk never got, and it answers syncfs
// with success from a descriptor opened after it went read-only (step
// 11.5). False if the mount is not listed or the line is malformed.
bool ForcedReadOnlyIn(std::string_view mountinfo, uint64_t mount_id);

class HeldSourceMount;

// ForcedReadOnlyIn for SOURCE's own mount, in this process's mount namespace.
absl::StatusOr<bool> ForcedReadOnly(const HeldSourceMount &source);

// FailedPrecondition, with the reason and what to do, if ForcedReadOnly says
// so for `held`; OK otherwise. `source` is the user's SOURCE, for the message.
absl::Status RefuseIfForcedReadOnly(const HeldSourceMount &held,
                                    std::string_view source);

// The options that the filesystem of the mount `mount_id` shows for itself, the
// last field of its line in the text of /proc/self/mountinfo. An error if there
// is no such line, as for a SOURCE reached through another mount namespace.
absl::StatusOr<std::string> SuperblockOptionsIn(std::string_view mountinfo,
                                                uint64_t mount_id);

// SuperblockOptionsIn for SOURCE's own mount.
absl::StatusOr<std::string> SuperblockOptions(const HeldSourceMount &source);

struct MountedDevice {
  std::string fstype;
  std::string device;

  friend bool operator==(const MountedDevice &,
                         const MountedDevice &) = default;
};

// The filesystem whose number is `number` ("major:minor"), as it was mounted:
// the type and source fields of the first mount of it in the text of
// /proc/self/mountinfo. nullopt if none is there.
std::optional<MountedDevice> MountedDeviceIn(std::string_view mountinfo,
                                             std::string_view number);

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

// StackDepthIn for SOURCE's own mount, in this process's mount namespace,
// with each layer path resolved by statx(2).
absl::StatusOr<StackDepth> BackingStackDepth(const HeldSourceMount &source);

// The unique mount id (statx's STATX_MNT_ID_UNIQUE) of SOURCE's own mount:
// which instance of the backing filesystem this run serves. A mount keeps
// its superblock for life and no id is given twice in a boot
// (test/qemu/guest/kernel_facts_mount_id_test.cc), so the same id on the
// same boot is the same instance. Read from memory alone (the same test).
absl::StatusOr<uint64_t> SourceMountId(const HeldSourceMount &source);

// A descriptor of SOURCE opened on SOURCE's own mount, which dcfs holds while
// it runs so that the mount stays busy: an umount of it fails with EBUSY,
// which the clone dcfs reads through would not make it
// (kernel_facts_clone_test.cc, C5). Its mount is in this process's
// mountinfo and the clone's is not (C3), so only it may be read there: by
// ForcedReadOnly and BackingStackDepth; SourceMountId reads its mount, and
// ReadMountStats (clone_source.h) finds it again by its path.
class HeldSourceMount {
 public:
  explicit HeldSourceMount(FileDescriptor fd) : fd_(std::move(fd)) {}

 private:
  friend absl::StatusOr<bool> ForcedReadOnly(const HeldSourceMount &source);
  friend absl::StatusOr<std::string> SuperblockOptions(
      const HeldSourceMount &source);
  friend absl::StatusOr<std::string> ReadMountStats(
      const HeldSourceMount &source);
  friend absl::StatusOr<StackDepth> BackingStackDepth(
      const HeldSourceMount &source);
  friend absl::StatusOr<uint64_t> SourceMountId(const HeldSourceMount &source);

  FileDescriptor fd_;
};

}  // namespace dcfs

#endif  // DCFS_MOUNTS_BELOW_H_
