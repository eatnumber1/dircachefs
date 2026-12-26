// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// A stand-in for taskset(1) for tests of scripts/run-qemu.sh's pinning
// (run_qemu_cost_test): given `-c LIST COMMAND...` it writes "-c LIST" to the
// file the environment's TASKSET_ARGS names and runs COMMAND, so that the test
// holds run-qemu.sh to what it ASKS for, whatever cores the host's scheduler
// would let it have (an executor's cpuset may be 4-6 and refuse 0,2).
#include <unistd.h>

#include <cstddef>
#include <cstdio>
#include <fstream>
#include <span>
#include <string>
#include <string_view>

#include "absl/status/statusor.h"
#include "absl/strings/str_format.h"
#include "bedrock/span_of.h"
#include "test/qemu/environment.h"
#include "test/qemu/environment_of_this_process.h"

namespace {

constexpr size_t kCommandIndex = 3;  // argv: name, -c, LIST, COMMAND...
constexpr int kUsageExit = 64;
constexpr int kNotRunExit = 127;

}  // namespace

int main(int argc, char **argv) {
  absl::StatusOr<dcfs::Environment> environment =
      dcfs::EnvironmentOfThisProcess();
  std::string record =
      environment.ok() ? environment->Get("TASKSET_ARGS").value_or("") : "";
  std::span<char *> args = dcfs::SpanOf(argv, static_cast<size_t>(argc));
  if (args.size() <= kCommandIndex || std::string_view(args[1]) != "-c" ||
      record.empty()) {
    absl::FPrintF(stderr,
                  "usage: TASKSET_ARGS=FILE fake_taskset -c LIST COMMAND...\n");
    return kUsageExit;
  }
  std::ofstream(record) << args[1] << ' ' << args[2] << '\n';
  execvp(args[kCommandIndex], &args[kCommandIndex]);
  absl::FPrintF(stderr, "fake_taskset: cannot run %s\n", args[kCommandIndex]);
  return kNotRunExit;
}
