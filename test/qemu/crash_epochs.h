// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The states that a power cut may leave of a disk, from its dm-log-writes log:
// what lies before a FLUSH is durable after it, any part of the ordinary writes
// after it may have landed, and a FUA write is durable once done. A log gives a
// FLUSH when it completes, after each ordinary write that had completed when it
// was issued, and a FUA write when that completes: between two FLUSHes it does
// not order the ordinary writes against the FUA ones.
#ifndef TEST_QEMU_CRASH_EPOCHS_H_
#define TEST_QEMU_CRASH_EPOCHS_H_

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/statusor.h"

namespace dcfs {

struct LogEntry {
  uint64_t index = 0;
  uint64_t sectors = 0;
  bool flush = false;
  bool fua = false;
  bool discard = false;
  // A mark's name, empty of what is none.
  std::string mark = {};
};

// Reads what `crash_states log-list` prints.
absl::StatusOr<std::vector<LogEntry>> ParseLogList(std::string_view text);

struct CrashState {
  // How it was chosen: "fua", "tear", "tearalone", "subset", "lose1", "keep1"
  // or "random".
  std::string kind;
  // What has landed, as arguments of `crash_states log-apply`.
  std::vector<std::string> entries;
};

struct EpochLimits {
  // How many states to take; the torn ones are at most half of them.
  size_t share = 0;
  // An epoch of no more subsets than this has all of them taken, whatever its
  // share.
  size_t exhaustive = 0;
  // The log's sectors in a block of 4 KiB, the unit that a disk may tear a
  // write at.
  uint64_t block_sectors = 0;
  // Of the random subsets.
  uint32_t seed = 0;
};

struct CrashEpoch {
  size_t fua_writes = 0;
  size_t ordinary_writes = 0;
  // Whether every subset of the ordinary writes was taken.
  bool exhaustive = false;
  size_t torn = 0;
  std::vector<CrashState> states;
};

// The states of the epoch [from, to) of a log, where `from` is a FLUSH and `to`
// the next one or the log's end: each prefix of its FUA writes with no ordinary
// one; and with all of its FUA writes, an ordinary write of several blocks
// torn, or a proper subset of the ordinary ones: every one, or up to the share
// each with one write lost, each with one kept, and random ones.
CrashEpoch StatesOfEpoch(std::span<const LogEntry> log, uint64_t from,
                         uint64_t to, const EpochLimits &limits);

}  // namespace dcfs

#endif  // TEST_QEMU_CRASH_EPOCHS_H_
