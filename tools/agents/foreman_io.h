// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_TOOLS_AGENTS_FOREMAN_IO_H_
#define DCFS_TOOLS_AGENTS_FOREMAN_IO_H_

#include <sys/types.h>

#include <string_view>

#include "absl/status/status.h"
#include "dcfs/fd.h"

namespace dcfs::foreman {

// Writes all of `data` to `fd` at its offset. write(2) returns the count and
// may write fewer bytes than asked, so the rest is written again; a line cut
// short would not parse. This is progress, not a retry: a write that fails
// fails the call.
absl::Status WriteAll(const FileDescriptor &fd, std::string_view data);

// fsync(2) of the directory `dir`: makes the entries created, renamed or
// removed in it so far durable.
absl::Status FsyncDirectory(std::string_view dir);

// mkdir(2) of `path` and fsync(2) of its parent directory, so that a power loss
// cannot drop the new entry. The parent is synced when the directory was there
// already (AlreadyExists, which is returned): a crash may have come between
// the mkdir and the sync. Any other mkdir failure is returned as it is.
absl::Status MkdirDurable(std::string_view path, mode_t mode);

}  // namespace dcfs::foreman

#endif  // DCFS_TOOLS_AGENTS_FOREMAN_IO_H_
