// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// A stand-in for taskset(1) for tests of scripts/run-qemu.sh's pinning
// (run_qemu_cost_test): given `-c LIST COMMAND...` it writes "-c LIST" to the
// file the environment's TASKSET_ARGS names and runs COMMAND, so that the test
// holds run-qemu.sh to what it ASKS for, whatever cores the host's scheduler
// would let it have (an executor's cpuset may be 4-6 and refuse 0,2).
#include <unistd.h>

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <string_view>

int main(int argc, char **argv) {
  const char *record = std::getenv("TASKSET_ARGS");
  if (argc < 4 || std::string_view(argv[1]) != "-c" || record == nullptr) {
    std::fputs("usage: TASKSET_ARGS=FILE fake_taskset -c LIST COMMAND...\n",
               stderr);
    return 64;
  }
  std::ofstream(record) << argv[1] << ' ' << argv[2] << '\n';
  execvp(argv[3], argv + 3);
  std::perror(argv[3]);
  return 127;
}
