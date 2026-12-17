// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The descriptor types of the backing filesystem. A call on one reaches the
// overloads of dcfs/backing_syscalls.h, where fault injection and tracing
// hook; the thin calls of dcfs/syscalls.h do not take them, so the compiler
// refuses a raw call. Neither type is made from, or converts to, an int, a
// FileDescriptor, a DirFd or a BorrowedFd, except through BackingAccess.
#ifndef DCFS_BACKING_FD_H_
#define DCFS_BACKING_FD_H_

#include <utility>

#include "absl/base/attributes.h"
#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "dcfs/fd.h"

namespace dcfs {

class BackingAccess;

// An owned descriptor on the backing filesystem. Moveable, not copyable.
class BackingFd {
 public:
  // An invalid descriptor.
  BackingFd() = default;
  ~BackingFd() = default;
  BackingFd(BackingFd &&) noexcept = default;
  // Closes the descriptor it held: FileDescriptor's own move assignment
  // swaps, which would leave the source holding it open.
  BackingFd &operator=(BackingFd &&other) noexcept {
    fd_ = std::exchange(other.fd_, FileDescriptor());
    return *this;
  }
  BackingFd(const BackingFd &) = delete;
  BackingFd &operator=(const BackingFd &) = delete;

  bool valid() const { return fd_.valid(); }

  // close(2), for a clean shutdown; the destructor closes too.
  absl::Status Close() { return fd_.Close(); }

 private:
  friend class BackingAccess;
  explicit BackingFd(FileDescriptor fd) : fd_(std::move(fd)) {}

  FileDescriptor fd_;
};

// The `*at` argument on the backing filesystem, as DirFd is for the thin
// calls: a borrowed BackingFd, or AT_FDCWD for an absolute path that names a
// backing object (Cwd()). Not for keeping: it refers to the descriptor it
// was made from.
class BackingDirFd {
 public:
  // Explicit: a call borrows its descriptor in the open, `BackingDirFd(fd)`,
  // as it names `BackingDirFd::Cwd()` for the current directory.
  explicit BackingDirFd(const BackingFd &fd ABSL_ATTRIBUTE_LIFETIME_BOUND)
      : fd_(&fd) {}

  // The current directory, AT_FDCWD.
  static BackingDirFd Cwd() { return {}; }

  // The borrowed descriptor, or null for the current directory.
  const BackingFd *absl_nullable descriptor() const { return fd_; }

 private:
  BackingDirFd() = default;

  const BackingFd *absl_nullable fd_ = nullptr;
};

// The only way into and out of a BackingFd. Its members are public because
// the holders are free functions, which a friend declaration cannot name;
// tools/style_matchers/backing_access.query reports a reference to one
// outside the holders' files.
class BackingAccess {
 public:
  BackingAccess() = delete;

  // A BackingFd that owns `fd`.
  static BackingFd Wrap(FileDescriptor fd) { return BackingFd(std::move(fd)); }

  // The FileDescriptor inside, which the BackingFd keeps owning.
  static const FileDescriptor &Get(const BackingFd &fd) { return fd.fd_; }

  // The FileDescriptor inside, which the BackingFd stops owning. The caller
  // passes it by std::move.
  static FileDescriptor Release(BackingFd fd) { return std::move(fd.fd_); }
};

}  // namespace dcfs

#endif  // DCFS_BACKING_FD_H_
