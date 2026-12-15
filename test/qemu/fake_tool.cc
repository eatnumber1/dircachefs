// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// A host command that fails: linked under the command's name, it records that
// it was run (it creates the file of that name in the directory
// FAKE_TOOL_MARKERS names) and exits 1. A test puts a directory of them first
// on PATH to show that scripts/run-qemu.sh takes its commands from the
// declared busybox, not from the machine's PATH.
#include <cstdio>
#include <string>

#include "absl/status/statusor.h"
#include "test/qemu/environment.h"
#include "test/qemu/environment_of_this_process.h"

int main(int, char **argv) {
  absl::StatusOr<dcfs::testonly::Environment> environment =
      dcfs::testonly::EnvironmentOfThisProcess();
  std::string dir = environment.ok()
                        ? environment->Get("FAKE_TOOL_MARKERS").value_or("")
                        : "";
  if (!dir.empty()) {
    std::string name = argv[0];
    std::string marker = dir + "/" + name.substr(name.rfind('/') + 1);
    if (FILE *out = std::fopen(marker.c_str(), "w")) {
      (void)std::fclose(out);
    }
  }
  return 1;
}
