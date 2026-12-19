// Known-bad input of flags_outside_main.query: this file defines no main,
// so it is a library, and a library names no flag: a flag defined here, one
// declared here (ABSL_DECLARE_FLAG, which is how a library would reach a
// flag of another file), and a read or a write of either. A file that
// defines a flag for its own binary and keeps its main in another file is
// this case too.
#include "absl/flags/declare.h"
#include "absl/flags/flag.h"

ABSL_FLAG(int, bad_defined, 0, "defined in a library");  // HIT

ABSL_DECLARE_FLAG(int, bad_declared);  // HIT

int ReadsADefinedFlag() {
  return absl::GetFlag(FLAGS_bad_defined);  // HIT
}

int ReadsADeclaredFlag() {
  return absl::GetFlag(FLAGS_bad_declared);  // HIT
}

void WritesAFlag() {
  absl::SetFlag(&FLAGS_bad_defined, 1);  // HIT
}

// A retired flag is still a flag name, kept so old command lines parse.
ABSL_RETIRED_FLAG(bool, bad_retired, false, "retired");  // HIT

// The next three read through a reference parameter, so that only the call
// of absl::GetFlag is reported (no variable of ours is the flag).
int ReadsInALambda(const absl::Flag<int> &flag) {
  auto read = [&flag] {
    return absl::GetFlag(flag);  // HIT
  };
  return read();
}

template <typename T>
T ReadsInATemplate(const absl::Flag<T> &flag) {
  return absl::GetFlag(flag);  // HIT
}

namespace {
using absl::GetFlag;
[[maybe_unused]] int ReadsThroughAUsing(const absl::Flag<int> &flag) {
  return GetFlag(flag);  // HIT
}
}  // namespace
