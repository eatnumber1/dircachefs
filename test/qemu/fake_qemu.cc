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
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/str_format.h"
#include "test/qemu/environment.h"
#include "test/qemu/environment_of_this_process.h"

namespace {

constexpr std::string_view kBootKey = "dcfs_boot=";
constexpr std::size_t kChunkBytes = 4096;

// Appends the arguments, one to a line, to the file at `path`.
bool AppendArguments(const std::string &path,
                     std::span<const std::string_view> args) {
  FILE *list = std::fopen(path.c_str(), "a");
  if (list == nullptr) return false;
  for (std::string_view arg : args) absl::FPrintF(list, "%s\n", arg);
  return std::fclose(list) == 0;
}

// The log of this boot: `path`.<k> if it exists, k being the dcfs_boot=<k> of
// the command line, else `path` itself.
std::string BootLog(const std::string &path,
                    std::span<const std::string_view> args) {
  std::string boot_path = path;
  for (std::string_view arg : args) {
    std::size_t at = arg.find(kBootKey);
    if (at == std::string_view::npos || at + kBootKey.size() >= arg.size()) {
      continue;
    }
    std::string candidate =
        path + "." + std::string(1, arg[at + kBootKey.size()]);
    if (FILE *probe = std::fopen(candidate.c_str(), "rb")) {
      static_cast<void>(std::fclose(probe));
      boot_path = candidate;
    }
  }
  return boot_path;
}

// Writes the file at `path` to the standard output, byte for byte.
bool CopyToStdout(const std::string &path) {
  FILE *serial = std::fopen(path.c_str(), "rb");
  if (serial == nullptr) return false;
  char buffer[kChunkBytes];
  bool ok = true;
  while (std::size_t got = std::fread(buffer, 1, sizeof buffer, serial)) {
    ok = ok && std::fwrite(buffer, 1, got, stdout) == got;
  }
  static_cast<void>(std::fclose(serial));
  return ok && std::fflush(stdout) == 0;
}

// Goes on running until the harness kills it, if an argument has the word.
void StayIfNamed(const std::optional<std::string> &stays_at,
                 std::span<const std::string_view> args) {
  if (!stays_at.has_value()) return;
  for (std::string_view arg : args) {
    if (absl::StrContains(arg, *stays_at)) {
      std::promise<void>().get_future().wait();
    }
  }
}

}  // namespace

int main(int argc, char **argv) {
  std::vector<std::string_view> args(argv + 1, argv + argc);
  if (!args.empty() && args[0] == "--version") {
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
  if (std::optional<std::string> list = environment->Get("FAKE_QEMU_ARGS")) {
    if (!AppendArguments(*list, args)) return 1;
  }
  if (!CopyToStdout(BootLog(*path, args))) return 1;
  StayIfNamed(environment->Get("FAKE_QEMU_STAYS_AT"), args);
  return 0;
}
