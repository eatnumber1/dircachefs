// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_INTERRUPTION_POINT_H_
#define DCFS_INTERRUPTION_POINT_H_

// An interruption point (docs/design.md, "Cancellation", lists where they
// are; formal/dcfs.tla's Interrupt): OK, or, if the request being served
// was interrupted (Request::interrupts), ProtocolEvents::Interrupted and
// EINTR naming the point. No request replies that: as on a local disk, what an
// interrupt ends is work that the request can do without. So there is one only
// in a population, and in a listing that has an entry to reply.

#include <cstddef>
#include <string_view>

#include "absl/status/status.h"
#include "dcfs/context.h"

namespace dcfs {

// Where a request may stop for an interrupt, named for the log and the
// EINTR status: a string literal, never empty (both checked when it is
// compiled).
class InterruptionPoint {
 public:
  template <size_t kSize>
  explicit consteval InterruptionPoint(const char (&where)[kSize])
      : where_(where, kSize - 1) {
    static_assert(kSize > 1, "an interruption point needs a name");
  }

  template <typename Sink>
  friend void AbslStringify(Sink &sink, const InterruptionPoint &point) {
    sink.Append(point.where_);
  }

 private:
  std::string_view where_;
};

absl::Status CheckInterrupted(Context &ctx, const Request &request,
                              InterruptionPoint point);

}  // namespace dcfs

#endif  // DCFS_INTERRUPTION_POINT_H_
