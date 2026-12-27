// Known-good input of backing_access.query: descriptors passed on, moved and
// asked whether they are valid, and the Wrap, Get and Release of another
// class. BackingFd, FileDescriptor and BackingAccess stand in for
// bedrock/backing_fd.h and bedrock/fd.h.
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
  static BackingFd Wrap(FileDescriptor fd);
  static const FileDescriptor &Get(const BackingFd &fd) { return fd.fd_; }
  static FileDescriptor Release(BackingFd &&fd);
};

class Counter {
 public:
  static int Wrap(int count) { return count; }
  static int Get(int count) { return count; }
  static int Release(int count) { return count; }
};

int CountOf(int count) {
  return Counter::Wrap(count) + Counter::Get(count) + Counter::Release(count);
}

BackingFd Hand(BackingFd fd) { return fd; }

BackingFd Move(BackingFd &fd) { return std::move(fd); }

}  // namespace bedrock
