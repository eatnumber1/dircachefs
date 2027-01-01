// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_INLINE_IO_H_
#define DCFS_INLINE_IO_H_

#include <optional>
#include <utility>

#include "absl/base/thread_annotations.h"
#include "absl/status/statusor.h"
#include "bedrock/ret_check.h"
#include "dcfs/disk_wait.h"
#include "ringwork/co.h"
#include "ringwork/inbox.h"
#include "ringwork/io.h"

namespace dcfs {

// Carries each operation out at once, on this thread: dcfs serves one request
// at a time, and none of them waits.
class InlineIo final : public co::Io {
 public:
  std::optional<int> Submit(co::Operation &operation) override;
  // Submit has answered it already.
  void Cancel(co::Operation &operation) override;
  // Nothing answers to it, so it needs no wake: no operation is ever in flight.
  co::Inbox &inbox() override;

 private:
  std::optional<co::Inbox> inbox_;
};

// What `request` answers, whose Io is `io`, so that nothing makes it wait. One
// that awaits often is put off (co::Turns), and has its next turn right away.
// One that waits needs more first: the descriptor of a removed or held object
// has to stay open and in its place meanwhile, and nothing may set or close one
// of Context::mounts, which is not thread-safe and which the calls read.
template <typename T>
absl::StatusOr<T> AnswerAtOnce(InlineIo &io,
                               co::Request<absl::StatusOr<T>> &request)
    ABSL_EXCLUSIVE_LOCKS_REQUIRED(kMayWaitForDisk) {
  request.Start();
  while (!request.result().has_value()) {
    RET_CHECK(io.turns().any_put_off());
    io.turns().RunPutOff();
  }
  // NOLINTNEXTLINE(bugprone-unchecked-optional-access): the loop ends then
  return *std::move(request.result());
}

}  // namespace dcfs

#endif  // DCFS_INLINE_IO_H_
