// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The last time-travel messages of a run (row F1540), kept so that a host
// that is killed while the guest hangs can say where both stopped. It is a
// hang guard's report only and decides no verdict.
#ifndef TEST_QEMU_TIME_TRAVEL_TRACE_H_
#define TEST_QEMU_TIME_TRAVEL_TRACE_H_

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "test/qemu/time_travel_message.h"

namespace dcfs {

// How many of the last messages the trace keeps; older ones are dropped.
inline constexpr std::size_t kTimeTravelTraceMessages = 32;

enum class TimeTravelDirection { kGuestToHost, kHostToGuest };

// The name of `op` as the header spells it, without its prefix ("REQUEST");
// "OP(n)" for a number that is no op.
std::string TimeTravelOpName(TimeTravelOp op);

class TimeTravelTrace {
 public:
  // Notes `message`, which went in `direction` while the controller's
  // virtual time was `now` ns. The oldest is dropped once there are
  // kTimeTravelTraceMessages.
  void Record(TimeTravelDirection direction, const TimeTravelMessage &message,
              std::uint64_t now);

  // One line per message, oldest first:
  // "guest->host REQUEST time=100 seq=2 now=0".
  std::vector<std::string> Lines() const;

 private:
  struct Entry {
    TimeTravelDirection direction;
    TimeTravelMessage message;
    std::uint64_t now;
  };

  std::array<Entry, kTimeTravelTraceMessages> ring_ = {};
  // Where the next message goes, and how many are kept.
  std::size_t next_ = 0;
  std::size_t count_ = 0;
};

}  // namespace dcfs

#endif  // TEST_QEMU_TIME_TRAVEL_TRACE_H_
