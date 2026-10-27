// SPDX-License-Identifier: MIT
#ifndef DCFS_TOOLS_AGENTS_FOREMAN_IO_H_
#define DCFS_TOOLS_AGENTS_FOREMAN_IO_H_

#include <string_view>

#include "absl/status/status.h"
#include "dcfs/fd.h"

namespace dcfs::foreman {

// Writes all of `data` to `fd` at its offset. write(2) returns the count and
// may write fewer bytes than asked, so the rest is written again; a line cut
// short would not parse. This is progress, not a retry: a write that fails
// fails the call.
absl::Status WriteAll(const FileDescriptor &fd, std::string_view data);

}  // namespace dcfs::foreman

#endif  // DCFS_TOOLS_AGENTS_FOREMAN_IO_H_
