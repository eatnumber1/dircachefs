// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/time_travel_trace.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "absl/strings/str_cat.h"
#include "test/qemu/time_travel_message.h"

namespace dcfs {

std::string TimeTravelOpName(TimeTravelOp op) {
  switch (op) {
    case TimeTravelOp::kAck:
      return "ACK";
    case TimeTravelOp::kStart:
      return "START";
    case TimeTravelOp::kRequest:
      return "REQUEST";
    case TimeTravelOp::kWait:
      return "WAIT";
    case TimeTravelOp::kGet:
      return "GET";
    case TimeTravelOp::kUpdate:
      return "UPDATE";
    case TimeTravelOp::kRun:
      return "RUN";
    case TimeTravelOp::kFreeUntil:
      return "FREE_UNTIL";
    case TimeTravelOp::kGetTod:
      return "GET_TOD";
    case TimeTravelOp::kBroadcast:
      return "BROADCAST";
  }
  return absl::StrCat("OP(", static_cast<std::uint32_t>(op), ")");
}

void TimeTravelTrace::Record(TimeTravelDirection direction,
                             const TimeTravelMessage &message,
                             std::uint64_t now) {
  ring_[next_] = {.direction = direction, .message = message, .now = now};
  next_ = (next_ + 1) % ring_.size();
  if (count_ < ring_.size()) ++count_;
}

std::vector<std::string> TimeTravelTrace::Lines() const {
  std::vector<std::string> lines;
  lines.reserve(count_);
  // The oldest is where the next goes once the ring is full, else slot 0.
  std::size_t oldest = count_ < ring_.size() ? 0 : next_;
  for (std::size_t i = 0; i < count_; ++i) {
    const Entry &entry = ring_[(oldest + i) % ring_.size()];
    lines.push_back(absl::StrCat(
        entry.direction == TimeTravelDirection::kGuestToHost ? "guest->host"
                                                             : "host->guest",
        " ", TimeTravelOpName(entry.message.op), " time=", entry.message.time,
        " seq=", entry.message.seq, " now=", entry.now));
  }
  return lines;
}

}  // namespace dcfs
