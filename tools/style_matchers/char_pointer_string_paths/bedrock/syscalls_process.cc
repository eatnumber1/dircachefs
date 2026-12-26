// Fixture of char_pointer_string.query for an exit file:
// bedrock/syscalls_process.cc faces the C API, so the matcher reports nothing
// in it, a char * template argument (the argv of execve) included. No line here
// is marked HIT.
#include <array>
#include <vector>

const char *Name();
void Exec(char **argv, const char *path);

std::vector<char *> argv_storage;

struct Exit {
  std::array<const char *, 2> names;
  const char *label;
};
