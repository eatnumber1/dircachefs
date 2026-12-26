// Known-bad input of raw_syscall.query: a call of a libc function (a name of
// tools/raw_syscalls_names.txt declared outside our sources) anywhere in our
// C++, also beside a dcfs::syscalls overload of the same name.
#include <grp.h>
#include <sys/syscall.h>
#include <unistd.h>

#include <cstddef>
#include <cstdio>
#include <filesystem>
#include <fstream>

#include "absl/status/status.h"
#include "absl/time/clock.h"

namespace dcfs {

class BackingFd {};

namespace syscalls {

absl::Status fsync(int fd);
absl::Status fsync(const BackingFd &fd);

int in_an_initializer = ::fsync(1);  // HIT
int with_no_wrapper = chroot("/");  // HIT
inline auto in_a_lambda = [] { return ::fsync(1); };  // HIT
int in_a_cast = static_cast<int>(::fsync(1));  // HIT
int in_a_braced_cast = int{::fsync(1)};  // HIT

#define RAW_FSYNC(fd) ::fsync(fd)
inline int via_a_macro() { return RAW_FSYNC(1); }  // HIT

}  // namespace syscalls

int Plain(int fd) {
  return close(fd);  // HIT
}

int Credentials() {
  return setreuid(0, 0) +     // HIT
         setregid(0, 0) +     // HIT
         initgroups("a", 0);  // HIT
}

int Qualified(int fd) {
  return ::close(fd);  // HIT
}

int FunctionPointer() {
  int (*p)(int) = &::close;  // HIT
  return p(1);
}

int FunctionReference() {
  auto &f = ::close;  // HIT
  return f(1);
}

template <typename T>
int Uninstantiated(T fd) {
  return ::close(fd);  // HIT
}

template <typename T>
int UninstantiatedUnqualified(T fd) {
  return close(fd);  // HIT
}

long SyscallNumber() {
  return ::syscall(SYS_getpid);  // HIT
}

long SyscallNumberUnqualified() {
  return syscall(SYS_gettid);  // HIT
}

}  // namespace dcfs

namespace {

[[maybe_unused]] int InAnonymousNamespace(int fd) {
  return ::fdatasync(fd);  // HIT
}

}  // namespace

std::filesystem::path Path();  // HIT

long Size() {
  return std::filesystem::file_size("x");  // HIT
}

std::ifstream in;   // HIT
std::ofstream out;  // HIT

absl::Time Clock() {
  return absl::Now();  // HIT
}

// A libc function our own file declares: glibc declares capget in no header,
// so bedrock/syscalls.cc declares it itself. The declaration is the first step of
// a bypass, and a call of it is a raw syscall whoever declared it.
extern "C" int capget(void *header, void *data);  // HIT

int SelfDeclared(void *header, void *data) {
  return capget(header, data);  // HIT
}

// A redeclaration of a name <unistd.h> declares.
int fsync(int fd);  // HIT

int Redeclared() {
  return fsync(1);  // HIT
}

int StdQualified() {
  return std::rename("a", "b");  // HIT
}

int Parenthesized(int fd) {
  return (close)(fd);  // HIT
}

std::fstream both_ways;  // HIT

namespace fs = std::filesystem;
fs::path through_an_alias;  // HIT

// extern "C" in a namespace is the same entity as the global one
// ([dcl.link]): the reference is named probe::fdatasync, the function is
// ::fdatasync.
namespace probe {
extern "C" int fdatasync(int fd);  // HIT
extern "C" {
int syncfs(int fd);  // HIT
}
}  // namespace probe

int ThroughANamespace() {
  return probe::fdatasync(1);  // HIT
}

int ThroughABlock() {
  return probe::syncfs(1);  // HIT
}
