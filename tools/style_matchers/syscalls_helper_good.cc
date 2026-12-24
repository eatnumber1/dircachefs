// Known-good input of syscalls_helper.query: wrappers in lower case in
// dcfs::syscalls, and a CamelCase helper in another namespace.
namespace dcfs {

namespace syscalls {

int open(const char *path, int flags);
int fcntl(int fd, int command);

}  // namespace syscalls

int RunCommand(const char *command);

}  // namespace dcfs
