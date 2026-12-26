// Known-bad input of backing_access.query: a BackingFd made or unwrapped
// outside the files that hold BackingAccess, by a call, through an alias, as
// a function pointer, as the argument of a template and by a
// using-declaration. BackingFd, FileDescriptor and BackingAccess here stand
// in for bedrock/backing_fd.h and bedrock/fd.h; the matcher names the real classes.
#include <utility>

namespace dcfs {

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

// Each use of kFunction in an instantiation is a synthesized reference to
// the argument, located in this body, which is no reference of its own.
template <auto kFunction>
int Apply() {
  return kFunction == nullptr ? 0 : 1;
}

BackingFd Make(FileDescriptor fd) {
  return BackingAccess::Wrap(std::move(fd));  // HIT
}

const FileDescriptor &Read(const BackingFd &fd) {
  return BackingAccess::Get(fd);  // HIT
}

FileDescriptor Take(BackingFd fd) {
  return BackingAccess::Release(std::move(fd));  // HIT
}

using Access = BackingAccess;  // HIT
typedef BackingAccess Typedefed;  // HIT

const FileDescriptor &ThroughAlias(const BackingFd &fd) {
  return Access::Get(fd);  // HIT
}

const FileDescriptor &(*PointerToGet())(const BackingFd &) {
  return &BackingAccess::Get;  // HIT
}

int ThroughTemplate() {
  return Apply<&BackingAccess::Get>();  // HIT
}

Holder<&BackingAccess::Get> held;  // HIT

// A default template argument that names the member of a dependent type:
// only the instantiation has a concrete reference to Get.
template <class T, auto F = &T::Get>  // HIT
const FileDescriptor &Peek(const BackingFd &fd) {
  return F(fd);
}

const FileDescriptor &CallPeek(const BackingFd &fd) {
  return Peek<BackingAccess>(fd);
}

template <class T, auto F = &T::Get>  // HIT
struct Peeker {};

Peeker<BackingAccess> peeker;

BackingFd MakeThroughObject(BackingAccess &access, FileDescriptor fd) {
  return access.Wrap(std::move(fd));  // HIT
}

class Derived : public BackingAccess {
 public:
  using BackingAccess::Get;  // HIT
};

const FileDescriptor &GetThroughDerived(Derived &derived,
                                      const BackingFd &fd) {
  return derived.Get(fd);  // HIT
}

}  // namespace dcfs
