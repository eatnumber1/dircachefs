// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "dcfs/testonly/backing_adopt.h"

#include <utility>

#include "dcfs/backing_fd.h"
#include "dcfs/fd.h"

namespace dcfs {

BackingFd AdoptBacking(FileDescriptor fd) {
  return BackingAccess::Wrap(std::move(fd));
}

}  // namespace dcfs
