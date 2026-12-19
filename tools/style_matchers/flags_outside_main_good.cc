// Known-good input of flags_outside_main.query: the file that holds the
// binary's main defines its flags and reads them, and nothing else does.
// A test binary's main comes from gtest_main, so its own file holds none
// and may name no flag.
#include "absl/flags/declare.h"
#include "absl/flags/flag.h"

ABSL_FLAG(int, good_defined, 0, "defined in the file of main");

// Declared, then defined: the flag is the program's own, and the binary links.
ABSL_DECLARE_FLAG(int, good_declared);
ABSL_FLAG(int, good_declared, 0, "declared before it is defined");

namespace {

int ReadFlags() {
  absl::SetFlag(&FLAGS_good_defined, 1);
  return absl::GetFlag(FLAGS_good_defined) + absl::GetFlag(FLAGS_good_declared);
}

}  // namespace

int main() { return ReadFlags(); }
