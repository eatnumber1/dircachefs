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
  // it ended before that. strace gets `options`, and `stop_signal` when this
  // is destroyed: at a SIGTERM it lets `pid` go on and writes its log out.
  static absl::StatusOr<AttachedStrace> Start(pid_t pid,
                                              std::vector<std::string> options,
                                              int stop_signal);

 private:
  AttachedStrace() = default;
  FileDescriptor said_;  // strace's stderr, open for as long as it runs.
  std::unique_ptr<Background> absl_nullable strace_;
};

}  // namespace dcfs

#endif  // TEST_QEMU_GUEST_ATTACHED_STRACE_H_
