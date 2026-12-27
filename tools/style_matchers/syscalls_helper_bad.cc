// Known-bad input of syscalls_helper.query: a CamelCase function in
// dcfs::syscalls, which holds only the thin wrappers named for their manpages
// in lower case.
namespace dcfs::syscalls {

int open(const char *path, int flags);

int RunCommand(const char *command);  // HIT

inline int Helper(int value) {  // HIT
  return value;
}

}  // namespace dcfs::syscalls

namespace bedrock::syscalls {

int RunProgram(const char *program);  // HIT

}  // namespace bedrock::syscalls
