// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef TEST_QEMU_GUEST_XFSTESTS_MOUNT_OPTIONS_H_
#define TEST_QEMU_GUEST_XFSTESTS_MOUNT_OPTIONS_H_

// The pure parts of the xfstests guest's mount.fuse.dcfs
// (guest/xfstests_mount_wrapper.cc): what its arguments, its environment and
// /proc/self/mountinfo say. No syscalls here.

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>

#include "absl/status/status.h"
#include "absl/status/statusor.h"

namespace dcfs {

// Whether mount(8)'s options (every argument after a -o, split at commas)
// ask for a remount.
bool IsRemount(std::span<const std::string> args);

// The mount(2) flags of the timestamp options `times` (comma-separated, as
// $DCFS_XFSTESTS_TIMES has them): noatime, relatime, strictatime,
// nodiratime and lazytime, and diratime (no flag). Another word is
// InvalidArgument.
absl::StatusOr<uint64_t> TimeFlags(std::string_view times);

// A backing filesystem of the guest: the directory it is mounted at and its
// device.
struct Backing {
  std::string dir;
  std::string device;
};

// The backing of the dcfs source `source`, whose parent directory is its
// backing directory, in `backings` ("DIR=DEV,DIR=DEV", $DCFS_BACKINGS).
// FailedPrecondition, naming `source`, if `backings` has no such directory.
absl::StatusOr<Backing> BackingOf(std::string_view backings,
                                  std::string_view source);

// The type of the filesystem mounted at `dir` (the topmost mount there) in
// the text of /proc/self/mountinfo. FailedPrecondition if `dir` is not a
// mount point.
absl::StatusOr<std::string> MountedType(std::string_view mountinfo,
                                        std::string_view dir);

// The mount point of the last fuse.dcfs mount whose source is `source` in the
// text of /proc/self/mountinfo, or nothing if it lists none.
std::optional<std::string> DcfsMountPoint(std::string_view mountinfo,
                                          std::string_view source);

// Whether the text of /proc/self/mountinfo lists a fuse.dcfs mount whose
// source is `source` (its daemon running or not).
bool DcfsMountListed(std::string_view mountinfo, std::string_view source);

// The file to write the helper's pid to, to join the cgroup `cost_cgroup`
// ($COST_CGROUP) names. guest/init sets it for every test: FailedPrecondition
// when it is empty, since the daemon's CPU time would go uncounted.
absl::StatusOr<std::string> CgroupProcsPath(std::string_view cost_cgroup);

// What the unmount of `backing`'s directory (`unmounted`, its status) says:
// true to go on (claim the device and mount it again), false to leave the
// backing as it is. A running dcfs daemon keeps the mount of its source busy
// (dcfs/mounts_below.h, HeldSourceMount); the listing cannot tell a running
// daemon from a dead mount, so EBUSY while `dcfs_mount_listed` says only
// that something keeps the backing busy while a dcfs mount of the source is
// listed (generic/732's second mount of the scratch device, whose first
// daemon runs): false, and the real helper answers the mount.
// FailedPrecondition naming the directory for EBUSY otherwise; `unmounted`
// itself, with the directory named, for another error.
absl::StatusOr<bool> UnmountVerdict(const absl::Status &unmounted,
                                    bool dcfs_mount_listed,
                                    const Backing &backing);

// What the O_EXCL open of `backing`'s device after its unmount (`claim`, the
// open's status) and the mount of the device there again (`mounted`, which
// reuses a superblock still held, fs/super.c:sget_fc, and makes a new one
// otherwise) say. OK when both are. When the claim failed with EBUSY (a
// superblock held without the mount, as a detached clone holds one),
// FailedPrecondition naming the device, saying whether the backing was
// mounted on it again or, with `mounted`'s error, left unmounted; `claim`
// itself, with the device named, for another error of it (and `mounted`'s,
// if any); `mounted`'s, with the device named, when only it failed.
absl::Status RemountVerdict(const absl::Status &claim,
                            const absl::Status &mounted,
                            const Backing &backing);

}  // namespace dcfs

#endif  // TEST_QEMU_GUEST_XFSTESTS_MOUNT_OPTIONS_H_
