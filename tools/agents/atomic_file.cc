// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/agents/atomic_file.h"

#include <fcntl.h>
#include <linux/fs.h>  // RENAME_NOREPLACE
#include <sys/stat.h>
#include <sys/types.h>

#include <algorithm>
#include <array>
#include <cerrno>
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

// Writes `data` to the open file `fd` and makes it durable.
absl::Status WriteAndSync(FileDescriptor &fd, std::string_view data) {
  RETURN_IF_ERROR(foreman::WriteAll(fd, data));
  // fsync(2) of the file: its "modified in-core data" must reach the storage
  // device "so that all changed information can be retrieved even if the
  // system crashes or is rebooted", before the file takes its name.
  RETURN_IF_ERROR(backing::Fsync(fd));
  return fd.Close();
}

}  // namespace

absl::Status WriteFileAtomically(std::string_view directory,
                                 std::string_view name, std::string_view data,
                                 mode_t mode, Existing existing) {
  if (!IsOneComponent(name)) {
    // The name itself is not printed: file names are bytes (dcfs/escape.h),
    // and the caller has it.
    return InvalidArgumentErrorBuilder()
           << "the name must be one path component: not empty, with no '/' "
              "and no leading '.'";
  }
  std::string temp_path = absl::StrCat(directory, "/.", name, ".tmp");
  std::string final_path = absl::StrCat(directory, "/", name);

  // open(2), O_CLOEXEC added. kReplace: O_TRUNC overwrites the stale temp of
  // a crashed write. kRefuse: O_EXCL "Ensure that this call creates the file:
  // if this flag is specified in conjunction with O_CREAT, and pathname
  // already exists, then open() fails with the error EEXIST" (AlreadyExists),
  // so a temp that another writer holds is neither truncated nor shared, and
  // the failure comes before this call has created anything to remove.
  ASSIGN_OR_RETURN(FileDescriptor fd,
                   syscalls::open(temp_path,
                                  existing == Existing::kRefuse
                                      ? O_WRONLY | O_CREAT | O_EXCL
                                      : O_WRONLY | O_CREAT | O_TRUNC,
                                  mode));

  // A failure from here on removes the temp file this call created (best
  // effort) and returns the first error; the rename is the commit.
  absl::Cleanup remove_temp = [&temp_path] {
    syscalls::unlink(temp_path).IgnoreError();
  };
  RETURN_IF_ERROR(WriteAndSync(fd, data));
  RETURN_IF_ERROR(existing == Existing::kRefuse
                      // renameat2(2) RENAME_NOREPLACE: an existing newpath is
                      // an error, EEXIST, AlreadyExists (spool_runner.cc
                      // MoveAsideToBad uses it the same way).
                      ? backing::Renameat2(DirFd::Cwd(), temp_path,
                                           DirFd::Cwd(), final_path,
                                           RENAME_NOREPLACE)
                      // rename(2): "If newpath already exists, it will be
                      // atomically replaced, so that there is no point at
                      // which another process attempting to access newpath
                      // will find it missing."
                      : syscalls::rename(temp_path, final_path));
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

absl::StatusOr<std::string> ReadBoundedRegularFile(std::string_view path,
                                                   size_t max_bytes) {
  // fifo(7): "Normally, opening the FIFO blocks until the other end is opened
  // also", but with O_NONBLOCK "opening for read-only succeeds even if no one
  // has opened on the write side yet", so a FIFO is opened here and refused
  // below. open(2) O_NOFOLLOW: "If the trailing component (i.e., basename) of
  // pathname is a symbolic link, then the open fails, with the error ELOOP".
  absl::StatusOr<FileDescriptor> opened =
      syscalls::open(path, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
  if (!opened.ok()) {
    // Every status of the syscall layer carries its errno; 0 is no errno.
    if (GetErrnoFromStatus(opened.status()).value_or(0) == ELOOP) {
      return InvalidArgumentErrorBuilder() << "not a regular file";
    }
    return opened.status();
  }
  FileDescriptor fd = *std::move(opened);
  ASSIGN_OR_RETURN(struct stat st, backing::Fstat(fd));
  if (!S_ISREG(st.st_mode)) {
    return InvalidArgumentErrorBuilder() << "not a regular file";
  }
  std::string contents;
  std::array<char, kReadChunkBytes> chunk{};
  while (contents.size() <= max_bytes) {
    size_t want = std::min(chunk.size(), max_bytes + 1 - contents.size());
    ASSIGN_OR_RETURN(size_t n, backing::Read(fd, chunk.data(), want));
    if (n == 0) break;  // read(2): 0 means end of file
    contents.append(chunk.data(), n);
  }
  return contents;
}

}  // namespace dcfs::agents
