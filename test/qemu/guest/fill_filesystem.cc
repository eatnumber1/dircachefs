// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/guest/fill_filesystem.h"

#include <fcntl.h>
#include <sys/statfs.h>  // IWYU pragma: keep (struct statfs)
#include <sys/types.h>

#include <cerrno>
#include <cstddef>
#include <string>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "test/qemu/guest/guest.h"

namespace dcfs {
namespace {

absl::Status Allocate(const std::string &path, off_t length) {
  ASSIGN_OR_RETURN(FileDescriptor file,
                   BackingOpenat(DirFd::kCwd, path, O_CREAT | O_WRONLY));
  return BackingFallocate(file, 0, 0, length);
}

}  // namespace

absl::Status FillFilesystem(const std::string &directory) {
  RETURN_IF_ERROR(Mkdir(directory));
  // Made first: later it could fail for want of an inode (xfs).
  std::string tail_path = absl::StrCat(directory, "/tail");
  ASSIGN_OR_RETURN(FileDescriptor tail,
                   BackingOpenat(DirFd::kCwd, tail_path, O_CREAT | O_WRONLY));
  ASSIGN_OR_RETURN(struct statfs fs, syscalls::statfs(directory));
  off_t block = fs.f_bsize;
  int files = 0;
  for (off_t length = static_cast<off_t>(fs.f_bfree) * block; length >= block;
       length /= 2) {
    absl::Status taken = absl::OkStatus();
    while (taken.ok()) {
      taken = Allocate(absl::StrCat(directory, "/f", files++), length);
    }
    if (StatusToErrno(taken) != ENOSPC) return taken;
  }
  std::string zeros(static_cast<size_t>(block), '\0');
  absl::StatusOr<size_t> written = zeros.size();
  for (off_t at = 0; written.ok() && *written == zeros.size(); at += block) {
    written = BackingPwrite(tail, zeros.data(), zeros.size(), at);
  }
  if (!written.ok() && StatusToErrno(written.status()) != ENOSPC) {
    return written.status();
  }
  return BackingSyncfs(tail);
}

}  // namespace dcfs
