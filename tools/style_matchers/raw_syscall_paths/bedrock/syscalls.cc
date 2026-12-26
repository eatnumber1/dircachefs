// Fixture of raw_syscall.query for a look-alike of the wrapper file: the
// wrappers are the files bedrock/syscalls.cc and its kin at the root of the
// checkout, and this one lies under another directory, so it is judged and its
// calls are reported. The HIT marks are the whole report
// (style_checks.fixture_problems).
#include <unistd.h>

namespace dcfs {

int Close(int fd) { return ::close(fd); }  // HIT

int Sync(int fd) { return fsync(fd); }  // HIT

}  // namespace dcfs
