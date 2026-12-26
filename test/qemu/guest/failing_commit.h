// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef TEST_QEMU_GUEST_FAILING_COMMIT_H_
#define TEST_QEMU_GUEST_FAILING_COMMIT_H_

// An NFS server that takes a WRITE and refuses its COMMIT: both run in the
// test's guest, the export on a device-mapper disk.

#include <cstdint>
#include <string>
#include <string_view>

#include "absl/functional/function_ref.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/fd.h"
#include "bedrock/testonly/dm_device.h"

namespace dcfs {

// The server's disk: `disk`, a linear device over the whole of `backing`
// (/dev/dcfs-scsi/sdb), of `sectors`. Its ext4 has no journal: a WRITE never
// waits for the disk then.
struct ServedDisk {
  DmDevice &disk;
  std::string backing;
  uint64_t sectors = 0;
};

// Writes a page of 'x' with `writer` into a file, which is `served` on the
// server, of that one page and on its disk already; runs `sync` on a thread
// once its COMMIT is under way, waiting for the disk; and then has the disk
// refuse the page, as it does until the caller switches it back. `on_client`
// is the file on the client's own mount. Returns the errno of `sync`.
absl::StatusOr<int> FailTheCommitUnder(const ServedDisk &server,
                                       const std::string &served,
                                       const FileDescriptor &writer,
                                       const FileDescriptor &on_client,
                                       absl::FunctionRef<absl::Status()> sync);

}  // namespace dcfs

#endif  // TEST_QEMU_GUEST_FAILING_COMMIT_H_
