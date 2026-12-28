// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef TEST_QEMU_GUEST_ATTACHED_STRACE_H_
#define TEST_QEMU_GUEST_ATTACHED_STRACE_H_

#include <sys/types.h>

#include <memory>
#include <string>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/status/statusor.h"
#include "bedrock/fd.h"
#include "test/qemu/guest/cthon04_test.h"

namespace dcfs {

// A strace of a process that already runs. The test has `strace = True`.
class AttachedStrace {
 public:
  // Returns once each thread of `pid` is traced, or with what strace said when
  // it ended before that. strace gets `options`.
  //
  // It gets a SIGKILL when this is destroyed, and the kernel lets `pid` go on.
  // Its log has every call that has returned, as it writes a line out before
  // the process runs on (strace 6.13, src/strace.c:line_ended). A SIGTERM can
  // be lost: strace looks whether one has come and then waits for the process
  // (next_event), for ever if it comes between the two and `pid` is idle.
  static absl::StatusOr<AttachedStrace> Start(pid_t pid,
                                              std::vector<std::string> options);

 private:
  AttachedStrace() = default;
  FileDescriptor said_;  // strace's stderr, open for as long as it runs.
  std::unique_ptr<Background> absl_nullable strace_;
};

}  // namespace dcfs

#endif  // TEST_QEMU_GUEST_ATTACHED_STRACE_H_
