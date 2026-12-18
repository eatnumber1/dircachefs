// Fixture of raw_syscall.query for the wrapper file it exempts: a file named
// dcfs/syscalls.cc is where the raw calls are, so the matcher reports nothing
// in it. No line here is marked HIT.
#include <unistd.h>

namespace dcfs {

int Close(int fd) { return ::close(fd); }

int Sync(int fd) { return fsync(fd); }

}  // namespace dcfs
