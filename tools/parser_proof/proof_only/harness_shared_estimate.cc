// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// How the requests share the estimate of spin-ups (dcfs/shared_estimate.cc, as
// it is), for crux-llvm, over an estimate that keeps what it is told
// (estimate_stubs.cc; spinup_estimate_test.cc proves the estimate itself).
//
// Proved, for up to two answers on one or two CPUs, each from the cache or not
// and at any time, then a look at the disks' counters that may have found a
// use, or the end of the estimate, then one more answer, and a report:
// - there is an estimate from Start to Stop, which begins at the time of Start;
// - at the look and at the report it is told of the answers that would have
//   needed the disks since the look before, of those and no others, each once:
//   in the order of their times, and of two at one time as one;
// - it is told of them before the use that the look found, and of that use as
//   it was;
// - the report counts each answer, by where it came from, whether there is an
//   estimate or not, and has the estimate's rows, or none.
//
// Not covered: times other than quarters of a second within four seconds; of
// more than two answers between two looks, that it is the first and the last
// that are told (SpinupEstimateTest.AnswersBetweenTwoOthersChangeNothing has
// what that does); the other CPUs; and two threads at once, as mutex_stubs.cc
// says: each part of a CPU and the estimate is read and written under its own
// mutex alone.
//
// The proof of the monitor (harness_spinup_monitor.cc) has a stand-in for this,
// shared_estimate_stubs.cc. All that the stand-in claims is checked here:
// - Runs() is true from Start to Stop, and Start tells its time: "runs",
//   "start";
// - Looked tells of a use, if one was found and there is an estimate, with both
//   of its times: "uses", "use-at";
// - LastLook has on each CPU the time of the last call of Looked, or one before
//   it by less than kToldWithin: "last-look";
// - Answered counts the answer by where it came from, and tells of one that
//   spared the disks, with its time: "from-cache", "passed-on", "answers",
//   "first-at", "last-at". The stand-in tells at once. Here it is at the next
//   look or report, and before the use that the look found: "answers-first";
// - Report has both counts, and the rows at its time if there is an estimate:
//   "has-rows", "reported-at".

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>

#include "absl/time/time.h"
#include "dcfs/shared_estimate.h"
#include "tools/parser_proof/cut_in_ghost.h"
#include "tools/parser_proof/estimate_ghost.h"
#include "tools/parser_proof/io_ghost.h"

namespace dcfs {
namespace {

constexpr size_t kCpu = 3;  // chosen: any
// chosen: another, and more than the parts of bedrock::Sharded
constexpr size_t kFarCpu = 70;

absl::Time AnyTime() {
  // chosen: a time of today
  constexpr absl::Time kStart = absl::FromUnixSeconds(1'800'000'000);
  constexpr uint32_t kMostSeconds = 3;  // chosen: so that each order occurs
  // chosen: two times in one second too
  constexpr absl::Duration kHalf = absl::Milliseconds(500);
  absl::Time time = kStart + absl::Seconds(Any32UpTo("seconds", kMostSeconds));
  if (Either("half a second more")) time += kHalf;
  return Either("a quarter more") ? time + kHalf / 2 : time;
}

// What it is to do, said again.
struct Model {
  bool runs = false;
  int64_t from_cache = 0;
  int64_t passed_on = 0;
  absl::Time last_look;
  // The times of the answers to be told of.
  std::optional<absl::Time> one;
  std::optional<absl::Time> other;

  void Spare(absl::Time at) { (one.has_value() ? other : one) = at; }

  // The estimate has been told of them, if there is one.
  void CheckTold() {
    int answers = 0;
    if (runs && one.has_value()) {
      absl::Time at = other.value_or(*one);
      answers = at == *one ? 1 : 2;
      Check(g_estimate.first_answered_at == std::min(*one, at), "first-at");
      Check(g_estimate.last_answered_at == std::max(*one, at), "last-at");
    }
    Check(g_estimate.answers == answers, "answers");
    one = std::nullopt;
    other = std::nullopt;
  }
};

void Answer(SharedEstimate &shared, Model &model, size_t cpu) {
  bool from_cache = Either("from the cache");
  std::optional<absl::Time> spared;
  if (Either("spared the disks")) spared = AnyTime();
  shared.Answered(cpu, from_cache, spared);
  ++(from_cache ? model.from_cache : model.passed_on);
  if (spared.has_value()) model.Spare(*spared);
}

void Look(SharedEstimate &shared, Model &model) {
  std::optional<absl::Time> used_since;
  if (Either("the disks were used")) used_since = AnyTime();
  absl::Time now = AnyTime();
  shared.Looked(used_since, now);
  bool used = model.runs && used_since.has_value();
  Check(g_estimate.uses == (used ? 1 : 0), "uses");
  if (used) {
    Check(g_estimate.use_from == *used_since && g_estimate.use_at == now,
          "use-at");
    Check(g_estimate.answers_before_use == g_estimate.answers, "answers-first");
  }
  model.CheckTold();
  if (model.runs) model.last_look = now;
}

void Report(SharedEstimate &shared, Model &model) {
  absl::Time now = AnyTime();
  g_estimate.answers = 0;
  SharedEstimate::Totals totals = shared.Report(now);
  model.CheckTold();
  Check(totals.from_cache == model.from_cache, "from-cache");
  Check(totals.passed_on == model.passed_on, "passed-on");
  Check(totals.spinups.has_value() == model.runs, "has-rows");
  if (totals.spinups.has_value()) {
    Check(totals.spinups->front().spindown == now - absl::UnixEpoch(),
          "reported-at");
  }
}

void Prove() {
  SharedEstimate shared;
  Model model;
  Check(!shared.Runs(), "runs");
  if (Either("start")) {
    absl::Time start = AnyTime();
    shared.Start(start);
    model.runs = true;
    Check(g_estimate.start == start, "start");
  }
  // As the daemon does at once (SpinupMonitor::WatchDisks).
  Look(shared, model);
  g_estimate.uses = 0;
  if (Either("an answer")) Answer(shared, model, kCpu);
  if (Either("another on that CPU")) {
    Answer(shared, model, kCpu);
  } else if (Either("another on another CPU")) {
    Answer(shared, model, kFarCpu);
  }
  Check(g_estimate.answers == 0, "told-too-soon");
  if (Either("look")) {
    Look(shared, model);
    // One that came after it, for the report.
    if (Either("an answer after it")) Answer(shared, model, kCpu);
  } else if (Either("stop")) {
    shared.Stop();
    model.runs = false;
  }
  Check(shared.Runs() == model.runs, "runs");
  Report(shared, model);
  for (size_t cpu : {kCpu, kFarCpu}) {
    absl::Duration behind = model.last_look - shared.LastLook(cpu);
    Check(
        behind >= absl::ZeroDuration() && behind < SharedEstimate::kToldWithin,
        "last-look");
  }
#ifdef VACUITY_ACCEPT
  Check(g_estimate.answers == 0, "vacuity-accept");
#endif
#ifdef VACUITY_REFUSE
  Check(g_estimate.answers != 0, "vacuity-refuse");
#endif
}

}  // namespace

// Nobody does, here (harness_shared_estimate_at_once.cc).
void CutIn() {}

}  // namespace dcfs

int main() {
  dcfs::Prove();
  return 0;
}
