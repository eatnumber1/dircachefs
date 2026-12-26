// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef FUSEWIRE_FUSE_MOUNT_H_
#define FUSEWIRE_FUSE_MOUNT_H_

// The FUSE mount of dcfs, which dcfs makes with mount(2) (it requires root:
// docs/rules/design/root-required.md; main.cc's MountFuse makes the call).
// It is the call libfuse 3.18.2's fuse_session_mount made for dcfs's
// options until row F440 (lib/mount.c, fuse_kern_mount and fuse_mount_sys),
// byte for byte: test/qemu/guest/mount_flags_mirror_test.cc pins the call
// and the mount's line in the mount table. What libfuse did there and dcfs
// does not:
//  - no FUSE_KERN_DEVICE: the device is /dev/fuse (kFuseDevice);
//  - no fusermount3 after EPERM, and no auto_unmount (dcfs is root, and
//    never unmounts itself);
//  - no retry as type `fuse` after ENODEV (the kernel has had subtypes since
//    long before the oldest dcfs runs on, Linux 6.12);
//  - no /etc/mtab or utab entry (`mount -f`): mountinfo is the table;
//  - no stat of the mount point for the root's type: the mount helper
//    refused one that is not a directory (MountHelperMain), so it is S_IFDIR;
//  - no mount point of the form /dev/fd/N meaning "this device is open
//    already, mounted by the parent" (fuse_session_mount's
//    fuse_mnt_parse_fuse_fd): that is for a server run unprivileged by a
//    privileged parent, and dcfs runs as root and mounts itself; such a
//    MOUNTPOINT is a path like any other (and not a directory: refused);
//  - no opening of /dev/null until descriptors 0 to 2 are taken: the
//    daemon's three descriptors of OpenDaemonDirs (/proc, /run/dcfs and
//    /dev/null, each the lowest free number when opened, all held past the
//    mount) took every one of them that was free, so libfuse's open never
//    kept one.

#include <sys/types.h>

#include <span>
#include <string>
#include <string_view>

namespace dcfs {

// The type the mount has: `fuse` with the subtype dcfs, which mountinfo shows
// and umount(8) finds its helper by (umount.fuse.dcfs).
inline constexpr std::string_view kFuseMountType = "fuse.dcfs";

// Where the FUSE device is, always: libfuse's FUSE_KERN_DEVICE is not
// honoured (russ, 2026-12-22: "We should not have this knob. Just open
// /dev/fuse unconditionally.").
inline constexpr std::string_view kFuseDevice = "/dev/fuse";

// The data of the mount(2): `options` (dcfs's own, each as the kernel reads
// it: default_permissions, allow_other, a context="..."), then the device
// (`device_option`, syscalls::FuseDeviceOption's fd=N), the root's type
// (a directory) and the ids of the daemon's user and group, comma
// separated, in libfuse's order.
std::string FuseMountData(std::span<const std::string> options,
                          std::string_view device_option, uid_t user,
                          gid_t group);

}  // namespace dcfs

#endif  // FUSEWIRE_FUSE_MOUNT_H_
