// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// A backing descriptor for a test whose descriptor some other call made (a
// btrfs subvolume fixture, an open through the dcfs mount). The library is
// testonly, which Bazel enforces: a shipped target cannot depend on it, so
// the shipped code has no way to call BackingAccess::Wrap through it.
#ifndef DCFS_TESTONLY_BACKING_ADOPT_H_
#define DCFS_TESTONLY_BACKING_ADOPT_H_

#include "bedrock/backing_fd.h"
#include "bedrock/fd.h"

namespace dcfs {

// `fd`, owned as a descriptor on the backing filesystem.
BackingFd AdoptBacking(FileDescriptor fd);

}  // namespace dcfs

#endif  // DCFS_TESTONLY_BACKING_ADOPT_H_
