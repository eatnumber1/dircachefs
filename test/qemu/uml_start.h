// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef TEST_QEMU_UML_START_H_
#define TEST_QEMU_UML_START_H_

#include <cstdint>
#include <string>
#include <string_view>

#include "absl/strings/str_cat.h"

namespace dcfs {

// The virtual instant at which a time-travel=ext guest's /init hands over to
// the guest's init script: CLOCK_MONOTONIC reads this at the first line of
// the script, whatever the boot took (F1638). The boot's own length follows
// the size of the initramfs, which follows the daemon binary; the workload
// then started at a different phase of every timer the kernel armed during
// boot, and its disk requests were split differently. Boot (virtual) takes
// about 0.15 s in all four builds; the figure leaves a wide margin and costs
// no real time, as the guest sleeps to it.
inline constexpr std::int64_t kUmlStartNs = 1'000'000'000;

// How long after kUmlStartNs the guest's sleep may wake it. A sleep to the
// instant arms an hrtimer for it, and a task's timer slack (50 us by default,
// prctl PR_SET_TIMERSLACK) lets the kernel fire it up to that late: the wake
// falls in [kUmlStartNs, kUmlStartNs + kUmlStartSlackNs], and the figure
// measured for a sleep is 50.1 us (time_travel_disk_clock_test). 100 us
// leaves a margin of one more slack and is nothing against the 10 ms tick.
inline constexpr std::int64_t kUmlStartSlackNs = 100'000;

// Where /init leaves the CLOCK_MONOTONIC nanoseconds its sleep to kUmlStartNs
// landed at, in the guest's root: a guest test reads it and holds the landing
// to [kUmlStartNs, kUmlStartNs + kUmlStartSlackNs]. A guest that never slept
// (an unreadable command line, a renamed time-travel word) leaves no file.
inline constexpr std::string_view kUmlStartLandedFile = "/uml_start_ns";

// The word of the kernel's command line that makes a UML guest a
// time-travel=ext guest (uml_verdict.cc puts it first, uml_guest.cc looks
// for it).
inline constexpr std::string_view kUmlTimeTravelExtWord = "time-travel=ext:";

// The refusal for a boot that ran past kUmlStartNs ("" when it did not).
inline std::string UmlStartRefusal(std::int64_t boot_ns) {
  if (boot_ns <= kUmlStartNs) return "";
  return absl::StrCat("the guest's boot took ", boot_ns,
                      " ns of virtual time, ", "past the start instant ",
                      kUmlStartNs,
                      " ns; fix: raise kUmlStartNs in test/qemu/uml_start.h",
                      " above the boot's length (F1638)");
}

// The refusal for a guest whose sleep to kUmlStartNs woke it outside
// [kUmlStartNs, kUmlStartNs + kUmlStartSlackNs] ("" when it did not).
inline std::string UmlStartLandingRefusal(std::int64_t landed_ns) {
  if (landed_ns < kUmlStartNs) {
    return absl::StrCat("the start sleep woke at ", landed_ns,
                        " ns, before the start instant ", kUmlStartNs,
                        " ns; fix: the guest's clock or its sleep is wrong");
  }
  if (landed_ns > kUmlStartNs + kUmlStartSlackNs) {
    return absl::StrCat("the start sleep woke at ", landed_ns,
                        " ns, more than ", kUmlStartSlackNs,
                        " ns after the start instant ", kUmlStartNs,
                        " ns; fix: raise kUmlStartSlackNs in "
                        "test/qemu/uml_start.h only if the kernel's timer "
                        "slack grew");
  }
  return "";
}

// The refusal for a value the guest could not read: an unknown is a refusal,
// never a default (a guest that cannot tell it is a time-travel=ext guest
// would run at whatever phase the boot left).
inline std::string UmlUnknownRefusal(std::string_view what,
                                     std::string_view why) {
  return absl::StrCat("could not read ", what, ": ", why,
                      "; fix: /proc is mounted before the start and the "
                      "clock works (test/qemu/uml_guest.cc)");
}

// The refusal for a guest whose clock moved between back-to-back reads with
// nothing happening ("" when it did not): after init has started a read of
// the clock does not advance virtual time, whoever makes it
// (third_party/linux/0004-um-ext-time-by-events.patch).
inline std::string UmlClockRefusal(std::int64_t first_ns,
                                   std::int64_t last_ns) {
  if (first_ns == last_ns) return "";
  return absl::StrCat("reading the clock moved virtual time from ", first_ns,
                      " to ", last_ns,
                      " ns; fix: the guest kernel lacks "
                      "third_party/linux/0004-um-ext-time-by-events.patch "
                      "(F1638)");
}

// The kernel command line word that has the guest print the pins below when
// it powers off (set by uml_runner for a target with expected numbers).
inline constexpr std::string_view kUmlEndPinsWord = "dcfs_end_pins=1";

inline constexpr std::uint64_t kFnvOffset = 14695981039346656037ULL;
inline constexpr std::uint64_t kFnvPrime = 1099511628211ULL;
inline constexpr std::uint64_t kLow63Bits = 0x7fffffffffffffffULL;

// A 63-bit FNV-1a hash of `bytes`: the value of the random-bytes pin.
inline std::uint64_t UmlFnv63(std::string_view bytes) {
  std::uint64_t hash = kFnvOffset;
  for (char c : bytes) {
    hash ^= static_cast<unsigned char>(c);
    hash *= kFnvPrime;
  }
  return hash & kLow63Bits;
}

// The two TT-LOG lines the guest prints after the test's script has ended,
// in the form the runner turns into expected rows (`clock-at-end | ns |` the
// CLOCK_REALTIME nanoseconds, `rng-at-end | hash |` the hash of the first
// bytes /dev/urandom gives then). Under a virtual clock and a seeded kernel
// the first is the sum of everything that moved time and the second a
// function of every draw: a leak of either into the guest shows as a moved
// row with the name of what leaked (F1638).
inline std::string UmlEndPinLines(std::int64_t real_ns, std::uint64_t rng) {
  return absl::StrCat("TT-LOG guest clock-at-end ", real_ns, " ns\n",
                      "TT-LOG guest rng-at-end ", rng, " hash\n");
}

}  // namespace dcfs

#endif  // TEST_QEMU_UML_START_H_
