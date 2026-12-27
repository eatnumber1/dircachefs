// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The descriptor types of the backing filesystem. A call on one reaches the
// overloads of bedrock/backing_syscalls.h, where fault injection and tracing
// hook; the thin calls of bedrock/syscalls.h do not take them, so the compiler
// refuses a raw call. Neither type is made from, or converts to, an int, a
// FileDescriptor, a DirFd or a BorrowedFd, except through BackingAccess.
#ifndef BEDROCK_BACKING_FD_H_
#define BEDROCK_BACKING_FD_H_

#include <utility>

#include "absl/base/attributes.h"
#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "bedrock/fd.h"

namespace bedrock {

class BackingAccess;

// An owned descriptor on the backing filesystem. Moveable, not copyable.
class BackingFd {
 public:
  // An invalid descriptor.
  BackingFd() = default;
  ~BackingFd() = default;
  BackingFd(BackingFd &&) noexcept = default;
  BackingFd &operator=(BackingFd &&) noexcept = default;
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
// backing object (kCwd). Not for keeping: it refers to the descriptor it
// was made from.
class BackingDirFd {
 public:
  // Explicit: a call borrows its descriptor in the open, `BackingDirFd(fd)`,
  // as it names `BackingDirFd::kCwd` for the current directory.
  explicit BackingDirFd(const BackingFd &fd ABSL_ATTRIBUTE_LIFETIME_BOUND)
      : fd_(&fd) {}

  // The current directory, AT_FDCWD.
  static const BackingDirFd kCwd;
  // The old spelling of kCwd, until its callers are converted (F79).
  static BackingDirFd Cwd() { return kCwd; }

  // The borrowed descriptor, or null for the current directory.
  constexpr const BackingFd *absl_nullable descriptor() const { return fd_; }

 private:
  constexpr BackingDirFd() = default;

  const BackingFd *absl_nullable fd_ = nullptr;
};

inline constexpr BackingDirFd BackingDirFd::kCwd;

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

}  // namespace bedrock

// Code in namespace dcfs writes these names unqualified.
namespace dcfs {
// NOLINTNEXTLINE(google-build-using-namespace): they moved out of dcfs.
using namespace bedrock;
}  // namespace dcfs

#endif  // BEDROCK_BACKING_FD_H_
