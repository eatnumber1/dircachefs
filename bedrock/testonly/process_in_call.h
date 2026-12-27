// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef BEDROCK_TESTONLY_PROCESS_IN_CALL_H_
#define BEDROCK_TESTONLY_PROCESS_IN_CALL_H_

#include <sys/types.h>

#include <utility>

#include "absl/status/statusor.h"
#include "bedrock/proc_status.h"

namespace bedrock {

// A child held by ptrace(2) at the start of a system call, which it never
// makes: its /proc/<pid>/syscall shows the call, as that of a FUSE caller whose
// request waits does, with no FUSE mount. Killed when this is destroyed.
class ProcessInCall final {
 public:
  // `call`, whose arguments may point nowhere.
  static absl::StatusOr<ProcessInCall> Start(const ProcSyscall &call);
  ~ProcessInCall();
  ProcessInCall(ProcessInCall &&other) noexcept
      : pid_(std::exchange(other.pid_, 0)) {}
  ProcessInCall &operator=(ProcessInCall &&) = delete;
  ProcessInCall(const ProcessInCall &) = delete;
  ProcessInCall &operator=(const ProcessInCall &) = delete;

  pid_t pid() const { return pid_; }

 private:
  explicit ProcessInCall(pid_t pid) : pid_(pid) {}

  pid_t pid_;  // 0 once moved from
};

}  // namespace bedrock

// Code in namespace dcfs writes these names unqualified.
namespace dcfs {
// NOLINTNEXTLINE(google-build-using-namespace): they moved out of dcfs.
using namespace bedrock;
}  // namespace dcfs

#endif  // BEDROCK_TESTONLY_PROCESS_IN_CALL_H_
