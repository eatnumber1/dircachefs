// SPDX-License-Identifier: MIT
#ifndef DCFS_TOOLS_AGENTS_ATOMIC_FILE_H_
#define DCFS_TOOLS_AGENTS_ATOMIC_FILE_H_

#include <sys/types.h>

#include <cstddef>
#include <string>
#include <string_view>

#include "absl/status/status.h"
#include "absl/status/statusor.h"

namespace dcfs::agents {

// Writes `data` to `directory/name` so that a reader of the final name sees
// the old file or the whole new one, never part, and a crash leaves one of
// the two: the bytes go to `directory/.NAME.tmp` (open(2) O_WRONLY|O_CREAT|
// O_TRUNC with `mode`, so a crashed write's stale temp is overwritten), the
// file is fsync(2)ed and closed, rename(2) puts the temp over the final name
// atomically, and the directory is fsync(2)ed for the new name's durability.
// The man-page citations are at the lines in atomic_file.cc.

// What WriteFileAtomically does when `directory/name` exists: replace it (the
// outbox and the runner's records, which rewrite their files) or refuse (a
// name that is the writer's alone to make: a second writer of the same name is
// an error, not a lost file).
enum class Existing { kReplace, kRefuse };

// `name` must be one path component: refused (InvalidArgument, nothing
// created) when empty, carrying '/' or starting with '.', "." and ".."
// included (the temp files are `.NAME.tmp` or `.NAME.PID-SEQ.tmp`, and the
// hidden files readers skip start with '.'). A failure after the temp file
// exists removes it (best effort) and returns the first error; a failure of
// the last fsync has already renamed the file into place. With
// Existing::kRefuse the temp file gets a per-writer unique name and the rename
// is renameat2(2) RENAME_NOREPLACE: a name that is taken is AlreadyExists, the
// file there untouched and the temp file removed.
absl::Status WriteFileAtomically(std::string_view directory,
                                 std::string_view name, std::string_view data,
                                 mode_t mode,
                                 Existing existing = Existing::kReplace);

// The whole contents of the file at `path`, read in chunks until EOF. A
// missing file is NotFound, as the syscall layer reports it.
absl::StatusOr<std::string> ReadFileContents(std::string_view path);

// The file at `path` for a reader of what another party writes: opened with
// O_NOFOLLOW|O_NONBLOCK|O_CLOEXEC, which must be a regular file (a FIFO, a
// directory, a device or a symlink is InvalidArgument, "not a regular file";
// the open of a FIFO does not block) and read to at most `max_bytes` + 1
// bytes. A result longer than `max_bytes` means the file is larger, and the
// caller's parser refuses it by its size.
absl::StatusOr<std::string> ReadBoundedRegularFile(std::string_view path,
                                                   size_t max_bytes);

}  // namespace dcfs::agents

#endif  // DCFS_TOOLS_AGENTS_ATOMIC_FILE_H_
