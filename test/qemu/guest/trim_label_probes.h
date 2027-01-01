// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef TEST_QEMU_GUEST_TRIM_LABEL_PROBES_H_
#define TEST_QEMU_GUEST_TRIM_LABEL_PROBES_H_

// The discard and filesystem label ioctls as a test makes them, natively or
// through dcfs (FITRIM, FS_IOC_GETFSLABEL, FS_IOC_SETFSLABEL), and the block
// queue knob that takes a disk's discard support away. Shared by the kernel
// facts that pin what each backing filesystem answers
// (kernel_facts_trim_label_test.cc) and the test that dcfs answers the same
// (trim_label_test.cc).

#include <linux/fs.h>

#include <cstdint>
#include <limits>
#include <string>
#include <string_view>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/fd.h"

namespace dcfs {

// What fstrim(8) asks for with no options: the whole filesystem, any extent
// length (util-linux sys-utils/fstrim.c, and busybox's fstrim.c, start 0,
// len ULLONG_MAX, minlen 0).
inline constexpr struct fstrim_range kWholeRange = {
    .start = 0, .len = std::numeric_limits<uint64_t>::max(), .minlen = 0};

// FITRIM on `fd` with `range`: the range the filesystem wrote back.
absl::StatusOr<struct fstrim_range> Fitrim(const FileDescriptor &fd,
                                           struct fstrim_range range);

// FS_IOC_GETFSLABEL on `fd`, into a buffer of FSLABEL_MAX bytes each `fill`
// before the call: all of it, so that a caller sees which bytes the
// filesystem wrote.
absl::StatusOr<std::string> GetFsLabelBuffer(const FileDescriptor &fd,
                                             char fill);

// A caller's buffer after the ioctl `cmd` on `fd`: `input` first, and the rest
// of its kIoctlRoom bytes `fill` before the call, so that a caller sees each
// byte that was written. It has room behind the largest argument of a command
// that dcfs forwards, the label's.
inline constexpr size_t kIoctlRoom = FSLABEL_MAX + 64;
absl::StatusOr<std::string> BufferAfterIoctl(const FileDescriptor &fd,
                                             unsigned int cmd,
                                             std::string_view input, char fill);

// The bytes of `value`, as an ioctl's input.
template <typename T>
std::string InputBytes(const T &value) {
  return {reinterpret_cast<const char *>(&value), sizeof(value)};
}

// The label in a buffer GetFsLabelBuffer returned: up to its first NUL, or
// all of it.
std::string LabelOf(std::string_view buffer);

// FS_IOC_SETFSLABEL on `fd`: `label` in a buffer of FSLABEL_MAX zero bytes,
// or, for a `label` of FSLABEL_MAX bytes or more, its first FSLABEL_MAX bytes
// (no NUL at all).
absl::Status SetFsLabel(const FileDescriptor &fd, std::string_view label);

// Takes the discard support of block device `disk` ("vdc") away for the rest
// of the boot: writes 0 to its queue's discard_max_bytes, which lowers
// max_discard_sectors to 0 (block/blk-sysfs.c:queue_max_discard_sectors_store
// sets max_user_discard_sectors, and block/blk-settings.c:blk_validate_limits
// takes the smaller of it and the hardware's; Linux v6.12 and v7.3-rc7), so
// bdev_max_discard_sectors is 0 to every filesystem's FITRIM. For good: from
// Linux v6.17 (commit fad6551fcf53) blk_validate_limits then reports a
// discard_granularity of 0, and the store refuses any other value than 0
// against it with EINVAL, so the limit cannot be raised again. Hence a disk
// of its own for it.
absl::Status TakeDiscardAway(std::string_view disk);

// The type mount(2) takes for a filesystem of statfs(2)'s f_type `magic`:
// "ext4", "xfs" or "btrfs", the three backing filesystems; "" for another.
std::string_view FilesystemType(uint64_t magic);

// Mounts `device` ("/dev/vdc"), a filesystem of type `fstype`, on `dir`,
// which is made if missing, with the filesystem's `options` ("" for none).
absl::Status MountDisk(std::string_view device, std::string_view fstype,
                       std::string_view dir, std::string_view options);

}  // namespace dcfs

#endif  // TEST_QEMU_GUEST_TRIM_LABEL_PROBES_H_
