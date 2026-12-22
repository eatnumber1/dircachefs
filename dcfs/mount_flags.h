// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_MOUNT_FLAGS_H_
#define DCFS_MOUNT_FLAGS_H_

#include <sys/statvfs.h>

#include <cstdint>
#include <string>
#include <vector>

#include "absl/status/statusor.h"

namespace dcfs {

// The per-mount flags the dcfs mount takes from the backing mount (russ,
// 2026-12-21: "yes we should mirror the backing's no-suid no-dev and
// no-exec"): present on the dcfs mount when the backing mount has them,
// absent when it has not. Behave like the backing: before, libfuse's forced
// nosuid,nodev made the dcfs mount stricter than a backing that allows both.
struct MountFlags {
  bool nosuid = false;
  bool nodev = false;
  bool noexec = false;
};

// What the administrator asked of one flag, as the mount helper reads
// mount(8)'s options: `nosuid` is stricter than the backing may be, `suid`
// looser.
enum class FlagRequest { kUnasked, kStricter, kLooser };

struct MountFlagRequest {
  FlagRequest nosuid = FlagRequest::kUnasked;
  FlagRequest nodev = FlagRequest::kUnasked;
  FlagRequest noexec = FlagRequest::kUnasked;
};

// The flags of a mount from its statvfs(3) f_flag (ST_NOSUID, ST_NODEV,
// ST_NOEXEC).
MountFlags MountFlagsOf(const struct statvfs &vfs);

// The flags the dcfs mount gets when the backing mount has `backing` and the
// administrator asked `request` (russ, 2026-12-21: "the mount helper may
// apply mount's generic flags to make our mount stricter, yes."): each flag
// is set if the backing has it or the administrator asked for it, so the
// mount is never looser than the backing. A request for the looser one
// (suid, dev or exec) where the backing has the flag is an InvalidArgument
// that names it: libmount adds none of those on its own
// (mount_dcfs_systemd.sh pins it), so it was typed.
absl::StatusOr<MountFlags> ApplyRequest(const MountFlags &backing,
                                        const MountFlagRequest &request);

// The arguments that give libfuse's mount exactly `flags`: for each of the
// three, the no- spelling when set and the plain one (suid, dev, exec) when
// not. libfuse starts from nosuid,nodev and its keys clear or set the flag
// (lib/mount.c, parse_mount_opts), so every one is named, in the order
// suid, dev, exec.
std::vector<std::string> LibfuseMountFlags(const MountFlags &flags);

// The mountflags of the dcfs mount's mount(2): MS_NOSUID, MS_NODEV and
// MS_NOEXEC as `flags` has them, MS_RDONLY when `read_only` (dcfs.ro), and
// nothing else (libfuse 3.18.2 gave the kernel the same word: lib/mount.c,
// fuse_mount_sys, with every one of the three named, as dcfs named them).
uint64_t MountFlagWord(const MountFlags &flags, bool read_only);

}  // namespace dcfs

#endif  // DCFS_MOUNT_FLAGS_H_
