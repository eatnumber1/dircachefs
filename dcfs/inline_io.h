// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_INLINE_IO_H_
#define DCFS_INLINE_IO_H_

#include <optional>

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

}  // namespace dcfs

#endif  // DCFS_INLINE_IO_H_
