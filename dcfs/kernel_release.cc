// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/kernel_release.h"

#include <cstdint>
#include <string_view>

#include "dcfs/backing_filesystem.h"

namespace dcfs {

bool SyncfsFailsOnStoppedSource(std::string_view release, int64_t f_type) {
  return BackingFilesystemFor(f_type, release).syncfs_fails_when_stopped;
}

}  // namespace dcfs
