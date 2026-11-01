// SPDX-License-Identifier: MIT
#ifndef DCFS_TOOLS_AGENTS_ATOMIC_FILE_H_
#define DCFS_TOOLS_AGENTS_ATOMIC_FILE_H_

#include <sys/types.h>

#include <string_view>

#include "absl/status/status.h"
#include "absl/status/statusor.h"

namespace dcfs::agents {

// Writes `data` to `directory/name` so that a reader of the final name sees
// the old file or the whole new one, never part, and a crash leaves one of
// the two:
//
//   1. the bytes go to `directory/.NAME.tmp` (open(2) O_WRONLY|O_CREAT|O_TRUNC
//      with `mode`), so the stale temp of a crashed write is overwritten;
//   2. the file is fsync(2)ed and closed;
//   3. rename(2) puts the temp over `directory/NAME`, replacing a file that
//      is there atomically;
//   4. the directory is fsync(2)ed, so the new name survives a power loss.
//
// `name` must be one path component: the call refuses (InvalidArgument,
// nothing created) an empty `name`, one containing '/' and one starting with
// '.', "." and ".." included. The temp files are `.NAME.tmp` and the hidden
// files readers skip start with '.', so nothing else of the spool may.
//
// A failure after the temp file exists removes it (best effort) and returns
// the first error; the caller retries the whole call, which starts from the
// temp name again. A failure of the directory fsync has already renamed the
// new file into place, so the write did happen: the error says the name's
// durability is unknown, not that the file is missing.
absl::Status WriteFileAtomically(std::string_view directory,
                                 std::string_view name,
                                 std::string_view data, mode_t mode);

// The whole contents of the file at `path`, read in chunks until EOF. A
// missing file is NotFound, as the syscall layer reports it.
absl::StatusOr<std::string> ReadFileContents(std::string_view path);

}  // namespace dcfs::agents

#endif  // DCFS_TOOLS_AGENTS_ATOMIC_FILE_H_
