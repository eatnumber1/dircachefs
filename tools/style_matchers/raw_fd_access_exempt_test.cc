// Known-good input of raw_fd_access.query for a file that holds the passkey:
// the matcher's holder list names this fixture, so the calls that the bad
// fixture has are not reported here.
#include <utility>

namespace dcfs {

class FdKey {};

class FileDescriptor {
 public:
  int operator*(FdKey) const;
  int Release(FdKey) &&;
};

class DirFd {
 public:
  const FileDescriptor *descriptor() const;
};

// Shaped like dcfs/fd_raw.h: member templates, the descriptor() form for DirFd.
class FdAccess {
 public:
  template <typename Fd>
  static int Get(const Fd &fd) {
    if constexpr (requires { fd.descriptor(); }) {
      const auto *descriptor = fd.descriptor();
      return descriptor == nullptr ? -100 : Get(*descriptor);
    } else {
      return fd.operator*(FdKey());
    }
  }

  template <typename Fd>
  static int Release(Fd &&fd) {
    return std::forward<Fd>(fd).Release(FdKey());
  }
};

namespace testonly {

int DescriptorNumber(const FileDescriptor &fd);
int ReleaseDescriptor(FileDescriptor fd);
int LowestFreeDescriptor();

}  // namespace testonly

namespace syscalls {

int call_with_fd(const FileDescriptor &fd, int (*call)(int));

}  // namespace syscalls

int HolderGet(const FileDescriptor &fd) { return FdAccess::Get(fd); }

int HolderRelease(FileDescriptor fd) {
  return FdAccess::Release(std::move(fd));
}

int HolderDirect(const FileDescriptor &fd) { return fd.operator*(FdKey()); }

int HolderDirFd(const DirFd &dir) { return FdAccess::Get(dir); }

int HolderNumbers(const FileDescriptor &fd) {
  return testonly::DescriptorNumber(fd) + testonly::LowestFreeDescriptor();
}

int HolderCallWithFd(const FileDescriptor &fd) {
  return syscalls::call_with_fd(fd, [](int raw) { return raw; });
}

}  // namespace dcfs
