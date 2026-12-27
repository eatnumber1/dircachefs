// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The kernel's three writeback settings and the queue of their events, as the
// stubs of the calls on them (writeback_stubs.cc) keep them for
// harness_writeback.cc.
#ifndef TOOLS_PARSER_PROOF_PROOF_ONLY_WRITEBACK_GHOST_H_
#define TOOLS_PARSER_PROOF_PROOF_ONLY_WRITEBACK_GHOST_H_

#include <array>
#include <cstddef>
#include <cstdint>

#include "tools/parser_proof/written_text.h"

namespace dcfs {

inline constexpr size_t kSettingFiles = 3;
inline constexpr size_t kNoCall = SIZE_MAX;

// An event of the queue: the watch it is of, its mask, and how long a name
// follows it.
struct QueuedEvent {
  int watch = 0;
  uint32_t mask = 0;
  uint32_t name_bytes = 0;
};

struct WritebackGhost {
  // What each setting's file holds, whether it is watched, and how often it was
  // read.
  std::array<WrittenText, kSettingFiles> texts;
  std::array<bool, kSettingFiles> watched = {};
  std::array<int, kSettingFiles> reads = {};
  // The queue, of which a read takes `each_read` events.
  static constexpr size_t kMostEvents = 2;
  std::array<QueuedEvent, kMostEvents> events = {};
  size_t queued = 0;
  size_t taken = 0;
  size_t each_read = 1;
  // The call that fails, counted from 0, and how many there were.
  size_t fails = kNoCall;
  size_t calls = 0;
};
// The stubs' own state is named proof_, which the module keeps (crux.bzl).
extern WritebackGhost g_writeback __asm__("proof_writeback_ghost");

// The watch descriptor of a setting's file.
inline int WatchOf(size_t which) { return static_cast<int>(which) + 1; }

}  // namespace dcfs

#endif  // TOOLS_PARSER_PROOF_PROOF_ONLY_WRITEBACK_GHOST_H_
