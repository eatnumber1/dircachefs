// Known-bad input of flags_outside_main.query: the translation unit defines
// main only in an included header, so its main file is not a program's main
// file, and a flag in it is a flag of a library. It is the source of a
// binary of its own (matcher_fixture_header_main): no other fixture may
// define main beside it.
#include "absl/flags/flag.h"
#include "tools/style_matchers/testonly/flags_outside_main_entry.h"

ABSL_FLAG(int, entry_flag, 0, "defined beside a main of a header");  // HIT

int ReadsTheEntryFlag() {
  return absl::GetFlag(FLAGS_entry_flag);  // HIT
}
