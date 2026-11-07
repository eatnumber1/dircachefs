// SPDX-License-Identifier: MIT
// What an ftrace event filter admits, for the filters the flight recorder
// installs (test/qemu/guest/flight_recorder.h, FlightSchedSwitchFilter):
// `field == value` and `field != value` (a number, or a "string" compared
// whole), joined by `&&` and `||`, with parentheses; `&&` binds tighter. The
// kernel's grammar is larger (trace_events_filter.c, Linux v6.18.59); a filter
// outside this one is an error, not a guess.
#ifndef TEST_QEMU_FLIGHT_FILTER_EVAL_H_
#define TEST_QEMU_FLIGHT_FILTER_EVAL_H_

#include <cstdint>
#include <string>
#include <string_view>

#include "absl/status/statusor.h"

namespace dcfs::testonly {

// The fields of a sched_switch event the recorder's filters name.
struct SwitchFields {
  int64_t prev_pid = 0;
  int64_t next_pid = 0;
  std::string prev_comm;
  std::string next_comm;
};

// Whether `filter` admits `event`.
absl::StatusOr<bool> FilterAdmits(std::string_view filter,
                                  const SwitchFields &event);

}  // namespace dcfs::testonly

#endif  // TEST_QEMU_FLIGHT_FILTER_EVAL_H_
