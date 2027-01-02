// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// An answer and a look at the disks' counters that come at once
// (dcfs/shared_estimate.cc, as it is), for crux-llvm, over an estimate that
// keeps what it is told (estimate_stubs.cc) and a mutex at which another thread
// cuts in (cut_in_stubs.cc).
//
// Proved, for an answer that comes at each moment of a look that differs for
// it, and a look at each moment of an answer, after an answer on the same CPU,
// on another, or none:
// - the estimate is told of each answer, once, by that look or by the next;
// - a look for which nothing was noted goes through no CPU.
//
// An answer is one hold of its CPU's mutex, so it comes before or after that
// CPU's turn in the look; and of what comes before, before or after the look
// takes the note down. A look comes before or after the hold of the answer.
//
// Not covered: an order of the two accesses to the note that the mutexes do not
// give, for crux has one order for all; dcfs/shared_estimate.h says why none
// matters.

#include <cstddef>
#include <optional>
#include <utility>

#include "absl/time/time.h"
#include "dcfs/shared_estimate.h"
#include "tools/parser_proof/cut_in_ghost.h"
#include "tools/parser_proof/estimate_ghost.h"
#include "tools/parser_proof/io_ghost.h"

namespace dcfs {
namespace {

constexpr size_t kCpu = 3;       // chosen: any but the first
constexpr size_t kOtherCpu = 5;  // chosen: another
// The moments of a look: the estimate's mutex is locked at the first, and then
// each CPU's has two.
constexpr int kBeforeTheCpu = 1 + (2 * static_cast<int>(kCpu));
constexpr int kAfterTheCpu = kBeforeTheCpu + 1;

constexpr absl::Time kStart = absl::UnixEpoch();
constexpr absl::Time kEarlier = absl::FromUnixSeconds(1);
constexpr absl::Time kAnswered = absl::FromUnixSeconds(2);
// chosen: after the others
constexpr absl::Time kLooked = absl::FromUnixSeconds(3);

// For what has no arguments.
SharedEstimate *g_shared __asm__("proof_shared") = nullptr;

// Whether it is the answer that cuts in, and not the look.
bool g_answer_cuts_in __asm__("proof_answer_cuts_in") = false;

void Answer() { g_shared->Answered(kCpu, true, kAnswered); }
void Look() { g_shared->Looked(std::nullopt, kLooked); }

// An answer and a look: the one that `answer_cuts_in` says at the moment `at`
// of the other. (Or after it, if it had none: that is an order too.)
void AtOnce(bool answer_cuts_in, int at) {
  g_answer_cuts_in = answer_cuts_in;
  g_cut_in = {.to_come = true, .at = at};
  if (answer_cuts_in) {
    Look();
  } else {
    Answer();
  }
  if (!std::exchange(g_cut_in.to_come, false)) return;
  CutIn();
}

void Prove() {
  SharedEstimate shared;
  g_shared = &shared;
  shared.Start(kStart);
  // (Each look is at one time, so only the note has one go through the CPUs.)
  Look();
  int answers = 1;
  if (Either("an answer before")) {
    shared.Answered(Either("on that CPU") ? kCpu : kOtherCpu, true, kEarlier);
    ++answers;
  }
  if (Either("an answer cuts in")) {
    if (Either("at the start")) {
      AtOnce(/*answer_cuts_in=*/true, 0);
    } else if (Either("before the CPU's turn")) {
      AtOnce(/*answer_cuts_in=*/true, kBeforeTheCpu);
    } else {
      AtOnce(/*answer_cuts_in=*/true, kAfterTheCpu);
    }
  } else if (Either("a look cuts in before")) {
    AtOnce(/*answer_cuts_in=*/false, 0);
  } else {
    AtOnce(/*answer_cuts_in=*/false, 1);
  }
#ifdef VACUITY_ACCEPT
  Check(g_estimate.answers == 0, "vacuity-accept");
#endif
#ifdef VACUITY_REFUSE
  Check(g_estimate.answers == answers, "vacuity-refuse");
#endif
  Look();
  Check(g_estimate.answers == answers, "told-once");
  Check(g_estimate.last_answered_at == kAnswered, "told-at");
  g_cut_in = {};
  Look();
  Check(g_estimate.answers == answers, "told-again");
  // The estimate's mutex alone.
  Check(g_cut_in.moments == 2, "looks-for-nothing");
}

}  // namespace

void CutIn() {
  if (g_answer_cuts_in) {
    Answer();
  } else {
    Look();
  }
}

}  // namespace dcfs

int main() {
  dcfs::Prove();
  return 0;
}
