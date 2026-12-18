// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// A stand-in for uml_time_travel_host in the tests of uml_runner: it writes
// the arguments it was started with, one to a line, to the file that
// FAKE_UML_HOST_ARGS names, says READY as the real host does, and ends when
// the runner closes its end of the socket (the runner's standard input and
// output). It serves nothing, so a guest that connects finds no one.
#include <cstdio>
#include <string>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_join.h"
#include "dcfs/fd.h"
#include "dcfs/subprocess.h"
#include "dcfs/testonly/files.h"
#include "dcfs/testonly/syscalls_extra.h"
#include "test/qemu/environment.h"
#include "test/qemu/environment_of_this_process.h"

namespace {

// Standard input, where the runner leaves its socket, and SHUT_WR (the same
// numbers as uml_time_travel_host_main.cc).
constexpr int kRunnerDescriptor = 0;
constexpr int kShutWrite = 1;

}  // namespace

int main(int argc, char **argv) {
  absl::StatusOr<dcfs::Environment> environment =
      dcfs::EnvironmentOfThisProcess();
  absl::StatusOr<dcfs::FileDescriptor> runner =
      dcfs::AdoptInheritedDescriptor(kRunnerDescriptor);
  if (!environment.ok() || !runner.ok()) return 1;
  std::vector<std::string> arguments(argv + 1, argv + argc);
  std::string text = absl::StrCat(absl::StrJoin(arguments, "\n"), "\n");
  std::string path = environment->Get("FAKE_UML_HOST_ARGS").value_or("");
  if (path.empty() || !dcfs::WriteStringToFile(path, text).ok()) return 1;
  absl::FPrintF(stdout, "READY\n");
  if (std::fflush(stdout) != 0 || !dcfs::Shutdown(*runner, kShutWrite).ok()) {
    return 1;
  }
  return dcfs::ReadAll(*runner).ok() ? 0 : 1;
}
