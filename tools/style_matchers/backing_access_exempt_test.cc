// Known-good input of backing_access.query for a file that holds
// BackingAccess: the matcher's holder list names this fixture, so the
// references that the bad fixture has are not reported here. BackingFd,
// FileDescriptor and BackingAccess stand in for bedrock/backing_fd.h and
// bedrock/fd.h.
#include <utility>

namespace bedrock {

class FileDescriptor {};

class BackingAccess;

class BackingFd {
 private:
  friend class BackingAccess;
  FileDescriptor fd_;
};

class BackingAccess {
 public:
  BackingAccess() = delete;
  static BackingFd Wrap(FileDescriptor fd);
  static const FileDescriptor &Get(const BackingFd &fd) { return fd.fd_; }
  static FileDescriptor Release(BackingFd &&fd);
};

template <auto kFunction>
class Holder {};

BackingFd ExemptMake(FileDescriptor fd) {
  return BackingAccess::Wrap(std::move(fd));
}

const FileDescriptor &ExemptRead(const BackingFd &fd) {
  return BackingAccess::Get(fd);
}

FileDescriptor ExemptTake(BackingFd fd) {
  return BackingAccess::Release(std::move(fd));
}

using Access = BackingAccess;
typedef BackingAccess Typedefed;

const FileDescriptor &ExemptThroughAlias(const BackingFd &fd) {
  return Access::Get(fd);
}

const FileDescriptor &(*ExemptPointerToGet())(const BackingFd &) {
  return &BackingAccess::Get;
}

Holder<&BackingAccess::Get> exempt_held;

BackingFd ExemptMakeThroughObject(BackingAccess &access, FileDescriptor fd) {
  return access.Wrap(std::move(fd));
}

class Derived : public BackingAccess {
 public:
  using BackingAccess::Get;
};

const FileDescriptor &ExemptGetThroughDerived(Derived &derived,
                                              const BackingFd &fd) {
  return derived.Get(fd);
}

}  // namespace bedrock
