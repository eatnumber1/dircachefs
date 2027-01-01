// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// absl's mutex for the one thread that crux has: held, or not. To lock one
// while any is held, or to give back one that is not, fails the proof
// (harness_said_once.cc plants both).
//
// Left out: other threads, and so the wait for one that holds it and who gets
// it next; and absl's own search for deadlocks, in a build with asserts, which
// uses memory that crux cannot follow. So no proof that links this says what
// two requests do at once.
#include "absl/base/nullability.h"
#include "absl/synchronization/mutex.h"
#include "tools/parser_proof/io_ghost.h"

namespace dcfs {
namespace {

// What is held: one at a time, as no caller needs two.
const absl::Mutex *absl_nullable g_held __asm__("proof_held_mutex") = nullptr;

}  // namespace

// NOLINTBEGIN(misc-use-internal-linkage): the linker resolves these names.
void Locked(const absl::Mutex *absl_nonnull mutex) __asm__(
    "_ZN4absl12lts_202608175Mutex4lockEv");
void Locked(const absl::Mutex *absl_nonnull mutex) {
  Check(g_held == nullptr, "locked-with-a-lock");
  g_held = mutex;
}
void Unlocked(const absl::Mutex *absl_nonnull mutex) __asm__(
    "_ZN4absl12lts_202608175Mutex6unlockEv");
void Unlocked(const absl::Mutex *absl_nonnull mutex) {
  Check(g_held == mutex, "unlocked-what-is-not-held");
  g_held = nullptr;
}
// NOLINTEND(misc-use-internal-linkage)

}  // namespace dcfs
