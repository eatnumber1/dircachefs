// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef BEDROCK_FORK_SPLIT_H_
#define BEDROCK_FORK_SPLIT_H_

// fork(2) without a frame that returns twice (step 26.14f).
//
// A function that forks and then returns in both processes is entered once
// and left twice. Under source-based coverage in continuous mode (the guests'
// mode: the processes share the profile's counters) llvm-cov derives some of
// a function's counts from the others, assuming what flows in flows out, and
// here it does not: a branch after the fork gets a negative count, printed as
// 4294967295 (docs/coverage.md, "Known coverage artifacts"). The daemon's
// fork was the case: dcfs/main.cc and dcfs/startup_channel.cc showed six
// such counts. So the two processes never return through the same code:
// ForkSplit runs `child` in the child and returns its value, and runs
// `parent` in the parent and exits with the status `parent` returns.

#include <sys/types.h>

#include <type_traits>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/syscalls_process.h"

namespace bedrock {

// Not instrumented: it is the one function that does return twice, and it has
// no branch worth counting. `child` and `parent` are ordinary, counted
// functions that each run once per call. `child` returns an absl::StatusOr,
// which ForkSplit returns in the child, or with the fork's error in the parent
// when the fork fails; `parent(pid)` returns the parent's exit status.
template <typename Child, typename Parent>
__attribute__((no_profile_instrument_function)) std::invoke_result_t<Child>
ForkSplit(Child child, Parent parent) {
  absl::StatusOr<pid_t> pid = syscalls::fork();
  if (!pid.ok()) return pid.status();
  if (*pid == 0) return child();
  int status = parent(*pid);
  syscalls::_exit(status);
}

}  // namespace bedrock

// Code in namespace dcfs writes these names unqualified.
namespace dcfs {
// NOLINTNEXTLINE(google-build-using-namespace): they moved out of dcfs.
using namespace bedrock;
}  // namespace dcfs

#endif  // BEDROCK_FORK_SPLIT_H_
