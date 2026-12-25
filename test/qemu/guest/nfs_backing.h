// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef TEST_QEMU_GUEST_NFS_BACKING_H_
#define TEST_QEMU_GUEST_NFS_BACKING_H_

// An NFS 4.2 backing in a guest: the guest's own knfsd exports an ext4 disk,
// and the real client mounts the export over loopback
// (guest/nfs_backing_main.cc for the shell tests, guest/nfs_backing_env.cc for
// the C++ ones). The NFS tools run in the Debian tree at /newroot.

#include <string>
#include <string_view>

#include "absl/status/status.h"
#include "absl/status/statusor.h"

namespace dcfs {

// The value of dcfs_backing= on the kernel command line, or empty.
absl::StatusOr<std::string> BackingMode();

// The value of the word `name=` on the kernel command line, or empty.
absl::StatusOr<std::string> CmdlineValue(std::string_view name);

// The server's own directory of what TestTmp() is the client's mount of (where
// a test makes what the mount cannot, an access list, before the client has
// seen it); TestTmp() itself where the backing is not NFS.
std::string BackingServerDir();
void SetBackingServerDir(std::string_view dir);

// What the server exports: a disk to mount, or a directory already mounted
// (the C++ tests' disk is mounted by guest/init), which is bound.
struct NfsExport {
  std::string device;
  std::string directory;
  // rpc.mountd --manage-gids: the server replaces the group list of each
  // request with the one its own group database gives for the uid
  // (net/sunrpc/svcauth_unix.c: svcauth_unix_set_client), so that a group the
  // client alone knows is not seen.
  bool manage_gids = false;
};

// The user the server lists in its passwd and group files when it runs
// --manage-gids, with a group of its own and no other: mountd answers the
// lookup of a uid it does not find with no entry, and the server then keeps
// the groups of the request, as without the option.
inline constexpr unsigned kNfsManagedUser = 1004;

// The Debian tree of dcfs_rootfs= mounted at /newroot with /proc, /sys and
// /dev bound in it, as guest/init does for a script; does nothing if it is.
absl::Status EnsureDebian();

// Makes the server on the first call and mounts the client, bound at
// `target`; prints the line NFS-BACKING with the mount's type and version.
absl::Status MountNfsBacking(const NfsExport &source, std::string_view target);

// Exports the export again with `options` (exportfs -o), as the server has it
// from now on; the client's mount stays. The first export is rw,fsid=1,
// no_subtree_check,no_root_squash.
absl::Status ReexportBacking(std::string_view options);

// Ends the server in order: the client's mounts, a sync of the export, the
// export removed, nfsd, mountd and idmapd stopped, the export unmounted and
// shown (dumpe2fs, and e2fsck -fn when `check_disk`: the export's disk is its
// own).
absl::Status StopNfsBacking(bool check_disk);

}  // namespace dcfs

#endif  // TEST_QEMU_GUEST_NFS_BACKING_H_
