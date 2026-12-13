// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// A stand-in for qemu-system for tests of scripts/run-qemu.sh's verdict
// (run_qemu_nul_test): given --version it names itself; otherwise it writes
// the file FAKE_QEMU_SERIAL names to its standard output, byte for byte, as
// the guest's serial console would, and ends as a guest that powered off.
// With no FAKE_QEMU_SERIAL it does nothing and succeeds: the same binary
// stands for the mkfs tools, which run-qemu.sh wants as built paths. A guest
// whose command line has the word FAKE_QEMU_STAYS_AT names (dcfs_boot=1, the
// boot a power cut kills) goes on running after its last line, until killed.
#include <cstdio>
#include <cstdlib>
#include <future>
#include <string>
#include <string_view>

int main(int argc, char **argv) {
  if (argc > 1 && std::string_view(argv[1]) == "--version") {
    std::puts("fake qemu 0");
    return 0;
  }
  const char *path = std::getenv("FAKE_QEMU_SERIAL");
  if (path == nullptr) return 0;
  // For a test of the command line (run_qemu_disks_test): the arguments, a
  // guest's and a mkfs tool's alike, one to a line.
  if (const char *args = std::getenv("FAKE_QEMU_ARGS")) {
    FILE *list = std::fopen(args, "a");
    if (list == nullptr) return 1;
    for (int i = 1; i < argc; ++i) std::fprintf(list, "%s\n", argv[i]);
    std::fclose(list);
  }
  // A boot has a log of its own when FAKE_QEMU_SERIAL.<k> exists, k being the
  // dcfs_boot=<k> of its command line.
  std::string boot_path = path;
  for (int i = 1; i < argc; ++i) {
    const std::string_view arg = argv[i];
    const size_t at = arg.find("dcfs_boot=");
    if (at == std::string_view::npos || at + 10 >= arg.size()) continue;
    const std::string candidate =
        std::string(path) + "." + std::string(1, arg[at + 10]);
    if (FILE *probe = std::fopen(candidate.c_str(), "rb")) {
      std::fclose(probe);
      boot_path = candidate;
    }
  }
  FILE *serial = std::fopen(boot_path.c_str(), "rb");
  if (serial == nullptr) return 1;
  char buffer[4096];
  while (size_t got = std::fread(buffer, 1, sizeof buffer, serial)) {
    std::fwrite(buffer, 1, got, stdout);
  }
  std::fclose(serial);
  std::fflush(stdout);
  const char *stays_at = std::getenv("FAKE_QEMU_STAYS_AT");
  for (int i = 1; stays_at != nullptr && i < argc; ++i) {
    if (std::string_view(argv[i]).find(stays_at) != std::string_view::npos) {
      std::promise<void>().get_future().wait();  // until the harness kills it
    }
  }
  return 0;
}
