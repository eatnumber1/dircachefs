// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// A stand-in for taskset(1) for tests of scripts/run-qemu.sh's pinning
// (run_qemu_cost_test): given `-c LIST COMMAND...` it writes "-c LIST" to the
// file the environment's TASKSET_ARGS names and runs COMMAND, so that the test
// holds run-qemu.sh to what it ASKS for, whatever cores the host's scheduler
// would let it have (an executor's cpuset may be 4-6 and refuse 0,2).
#include <unistd.h>

#include <cstdio>
#include <fstream>
#include <string>
#include <string_view>

#include "absl/status/statusor.h"
#include "test/qemu/environment.h"
#include "test/qemu/environment_of_this_process.h"

namespace {

constexpr int kCommandIndex = 3;  // argv: name, -c, LIST, COMMAND...
constexpr int kUsageExit = 64;
constexpr int kNotRunExit = 127;

}  // namespace

int main(int argc, char **argv) {
  absl::StatusOr<dcfs::testonly::Environment> environment =
      dcfs::testonly::EnvironmentOfThisProcess();
  std::string record =
      environment.ok() ? environment->Get("TASKSET_ARGS").value_or("") : "";
  if (argc <= kCommandIndex || std::string_view(argv[1]) != "-c" ||
      record.empty()) {
    (void)std::fputs(
        "usage: TASKSET_ARGS=FILE fake_taskset -c LIST COMMAND...\n", stderr);
    return kUsageExit;
  }
  std::ofstream(record) << argv[1] << ' ' << argv[2] << '\n';
  execvp(argv[kCommandIndex], argv + kCommandIndex);
  std::perror(argv[kCommandIndex]);
  return kNotRunExit;
}
