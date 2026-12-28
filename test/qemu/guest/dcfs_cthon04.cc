// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/guest/dcfs_cthon04.h"

#include <memory>
#include <string>

#include "absl/base/nullability.h"
#include "absl/status/statusor.h"
#include "test/qemu/guest/dcfs_mount.h"

namespace dcfs {

absl::StatusOr<std::unique_ptr<DaemonMount> absl_nonnull>
DcfsCthon04Test::StartFileSystem(const std::string &source,
                                 const std::string &mount) const {
  return StartDcfsMount(
      {.source = source, .mountpoint = mount, .cache_db = "/cache/dcfs.db"});
}

}  // namespace dcfs
