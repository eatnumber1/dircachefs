// Known-good input of raw_syscall.query: no call of a libc function. A call
// of a dcfs::syscalls wrapper, a call and a declaration of an overload on a
// descriptor type, a member function, another namespace's function and a
// function of our own that shares a libc name are not raw syscalls. No line
// here is marked HIT.
#include <unistd.h>

#include <cstddef>
#include <functional>

#include "absl/status/status.h"
#include "absl/status/statusor.h"

namespace dcfs {

class BackingFd {};

struct File {
  int close() { return 0; }
  int read(void *, size_t) { return 0; }
};

namespace syscalls {

absl::Status fsync(int fd);
absl::Status fsync(const BackingFd &fd);
absl::StatusOr<size_t> read(const BackingFd &fd, void *buf, size_t n);

template <int kMode>
absl::Status fdatasync(const BackingFd &fd);

// An unqualified name inside the namespace finds the overloads and hides
// libc's.
int unqualified(int fd) { return fsync(fd).ok() ? 0 : 1; }
int with_a_backing_fd(const BackingFd &fd) { return fsync(fd).ok() ? 0 : 1; }
int good_initializer = fsync(1).ok() ? 0 : 1;
inline auto good_lambda = [](const BackingFd &fd) { return fsync(fd); };

template <typename T>
absl::Status Dependent(T fd) {
  return fsync(fd);
}

}  // namespace syscalls

int Wrapper(int fd, const BackingFd &backing) {
  File f;
  File *p = &f;
  auto bound = std::bind(&File::close, p);
  absl::Status status = syscalls::fsync(fd);
  absl::Status backed = syscalls::fsync(backing);
  return f.close() + p->close() + f.read(nullptr, 0) + bound() +
         static_cast<int>(status.ok()) + static_cast<int>(backed.ok());
}

int FunctionNamedLikeAType(int fd) {
  struct stat_like {};
  return fd + static_cast<int>(sizeof(stat_like));
}

}  // namespace dcfs

// A function of the repository with a libc name and C++ linkage, in the global
// namespace, is a symbol of its own, not libc's: isExternC() tells them apart.
int pivot_root(const char *, const char *) { return 0; }

int Own() { return pivot_root("a", "b"); }

int rseq(int x) { return x; }

int OwnRseq() { return rseq(1); }
