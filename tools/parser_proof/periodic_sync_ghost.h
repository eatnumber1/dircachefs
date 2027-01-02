// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What the proof of when a sync point runs (harness_periodic_sync.cc) and its
// stubs (periodic_sync_stubs.cc) both see.

#ifndef TOOLS_PARSER_PROOF_PERIODIC_SYNC_GHOST_H_
#define TOOLS_PARSER_PROOF_PERIODIC_SYNC_GHOST_H_

#include <atomic>
#include <cstdint>

#include "absl/base/nullability.h"
#include "absl/time/time.h"
#include "dcfs/dirty_ages.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/sync_point.h"

namespace dcfs {

// How the rows that are left after a point are counted.
enum class CountedBy : uint8_t { kNothing, kCleared, kDriving, kUntried };

// The object that a point says may be gone, if one does.
inline constexpr InodeId kGoneObject = 7;

// When a row was first seen, if it was: no std::optional, as a copy of an empty
// one would read a time that nobody set.
struct FirstSeenAt {
  bool known = false;
  absl::Time at;
};

struct PeriodicSyncGhost {
  // The call's time, which the harness gives.
  absl::Time now;
  // The order of what happened, from 1, and when each did last; 0: never.
  int events = 0;
  int begun_at = 0;
  int stepped_at = 0;
  int counted_at = 0;
  int noted_at = 0;
  int durable_at = 0;
  // How often.
  int begins = 0;
  int steps = 0;
  int durable_points = 0;
  int wal_syncs = 0;
  int cache_events = 0;
  int syncs = 0;
  // Whether the rows' ages were noted, the bounds of those that are old enough,
  // and those of the point that took the step.
  bool aged = false;
  DirtyBounds old;
  // When the oldest row of each kind was first seen, and the ages of the
  // changes among those that are asked.
  FirstSeenAt any_seen;
  FirstSeenAt atime_seen;
  const DirtyAges *absl_nullable ages = nullptr;
  DirtyBounds tried;
  bool some_wait = false;
  // The earlier point that it was given for the step, whether it knew that one
  // waits, whether something has changed since its walk began, and when it
  // committed.
  const SyncPoint *absl_nullable knew = nullptr;
  bool beside = false;
  bool changed = false;
  uint64_t committed_at = 0;
  // The step: whether there is more, whether it then waits for its proof, how
  // often it met the object that may be gone, and what failed, as it lies in
  // memory (raw_answer.h, Inlined; 0 if nothing did): the step, one object, the
  // count of what is left, and the cache's durable point.
  bool more = false;
  bool awaits_proof = false;
  uint32_t met = 0;
  uintptr_t step_failed = 0;
  uintptr_t object_failed = 0;
  uintptr_t uncounted = 0;
  uintptr_t undurable = 0;
  CountedBy counted_by = CountedBy::kNothing;
  OldestDirty left;
  // Whether the cache has a commit that is not durable.
  bool committed = false;
  // Whether a failure that the database holds was asked for.
  bool failure_asked = false;
  // The rows that a failure keeps; the last number and the last duration that
  // were made a text; and what the line says, how often, of the rows and of the
  // time since the last success, or since the start.
  int64_t rows = 0;
  bool rows_uncounted = false;
  int64_t number_made = 0;
  absl::Duration duration_made;
  int kept_said = 0;
  int64_t rows_said = 0;
  bool said_uncounted = false;
  int since_said = 0;
  bool since_a_success = false;
  absl::Duration age_said;
  // Whether a line that comes every so many seconds was let through, and how
  // many seconds it asked for.
  bool logs_now = false;
  int log_every = 0;
  // When the timer is wanted, how often it was set, and for how long.
  absl::Time timer_due;
  int timers_set = 0;
  absl::Duration timer_after;
  // The note of who found the lock of the steps held; whether that was tried,
  // whether another held it, and whether another tried it in vain just before
  // it was given back.
  std::atomic<bool> *absl_nullable was_held = nullptr;
  bool tried_to_step = false;
  bool another_steps = false;
  bool another_asked = false;
  // What the daemon was told of the work that is left.
  int told_worked = 0;
  bool told_more = false;
};
// The stubs' own state is named proof_, which the module keeps (crux.bzl).
extern PeriodicSyncGhost g_periodic __asm__("proof_periodic_sync_ghost");

}  // namespace dcfs

#endif  // TOOLS_PARSER_PROOF_PERIODIC_SYNC_GHOST_H_
