// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The estimate of spin-ups as the requests share it, for the proof of what it
// is told (harness_spinup_monitor.cc): it keeps that, and reports when it was
// asked. harness_shared_estimate.cc proves each claim of it of the real one,
// and lists them. The lock of a look, which another may hold or want, and the
// CPU that the harness names. And how absl moves the function that reads the
// counters, which holds nothing here: absl's own copies it onto itself at the
// end, which crux takes for a memcpy of memory that overlaps.
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <utility>

#include "absl/base/nullability.h"
#include "absl/time/time.h"
#include "dcfs/shared_estimate.h"
#include "dcfs/spinup_estimate.h"
#include "dcfs/tried_lock.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/spinup_ghost.h"

namespace dcfs {

MonitorGhost g_monitor = {};

void SharedEstimate::Start(absl::Time now) {
  runs_.store(true, std::memory_order_relaxed);
  g_monitor.start = now;
}

void SharedEstimate::Stop() { runs_.store(false, std::memory_order_relaxed); }

// The class is dcfs's own, whose members these are.
// NOLINTBEGIN(readability-convert-member-functions-to-static)
// The class is dcfs's own, whose members these are.
// NOLINTBEGIN(readability-make-member-function-const)
void SharedEstimate::Looked(std::optional<absl::Time> used_since,
                            absl::Time now) {
  if (!Runs()) return;
  // No later than the look and not long before it, as the real one says.
  bool must_tell =
      now < g_monitor.cells_look || now - g_monitor.cells_look >= kToldWithin;
  if (must_tell || Either("told of the look")) g_monitor.cells_look = now;
  if (!used_since.has_value()) return;
  ++g_monitor.told.uses;
  g_monitor.told.use_from = *used_since;
  g_monitor.told.use_at = now;
}

absl::Time SharedEstimate::LastLook(size_t cpu) {
  Check(std::cmp_equal(cpu, g_monitor.cpu), "own-cpu");
  return g_monitor.cells_look;
}

void SharedEstimate::Answered(size_t cpu, bool from_cache,
                              std::optional<absl::Time> spared) {
  Check(std::cmp_equal(cpu, g_monitor.cpu), "own-cpu");
  ++(from_cache ? g_monitor.from_cache : g_monitor.passed_on);
  if (!spared.has_value()) return;
  ++g_monitor.told.answers;
  g_monitor.told.answered_at = *spared;
}

SharedEstimate::Totals SharedEstimate::Report(absl::Time now) {
  Totals totals = {.from_cache = g_monitor.from_cache,
                   .passed_on = g_monitor.passed_on,
                   .spinups = std::nullopt};
  if (!Runs()) return totals;
  SpinupEstimate::Rows rows = {};
  rows[0].spindown = now - absl::UnixEpoch();
  totals.spinups = rows;
  return totals;
}
// NOLINTEND(readability-make-member-function-const)
// NOLINTEND(readability-convert-member-functions-to-static)

// NOLINTBEGIN(misc-use-internal-linkage): the linker resolves these names, as
// the symbols they override.

int Cpu() __asm__("_ZN7bedrock8syscalls12sched_getcpuEv");
int Cpu() { return g_monitor.cpu; }

// (Clang checks that nobody looks, or gives the lock back, without it.)
bool TriedToLook(TriedLock *absl_nonnull lock) __asm__(
    "_ZN4dcfs9TriedLock7TryLockEv");
bool TriedToLook(TriedLock *absl_nonnull) {
  g_monitor.tried = true;
  if (g_monitor.wanted != nullptr) {
    Check(*g_monitor.wanted, "tried-before-it-is-said");
    g_monitor.another_looks = Either("another-looks");
  }
  if (!g_monitor.another_looks) ++g_monitor.taken;
  return !g_monitor.another_looks;
}
void LookedAt(TriedLock *absl_nonnull lock) __asm__(
    "_ZN4dcfs9TriedLock6UnlockEv");
void LookedAt(TriedLock *absl_nonnull) {
  // Another finds it held at the last moment: once, or the look goes on for as
  // long as others want one.
  if (g_monitor.wanted == nullptr || g_monitor.another_asked) return;
  if (!Either("another-asks")) return;
  g_monitor.another_asked = true;
  *g_monitor.wanted = true;
}

void MoveNothing(uint8_t, void *absl_nonnull, void *absl_nonnull) __asm__(
    "_ZN4absl12lts_2026081722internal_any_invocable19LocalManagerTrivialENS1_"
    "14FunctionToCallEPNS1_15TypeErasedStateES4_");
void MoveNothing(uint8_t, void *absl_nonnull, void *absl_nonnull) {}
// NOLINTEND(misc-use-internal-linkage)

}  // namespace dcfs
