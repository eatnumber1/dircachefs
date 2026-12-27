// Known-bad input of raw_fd_access.query: an int taken out of a
// FileDescriptor, outside the files that hold the passkey: through
// operator*, through Release, and through the FdAccess helpers that make the
// passkey. FileDescriptor and FdAccess here stand in for bedrock/fd.h and
// bedrock/fd_raw.h; the matcher names the real classes.
#include <utility>

namespace bedrock {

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

// Shaped like bedrock/fd_raw.h: member templates, the descriptor() form for
// DirFd. This file is no holder, so the matcher reports the calls in the
// templates too.
class FdAccess {
 public:
  template <typename Fd>
  static int Get(const Fd &fd) {
    if constexpr (requires { fd.descriptor(); }) {
      const auto *descriptor = fd.descriptor();
      return descriptor == nullptr ? -100 : Get(*descriptor);  // HIT
    } else {
      return fd.operator*(FdKey());  // HIT
    }
  }

  template <typename Fd>
  static int Release(Fd &&fd) {
    return std::forward<Fd>(fd).Release(FdKey());  // HIT
  }
};

int DescriptorNumber(const FileDescriptor &fd);
int ReleaseDescriptor(FileDescriptor fd);
int LowestFreeDescriptor();

namespace syscalls {

int call_with_fd(const FileDescriptor &fd, int (*call)(int));

}  // namespace syscalls

int ThroughOperator(const FileDescriptor &fd) {
  return fd.operator*(FdKey());  // HIT
}

int ThroughRelease(FileDescriptor fd) {
  return std::move(fd).Release(FdKey());  // HIT
}

int ThroughGet(const FileDescriptor &fd) {
  return FdAccess::Get(fd);  // HIT
}

int ThroughAccessRelease(FileDescriptor fd) {
  return FdAccess::Release(std::move(fd));  // HIT
}

int ThroughDirFd(const DirFd &dir) {
  return FdAccess::Get(dir);  // HIT
}

int ThroughDescriptorNumber(const FileDescriptor &fd) {
  return DescriptorNumber(fd);  // HIT
}

int ThroughReleaseDescriptor(FileDescriptor fd) {
  return ReleaseDescriptor(std::move(fd));  // HIT
}

int ThroughLowestFreeDescriptor() {
  return LowestFreeDescriptor();  // HIT
}

int ThroughCallWithFd(const FileDescriptor &fd) {
  return syscalls::call_with_fd(fd, [](int raw) { return raw; });  // HIT
}

}  // namespace bedrock
