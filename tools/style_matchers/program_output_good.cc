// Known-good input of program_output.query: absl's formatted output, and a
// shift that is not on a stream.
#include <cstdio>
#include <fstream>
#include <ostream>

#include "absl/strings/str_format.h"

namespace dcfs {

void Absl(const char *name) {
  absl::PrintF("%s\n", name);
  absl::FPrintF(stderr, "%s\n", name);
  char buffer[16];
  absl::SNPrintF(buffer, sizeof buffer, "%s", name);
}

using Stream = std::ostream;

// Not program output: a stream a caller passes in, and a file written.
void ToACaller(Stream &out, int value) { out << value; }

void ToAFile(const char *path, int value) {
  std::ofstream(path) << value << "\n";
}

int Shift(int value) { return value << 2; }

}  // namespace dcfs
