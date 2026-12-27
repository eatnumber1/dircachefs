// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The only way to an int out of a FileDescriptor (docs/style.md 1.2,
// ownership): FileDescriptor::operator* and Release take an FdKey, which
// only FdAccess can make, and FdAccess is for the syscall layer and the
// adapters of the libc boundary, the files that tools/style_matchers/
// raw_fd_access.query lists. It depends on no other header, so that the
// libraries of the syscall layer can include it without a cycle; which
// targets may depend on it is a golden (dcfs/fd_raw_users.txt).
#ifndef BEDROCK_FD_RAW_H_
#define BEDROCK_FD_RAW_H_

#include <fcntl.h>

#include <utility>

namespace bedrock {

class FileDescriptor;

class FdKey {
 private:
  friend class FdAccess;
  FdKey() = default;
};

// Its members are public: the holders are free functions of bedrock::syscalls
// and a few files, which a friend declaration cannot name, so the matcher and
// the golden are what keep others out.
class FdAccess {
 public:
  // A FileDescriptor that owns `fd` and closes it: for the syscall layer, and
  // for BorrowedFd, which never lets it close the number.
  template <typename Fd = FileDescriptor>
  static Fd Wrap(int fd) {
    return Fd(FdKey(), fd);
  }

  // The number of a FileDescriptor, which keeps owning it, or of a DirFd
  // (AT_FDCWD for the current directory).
  template <typename Fd>
  static int Get(const Fd &fd) {
    if constexpr (requires { fd.descriptor(); }) {
      const auto *descriptor = fd.descriptor();
      return descriptor == nullptr ? AT_FDCWD : Get(*descriptor);
    } else {
      return fd.operator*(FdKey());
    }
  }

  // The number of a FileDescriptor, which stops owning it: the caller closes
  // it.
  template <typename Fd>
  static int Release(Fd &&fd) {
    return std::forward<Fd>(fd).Release(FdKey());
  }
};

}  // namespace bedrock

// Code in namespace dcfs writes these names unqualified.
namespace dcfs {
// NOLINTNEXTLINE(google-build-using-namespace): they moved out of dcfs.
using namespace bedrock;
}  // namespace dcfs

#endif  // BEDROCK_FD_RAW_H_
