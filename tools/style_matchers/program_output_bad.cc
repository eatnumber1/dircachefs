// Known-bad input of program_output.query: the C printf family, and the
// standard streams.
#include <cstdio>
#include <iostream>
#include <ostream>

namespace dcfs {

void CFamily(const char *name) {
  std::printf("%s\n", name);  // HIT
  std::fprintf(stderr, "%s\n", name);  // HIT
  char buffer[16];
  std::snprintf(buffer, sizeof buffer, "%s", name);  // HIT
  std::puts(name);  // HIT
}

void Streams(int value) {
  std::cout << value;  // HIT
  std::cerr << value << "\n";  // HIT
}

}  // namespace dcfs
