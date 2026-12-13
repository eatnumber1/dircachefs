// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// A date(1) that fails: it records that it was run (it creates the file
// FAKE_DATE_MARKER names) and exits 1. A test puts it first on PATH to show
// that scripts/run-qemu.sh asks the clock of no host command.
#include <cstdio>
#include <cstdlib>

int main() {
  const char *marker = std::getenv("FAKE_DATE_MARKER");
  if (marker != nullptr) {
    if (FILE *out = std::fopen(marker, "w")) std::fclose(out);
  }
  return 1;
}
