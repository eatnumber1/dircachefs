// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The messages of User-Mode Linux's external time-travel protocol
// (include/uapi/linux/um_timetravel.h, Linux v6.18.0), shared by the
// controller (time_travel_controller.h) and its trace (time_travel_trace.h).
#ifndef TEST_QEMU_TIME_TRAVEL_MESSAGE_H_
#define TEST_QEMU_TIME_TRAVEL_MESSAGE_H_

#include <cstdint>

namespace dcfs {

// enum um_timetravel_ops, with the values of the header.
enum class TimeTravelOp : std::uint32_t {
  kAck = 0,
  kStart = 1,
  kRequest = 2,
  kWait = 3,
  kGet = 4,
  kUpdate = 5,
  kRun = 6,
  kFreeUntil = 7,
  kGetTod = 8,
  kBroadcast = 9,
};

// struct um_timetravel_msg: 16 bytes on the wire (op, seq, time in ns).
struct TimeTravelMessage {
  TimeTravelOp op;
  std::uint32_t seq;
  std::uint64_t time;

  bool operator==(const TimeTravelMessage &) const = default;
};

}  // namespace dcfs

#endif  // TEST_QEMU_TIME_TRAVEL_MESSAGE_H_
