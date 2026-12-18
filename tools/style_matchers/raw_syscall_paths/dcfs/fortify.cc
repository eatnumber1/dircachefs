// Fixture of raw_syscall.query for glibc's fortified inline wrappers: under
// _FORTIFY_SOURCE with optimization, read and the others are inline functions
// of a system header that call __read_chk and its kin. A call of the name is
// still a call of the libc function, and the fortified body is in a system
// header, not ours. The HIT marks are the whole report
// (style_checks.fixture_problems).
#define __OPTIMIZE__ 1
#define _FORTIFY_SOURCE 2
#include <fcntl.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <unistd.h>

#include <cstddef>

static_assert(__USE_FORTIFY_LEVEL == 2, "fortify is on");

// The fortified entry points exist, so the calls below went through them.
[[maybe_unused]] const void *const kChecked[] = {
    reinterpret_cast<const void *>(&__read_chk),
    reinterpret_cast<const void *>(&__read_alias)};

long Fortified(int fd, char *buf, size_t n, const char *p) {
  long r = read(fd, buf, n);     // HIT
  r += ::pread(fd, buf, n, 0);   // HIT
  r += readlink(p, buf, n);      // HIT
  r += open(p, O_RDONLY, 0600);  // HIT
  r += openat(fd, p, O_RDONLY);  // HIT
  r += ::syscall(SYS_getpid);    // HIT
  r += recvmsg(fd, nullptr, 0);  // HIT
  r += poll(nullptr, 0, 0);      // HIT
  return r;
}
