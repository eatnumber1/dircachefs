// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_TOOLS_AGENTS_ATOMIC_FILE_H_
#define DCFS_TOOLS_AGENTS_ATOMIC_FILE_H_

#include <sys/types.h>

#include <cstddef>
#include <string>
#include <string_view>

#include "absl/status/status.h"
#include "absl/status/statusor.h"

namespace dcfs::agents {

// What WriteFileAtomically does when `directory/name` exists: replace it (the
// outbox and the runner's records, which rewrite their files) or refuse (a
// name that is the writer's alone to make: a second writer of the same name is
// an error, not a lost file). kRefuse opens the temp with O_EXCL and renames
// with renameat2(2) RENAME_NOREPLACE: a taken name or temp is AlreadyExists,
// the file there untouched. A writer that crashes before its rename leaves
// `.NAME.tmp`, which refuses every later kRefuse write of NAME (F459 books a
// sweep).
enum class Existing { kReplace, kRefuse };

// Writes `data` to `directory/name`: a reader of the final name sees the old
// file or the whole new one, never part, and a crash leaves one of the two.
// The bytes go to `directory/.NAME.tmp`, are fsync(2)ed, rename(2) puts the
// temp over the final name, and the directory is fsync(2)ed (man pages cited
// at the lines in atomic_file.cc).
// `name` must be one path component: refused (InvalidArgument, nothing
// created) when empty, with a '/' or a leading '.' (readers skip those). A
// failure after the temp was created removes it and returns the first error;
// a failure of the last fsync has already renamed the file into place.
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
