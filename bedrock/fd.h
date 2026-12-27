// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef BEDROCK_FD_H_
#define BEDROCK_FD_H_

#include <string>

#include "absl/base/attributes.h"
#include "absl/base/nullability.h"
#include "absl/status/status.h"

namespace bedrock {

// The passkey of the constructor from a number, operator* and Release
// (fd_raw.h).
class FdKey;

class FileDescriptor {
 public:
  FileDescriptor();
  // Owns `fd` and closes it: made through FdAccess::Wrap (fd_raw.h), for a
  // number a call of the syscall layer returns. A number that a library owns
  // is a BorrowedFd.
  FileDescriptor(FdKey, int fd);
  ~FileDescriptor();
  // The descriptor's number: for the syscall layer and the libc-boundary
  // adapters alone, through FdAccess (fd_raw.h).
  int operator*(FdKey) const;
  int Release(FdKey) &&;
  // Stops owning the descriptor without closing it, for one that lives as long
  // as the process.
  void Leak() &&;
  bool valid() const;
  absl::Status Close();

  // Moveable, but not copyable. Copying would require dup2
  FileDescriptor(FileDescriptor &&) noexcept;
  FileDescriptor(const FileDescriptor &) = delete;
  FileDescriptor &operator=(FileDescriptor &&) noexcept;
  FileDescriptor &operator=(const FileDescriptor &) = delete;

 private:
  int fd_ = -1;
};

// The descriptor argument of an `*at` call: a borrowed FileDescriptor, named
// for the argument's role (the directory that a relative path resolves
// against, or with AT_EMPTY_PATH the object itself), or the current
// directory, which is only kCwd (AT_FDCWD as an int is not a DirFd). Not for
// keeping: it refers to the descriptor it was made from.
class DirFd {
 public:
  // Implicit so that a call passes its descriptor as it is.
  DirFd(const FileDescriptor &fd  // NOLINT(google-explicit-constructor)
            ABSL_ATTRIBUTE_LIFETIME_BOUND)
      : fd_(&fd) {}

  // The current directory, AT_FDCWD.
  static const DirFd kCwd;
  // The old spelling of kCwd, until its callers are converted (F79).
  static DirFd Cwd() { return kCwd; }

  // The borrowed descriptor, or null for the current directory.
  constexpr const FileDescriptor *absl_nullable descriptor() const {
    return fd_;
  }

 private:
  constexpr DirFd() = default;

  const FileDescriptor *absl_nullable fd_ = nullptr;
};

inline constexpr DirFd DirFd::kCwd;

// A descriptor that something else owns and closes, seen as a FileDescriptor
// for the calls that take one: the number a libc hook is called with, or one a
// library hands over. It never closes the number.
class BorrowedFd {
 public:
  explicit BorrowedFd(int fd);
  ~BorrowedFd();

  BorrowedFd(const BorrowedFd &) = delete;
  BorrowedFd &operator=(const BorrowedFd &) = delete;
  BorrowedFd(BorrowedFd &&) = delete;
  BorrowedFd &operator=(BorrowedFd &&) = delete;

  const FileDescriptor &get() const { return fd_; }

 private:
  FileDescriptor fd_;
};

// "/proc/self/fd/<n>": a path that reaches what the descriptor refers to,
// even an O_PATH descriptor that open files refuse to act on.
std::string ProcFdPath(const FileDescriptor &fd);

// "/proc/self/fdinfo/<n>": the descriptor's fdinfo file.
std::string ProcFdInfoPath(const FileDescriptor &fd);

}  // namespace bedrock

// Code in namespace dcfs writes these names unqualified.
namespace dcfs {
// NOLINTNEXTLINE(google-build-using-namespace): they moved out of dcfs.
using namespace bedrock;
}  // namespace dcfs

#endif  // BEDROCK_FD_H_
