// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// absl's mutex as mutex_stubs.cc has it, but for one that is locked while
// another is held, and for a second thread: it does all that it does at one
// moment, before a mutex is locked or after one was given back. To lock one
// that is held fails the proof: also for the second thread, which would wait.
//
// Two threads that share only what the mutexes guard, and atomics, do nothing
// that this leaves out if one of them has one hold of a mutex and nothing
// beside it. The order of the atomics is the one that the mutexes give, or
// stronger.
#include "absl/base/nullability.h"
#include "absl/synchronization/mutex.h"
#include "tools/parser_proof/cut_in_ghost.h"
#include "tools/parser_proof/io_ghost.h"

namespace dcfs {

CutInGhost g_cut_in = {};

namespace {

// What is held: the second was locked last.
const absl::Mutex *absl_nullable g_first __asm__("proof_first_mutex") = nullptr;
const absl::Mutex *absl_nullable g_second __asm__("proof_second_mutex") =
    nullptr;

void Moment() {
  int moment = g_cut_in.moments++;
  if (!g_cut_in.to_come || moment != g_cut_in.at) return;
  g_cut_in.to_come = false;
  CutIn();
}

}  // namespace

// NOLINTBEGIN(misc-use-internal-linkage): the linker resolves these names.
void Locked(const absl::Mutex *absl_nonnull mutex) __asm__(
    "_ZN4absl12lts_202608175Mutex4lockEv");
void Locked(const absl::Mutex *absl_nonnull mutex) {
  Moment();
  Check(g_first != mutex && g_second == nullptr, "locked-what-is-held");
  (g_first == nullptr ? g_first : g_second) = mutex;
}
void Unlocked(const absl::Mutex *absl_nonnull mutex) __asm__(
    "_ZN4absl12lts_202608175Mutex6unlockEv");
void Unlocked(const absl::Mutex *absl_nonnull mutex) {
  auto *&last = g_second == nullptr ? g_first : g_second;
  Check(last == mutex, "unlocked-what-is-not-held");
  last = nullptr;
  Moment();
}
// NOLINTEND(misc-use-internal-linkage)

}  // namespace dcfs
