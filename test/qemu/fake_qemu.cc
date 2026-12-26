// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// A stand-in for qemu-system for tests of scripts/run-qemu.sh's verdict
// (run_qemu_nul_test): given --version it names itself; otherwise it writes
// the file FAKE_QEMU_SERIAL names to its standard output, byte for byte, as
// the guest's serial console would, and ends as a guest that powered off.
// With no FAKE_QEMU_SERIAL it does nothing and succeeds: the same binary
// stands for the mkfs tools, which run-qemu.sh wants as built paths. A guest
// whose command line has the word FAKE_QEMU_STAYS_AT names (dcfs_boot=1, the
// boot a power cut kills) goes on running after its last line, until killed.
// FAKE_QEMU_ENV names a file it appends its PATH and SHELL to.
#include <fcntl.h>

#include <algorithm>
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
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/span_of.h"
#include "bedrock/testonly/files.h"
#include "test/qemu/environment.h"
#include "test/qemu/environment_of_this_process.h"

namespace {

constexpr std::string_view kBootKey = "dcfs_boot=";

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

// Appends the PATH and SHELL this program was run with, as NAME=value lines,
// to the file at `path`: what the shell that ran run-qemu.sh handed down.
bool AppendShellEnvironment(const std::string &path,
                            const dcfs::Environment &environment) {
  std::vector<std::string> lines;
  for (std::string_view name : {"PATH", "SHELL"}) {
    lines.push_back(absl::StrCat(
        name, "=", environment.Get(std::string(name)).value_or("(unset)")));
  }
  return AppendArguments(
      path, std::vector<std::string_view>(lines.begin(), lines.end()));
}

// Writes the file at `path` to the standard output, byte for byte.
bool CopyToStdout(const std::string &path) {
  absl::StatusOr<std::string> serial = dcfs::ReadFileToString(path);
  if (!serial.ok()) {
    absl::FPrintF(stderr, "fake_qemu: %v\n", serial.status());
    return false;
  }
  return absl::PrintF("%s", *serial) >= 0 && std::fflush(stdout) == 0;
}

// Writes the file at `tar` over the start of the image of the coverage disk
// the command line names (dcfs_cov=/dev/vd<letter>, with the ubd<n>= word of
// that letter, as uml_runner gives it): what a guest's dump_profraw leaves.
// True too for a tool, which has no such word.
bool WriteCoverageTar(const std::string &tar,
                      std::span<const std::string_view> args) {
  constexpr std::string_view kCov = "dcfs_cov=/dev/vd";
  auto cov = std::ranges::find_if(args, [&](std::string_view arg) {
    return arg.starts_with(kCov) && arg.size() == kCov.size() + 1;
  });
  if (cov == args.end()) return true;  // a tool, not the guest
  std::string word = absl::StrCat("ubd", cov->back() - 'a', "=");
  auto image = std::ranges::find_if(
      args, [&](std::string_view arg) { return arg.starts_with(word); });
  // A time-travel=ext guest has no ubd word: its disk is the host program's
  // image vd<letter>.img in the directory the kernel runs in.
  std::string path =
      image == args.end()
          ? absl::StrCat("vd", std::string(1, cov->back()), ".img")
          : std::string(image->substr(word.size()));
  absl::StatusOr<std::string> bytes = dcfs::ReadFileToString(tar);
  absl::StatusOr<dcfs::FileDescriptor> disk =
      dcfs::BackingOpenat(dcfs::DirFd::kCwd, path, O_WRONLY);
  return bytes.ok() && disk.ok() &&
         dcfs::BackingPwrite(*disk, bytes->data(), bytes->size(), 0).ok();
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
  std::span<char *> argv_span = dcfs::SpanOf(argv, static_cast<size_t>(argc));
  std::span<char *> rest = argv_span.subspan(1);
  std::vector<std::string_view> args(rest.begin(), rest.end());
  if (!args.empty() && args[0] == "--version") {
    absl::PrintF("fake qemu 0\n");
    return 0;
  }
  absl::StatusOr<dcfs::Environment> environment =
      dcfs::EnvironmentOfThisProcess();
  if (!environment.ok()) return 1;
  std::optional<std::string> path = environment->Get("FAKE_QEMU_SERIAL");
  if (!path.has_value()) return 0;
  // For a test of the command line (run_qemu_disks_test): the arguments, a
  // guest's and a mkfs tool's alike, one to a line.
  if (std::optional<std::string> list = environment->Get("FAKE_QEMU_ARGS")) {
    if (!AppendArguments(*list, args)) return 1;
  }
  // For a test of the shell that runs run-qemu.sh (run_qemu_boot_test).
  if (std::optional<std::string> list = environment->Get("FAKE_QEMU_ENV")) {
    if (!AppendShellEnvironment(*list, *environment)) return 1;
  }
  // For a test of a guest's coverage disk (uml_runner_coverage_test).
  if (std::optional<std::string> tar = environment->Get("FAKE_QEMU_COV_TAR")) {
    if (!WriteCoverageTar(*tar, args)) return 1;
  }
  if (!CopyToStdout(BootLog(*path, args))) return 1;
  StayIfNamed(environment->Get("FAKE_QEMU_STAYS_AT"), args);
  return 0;
}
