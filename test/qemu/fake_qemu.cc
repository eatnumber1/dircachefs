// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// A stand-in for qemu-system for tests of scripts/run-qemu.sh's verdict
// (run_qemu_nul_test): given --version it names itself; otherwise it writes
// the file FAKE_QEMU_SERIAL names to its standard output, byte for byte, as
// the guest's serial console would, and ends as a guest that powered off.
// With no FAKE_QEMU_SERIAL it does nothing and succeeds: the same binary
// stands for the mkfs tools, which run-qemu.sh wants as built paths. A guest
// whose command line has the word FAKE_QEMU_STAYS_AT names (dcfs_boot=1, the
// boot a power cut kills) goes on running after its last line, until killed.
#include <cstddef>
#include <cstdio>
#include <future>
#include <optional>
#include <string>
#include <string_view>

#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "test/qemu/environment.h"
#include "test/qemu/environment_of_this_process.h"

namespace {

constexpr std::string_view kBootKey = "dcfs_boot=";
constexpr std::size_t kChunkBytes = 4096;

// Appends the command line's arguments, one to a line, to the file at `path`.
bool AppendArguments(const std::string &path, int argc, char **argv) {
  FILE *list = std::fopen(path.c_str(), "a");
  if (list == nullptr) return false;
  for (int i = 1; i < argc; ++i) std::fprintf(list, "%s\n", argv[i]);
  return std::fclose(list) == 0;
}

// The log of this boot: FAKE_QEMU_SERIAL.<k> if it exists, k being the
// dcfs_boot=<k> of the command line, else `path` itself.
std::string BootLog(const std::string &path, int argc, char **argv) {
  std::string boot_path = path;
  for (int i = 1; i < argc; ++i) {
    std::string_view arg = argv[i];
    std::size_t at = arg.find(kBootKey);
    if (at == std::string_view::npos || at + kBootKey.size() >= arg.size()) {
      continue;
    }
    std::string candidate =
        path + "." + std::string(1, arg[at + kBootKey.size()]);
    if (FILE *probe = std::fopen(candidate.c_str(), "rb")) {
      std::fclose(probe);
      boot_path = candidate;
    }
  }
  return boot_path;
}

}  // namespace

int main(int argc, char **argv) {
  if (argc > 1 && std::string_view(argv[1]) == "--version") {
    std::puts("fake qemu 0");
    return 0;
  }
  absl::StatusOr<dcfs::testonly::Environment> environment =
      dcfs::testonly::EnvironmentOfThisProcess();
  if (!environment.ok()) return 1;
  std::optional<std::string> path = environment->Get("FAKE_QEMU_SERIAL");
  if (!path.has_value()) return 0;
  // For a test of the command line (run_qemu_disks_test): the arguments, a
  // guest's and a mkfs tool's alike, one to a line.
  if (std::optional<std::string> args = environment->Get("FAKE_QEMU_ARGS")) {
    if (!AppendArguments(*args, argc, argv)) return 1;
  }
  FILE *serial = std::fopen(BootLog(*path, argc, argv).c_str(), "rb");
  if (serial == nullptr) return 1;
  char buffer[kChunkBytes];
  while (std::size_t got = std::fread(buffer, 1, sizeof buffer, serial)) {
    if (std::fwrite(buffer, 1, got, stdout) != got) return 1;
  }
  std::fclose(serial);
  if (std::fflush(stdout) != 0) return 1;
  std::optional<std::string> stays_at = environment->Get("FAKE_QEMU_STAYS_AT");
  for (int i = 1; stays_at.has_value() && i < argc; ++i) {
    if (absl::StrContains(std::string_view(argv[i]), *stays_at)) {
      std::promise<void>().get_future().wait();  // until the harness kills it
    }
  }
  return 0;
}
