// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// A host command that fails: linked under the command's name, it records that
// it was run (it creates the file of that name in the directory
// FAKE_TOOL_MARKERS names) and exits 1. A test puts a directory of them first
// on PATH to show that scripts/run-qemu.sh takes its commands from the
// declared busybox, not from the machine's PATH.
#include <cstdio>
#include <cstdlib>
#include <string>

int main(int, char **argv) {
  const char *dir = std::getenv("FAKE_TOOL_MARKERS");
  if (dir != nullptr) {
    const std::string name = argv[0];
    const std::string marker =
        std::string(dir) + "/" + name.substr(name.rfind('/') + 1);
    if (FILE *out = std::fopen(marker.c_str(), "w")) std::fclose(out);
  }
  return 1;
}
