// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_SUPERBLOCK_PROBE_H_
#define DCFS_SUPERBLOCK_PROBE_H_

// The stop's first proof (row F3038): whether the superblock of this run's
// mount is gone, and with it every open file, mapping, bind mount and
// namespace copy of the mount, so that nothing can change a file with no
// request any more (formal/dcfs_steps.tla, StopSeesGone), whatever RELEASE
// the connection's end dropped. The device read's ENODEV does not say so: an
// abort through fusectl and `umount -f` of a busy mount give it too
// (known_bugs/stop_trusts_abort). Where the mount lives on, the second proof
// (NoOpenFileLeft in dcfs/backing.h) asks of each file.
//
// The question is quotactl(2) of a block special file with the mount's
// device number, made in a tmpfs of the probe's own. It takes the
// superblock's s_umount, which the kernel's teardown holds to its end, so
// the answer comes after a teardown in progress; it reads no disk. Pinned on
// each tested kernel by test/qemu/guest/kernel_facts_fusectl_test.cc.

#include <cstdint>
#include <optional>
#include <utility>

#include "absl/status/statusor.h"
#include "bedrock/fd.h"

namespace dcfs {

class SuperblockProbe {
 public:
  // The probe of the mount whose device is (0, `minor_number`), asked once
  // now, while the mount lives. Call it after the mount and before the
  // daemon serves its first request: the question waits for s_umount, and
  // what may hold it then waits for no reply of the daemon's (there is no
  // inode but the root and no dirty page to write back), as it might later.
  // It never fails the start: whatever goes wrong (logged) leaves a probe
  // that proves nothing.
  static SuperblockProbe Of(uint32_t minor_number);

  // Whether the superblock is proven gone. Only for a daemon whose device
  // read returned ENODEV: the connection is aborted then, so the wait for
  // s_umount ends without the daemon; after any other end it might wait for
  // a syncfs(2) that waits for the daemon. False: alive, or not known.
  bool Gone() const;

 private:
  // The special file, O_PATH, in a detached tmpfs that lives as long as it is
  // open.
  static absl::StatusOr<FileDescriptor> MakeNode(uint32_t minor_number);
  // The same, once it has answered ENOSYS.
  static absl::StatusOr<FileDescriptor> NodeOfALiveMount(uint32_t minor_number);
  // quotactl's errno for the special file `node`.
  static int Ask(const FileDescriptor &node);

  explicit SuperblockProbe(std::optional<FileDescriptor> node)
      : node_(std::move(node)) {}

  // Set only if the live mount answered ENOSYS (a superblock with no quota
  // operations, FUSE's). Else ENODEV would prove nothing: a kernel without a
  // block layer always answers it, and Linux 6.12 and 6.18 do while an older
  // dying superblock with the same number is still listed ahead of this one
  // (fs/super.c:user_get_super stops at the first; superblocks are listed in
  // the order they were made, so none can come ahead later).
  // Pinned: FusectlFactsTest.TheProbeWaitsForAPlainUnmountsTeardown
  // Read, not pinned: the older one, which no test can put ahead.
  std::optional<FileDescriptor> node_;
};

}  // namespace dcfs

#endif  // DCFS_SUPERBLOCK_PROBE_H_
