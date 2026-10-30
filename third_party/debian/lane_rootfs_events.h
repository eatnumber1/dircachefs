// SPDX-License-Identifier: MIT
#ifndef DCFS_THIRD_PARTY_DEBIAN_LANE_ROOTFS_EVENTS_H_
#define DCFS_THIRD_PARTY_DEBIAN_LANE_ROOTFS_EVENTS_H_

// The trace events of the lane-rootfs protocol: one call for each step of
// lane_rootfs_extract that formal/lane_rootfs_sweep_lock.tla models, with the
// observation the model writes for it. Trace validation
// (formal/LaneRootfsTrace.tla) checks that a recorded run is a behavior of the
// model; docs/plan/notes/lane-rootfs-trace-2026-10-30.md ("Events", "Order of
// events") has the table of events and the order the lines must keep.
//
// As with dcfs/protocol_events.h, production calls a no-op: the program gets
// its events from MainEvents(), which lane_rootfs_events_main.cc defines as a
// new Events (a no-op, as NoEvents() is), and which the testonly program
// (lane_rootfs_extract_static) links from testonly/lane_rootfs_recorder.cc
// instead. That recorder writes the lines when DCFS_ROOTFS_TRACE names an
// output, and only it has the crash points (DCFS_LANE_ROOTFS_CRASH_AT) and
// the code faults (DCFS_LANE_ROOTFS_FAULT).

#include <initializer_list>
#include <memory>
#include <string>
#include <string_view>

#include "absl/functional/function_ref.h"
#include "absl/status/statusor.h"

namespace dcfs::lane_rootfs {

// A code fault of the testonly program: a mutant whose traces the checker
// must reject (third_party/debian/lane_rootfs_race_test.cc).
enum class Fault {
  kNoGlobalLock,  // a sweep takes no sweep lock, and its try always gets
  kNoKeyLock,     // a sweep takes no key lock, and each key try gets
};

// One field of an event line: a JSON string, or with `bare` a JSON literal
// (`got`'s true or false).
struct Field {
  std::string_view name;
  std::string value;
  bool bare = false;
};

class Events {
 public:
  virtual ~Events() = default;

  // Whether a recorder listens. The extractor reads the identities a line
  // carries (statx(2) of a tree, a lock file's inode) only then.
  virtual bool Recording() const { return false; }

  // The line of event `ev` of this process (the actor), with `fields` after
  // `ev` and `a` in the order given.
  virtual void Emit(std::string_view /*ev*/,
                    std::initializer_list<Field> /*fields*/) {}

  // Runs `step` inside the trace mutex (an exclusive flock(2) of
  // <cache_root>/.trace.lock while recording): a syscall whose result
  // depends on other actors, and its line, or a line and the unlock it
  // stands for (the note, "Order of events").
  virtual void Serialized(absl::FunctionRef<void()> step) { step(); }

  // A crash point. If it is the one the test chose, the recorder writes
  // `crash` and runs `close_locks` inside the trace mutex, and the process
  // ends (_exit); otherwise nothing happens.
  virtual void CrashPoint(std::string_view /*point*/,
                          absl::FunctionRef<void()> /*close_locks*/) {}

  // Whether the program was built to have `fault` (never in production).
  virtual bool Has(Fault /*fault*/) const { return false; }
};

// The events of a run nobody records.
Events &NoEvents();

// The program's events, for the cache root `cache_root` (where the trace
// mutex's lock file is): a new Events, which records nothing, in production;
// the recorder's in the testonly program, or an error when its environment
// names an output it cannot open, a malformed crash point or an unknown fault.
absl::StatusOr<std::unique_ptr<Events>> MainEvents(
    const std::string &cache_root);

}  // namespace dcfs::lane_rootfs

#endif  // DCFS_THIRD_PARTY_DEBIAN_LANE_ROOTFS_EVENTS_H_
