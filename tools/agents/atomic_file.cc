// SPDX-License-Identifier: MIT
#include "tools/agents/atomic_file.h"

#include <fcntl.h>
#include <sys/types.h>

#include <array>
#include <cstddef>
#include <string>
#include <string_view>
#include <utility>

#include "absl/cleanup/cleanup.h"
#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "dcfs/backing_syscalls.h"
#include "dcfs/fd.h"
#include "dcfs/status.h"
#include "dcfs/syscalls.h"
#include "tools/agents/foreman_io.h"

namespace dcfs::agents {
namespace {

// The read chunk of ReadFileContents (chosen: 4 KiB, one page on x86-64; the
// contents read do not depend on it, as dcfs/testonly/files.h says of the
// same choice).
constexpr size_t kReadChunkBytes = 4096;

// A name one path component long: the temp files are `.NAME.tmp` and the
// hidden files readers skip start with '.', so a name of the spool may not
// be empty, carry a '/' (it would leave `directory`) or start with '.' ("."
// and ".." name directories).
bool IsOneComponent(std::string_view name) {
  return !name.empty() && !absl::StrContains(name, '/') &&
         !name.starts_with('.');
}

}  // namespace

absl::Status WriteFileAtomically(std::string_view directory,
                                 std::string_view name,
                                 std::string_view data, mode_t mode) {
  if (!IsOneComponent(name)) {
    // The name itself is not printed: file names are bytes (dcfs/escape.h),
    // and the caller has it.
    return InvalidArgumentErrorBuilder()
           << "the name must be one path component: not empty, with no '/' "
              "and no leading '.'";
  }
  const std::string temp_path = absl::StrCat(directory, "/.", name, ".tmp");
  const std::string final_path = absl::StrCat(directory, "/", name);

  // open(2), O_CLOEXEC added; O_TRUNC overwrites the stale temp of a crashed
  // write.
  ASSIGN_OR_RETURN(
      FileDescriptor fd,
      syscalls::open(temp_path, O_WRONLY | O_CREAT | O_TRUNC, mode));
  // From here a failure removes the temp file (best effort) and returns the
  // first error; the rename below is the commit, and its success cancels the
  // removal.
  absl::Cleanup remove_temp =
      [&temp_path] { syscalls::unlink(temp_path).IgnoreError(); };

  // fsync(2) of the file: its "modified in-core data" must reach the storage
  // device "so that all changed information can be retrieved even if the
  // system crashes or is rebooted", before the file takes its name.
  RETURN_IF_ERROR(foreman::WriteAll(fd, data));
  RETURN_IF_ERROR(backing::Fsync(fd));
  RETURN_IF_ERROR(fd.Close());

  // rename(2): "If newpath already exists, it will be atomically replaced, so
  // that there is no point at which another process attempting to access
  // newpath will find it missing."
  RETURN_IF_ERROR(syscalls::rename(temp_path, final_path));
  std::move(remove_temp).Cancel();

  // fsync(2) of the directory: a file's fsync "does not necessarily ensure
  // that the entry in the directory containing the file has also reached
  // disk", and the rename's entry is this directory's.
  return foreman::FsyncDirectory(directory);
}

absl::StatusOr<std::string> ReadFileContents(std::string_view path) {
  ASSIGN_OR_RETURN(FileDescriptor fd, syscalls::open(path, O_RDONLY));
  std::string contents;
  std::array<char, kReadChunkBytes> chunk{};
  while (true) {
    ASSIGN_OR_RETURN(size_t n, backing::Read(fd, chunk.data(), chunk.size()));
    if (n == 0) break;  // read(2): 0 means end of file
    contents.append(chunk.data(), n);
  }
  return contents;
}

}  // namespace dcfs::agents
