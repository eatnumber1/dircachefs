// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// What the spin-ups are counted from (dcfs/spinup_monitor.cc, as it is), for
// crux-llvm, over an estimate that keeps what it is told of the newest call
// (harness_shared_estimate.cc proves what it does with that, and
// spinup_estimate_test.cc the estimate itself).
//
// Proved, for a call of a monitor in any state that its calls can leave it in,
// and an answer or work after it, with any request and errno, counters that say
// anything or cannot be read, and a clock that goes any way or cannot be read:
// - the disks' counters are read when they are first watched; before a request
//   and after the daemon's work once a second has gone by since, or the clock
//   was set back by one, and up to half a second sooner, as SharedEstimate's
//   LastLook may have it, which it says by; and after work that called the
//   source or let go of an object;
// - the estimate is told of the disks' use from the look before to this one if
//   they completed something between, or do I/O, and else of nothing;
// - it is told that the cache answered, at that time, exactly for a request
//   that did not reach the source, whose answer is none but that something is
//   not there, and which needs the disks natively: a lookup, or the first
//   listing, link's target or read of xattrs since the kernel let go of the
//   object, and not one of a name that the kernel has;
// - if another looks at the counters, that one is asked for a look more, and
//   nobody waits; if another asks who looks, the counters are read once more;
// - counters that cannot be read end the estimate for good, and no more;
// - the report has the start, the count of every request for metadata and of
//   those that did not reach the source, and the estimate's rows, or none.
//
// Not covered: times other than quarters of a second within four seconds; more
// than three requests before the call; of what another thread does, more than
// that it holds the lock of the look or asks for a look at the last moment;
// what is logged; and the table that keeps the objects apart, whose stub holds
// one entry. That one object's listing is not another's is seen where another
// is let go: what the kernel has of this one stays.

#include <array>
#include <cerrno>
#include <cstdint>
#include <utility>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/time/time.h"
#include "bedrock/clock_reading.h"
#include "dcfs/disk_counters.h"
#include "dcfs/protocol_events.h"
#include "dcfs/shared_estimate.h"
#include "dcfs/spinup_monitor.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/spinup_ghost.h"

namespace dcfs {
namespace {

// The private member: an explicit instantiation may name it
// ([temp.spec.general]).
template <typename Tag, auto kMember>
struct Expose {
  friend constexpr auto MemberOf(Tag) { return kMember; }
};
struct WantedTag {};
constexpr auto MemberOf(WantedTag);
template struct Expose<WantedTag, &SpinupMonitor::wanted_>;

// chosen: a time of today
constexpr absl::Time kStart = absl::FromUnixSeconds(1'800'000'000);
constexpr Ino kObject = 7;  // chosen: any
constexpr Ino kOther = 62;  // chosen: another, in the same part of AskedOf

// A quarter of a second each: the shortest time that matters is a half.
absl::Time AnyTime() {
  // chosen: under the second for which a look holds
  constexpr absl::Duration kHalf = absl::Milliseconds(500);
  constexpr uint32_t kMostSeconds = 3;  // chosen: a look, a second and more
  absl::Time time = kStart + absl::Seconds(Any32UpTo("seconds", kMostSeconds));
  if (Either("half a second more")) time += kHalf;
  return Either("a quarter more") ? time + kHalf / 2 : time;
}

ClockReading AnyReading() {
  if (Either("no clock")) return ClockReading::Failed(EINVAL);
  return AnyTime();
}

// What the monitor is to do, said again of its four calls.
struct Model {
  bool watches = false;
  absl::Time last_look;
  uint64_t completed = 0;
  uint64_t backing_calls = 0;
  bool let_go = false;
  bool has_listing = false;
  bool has_target = false;
  bool has_xattrs = false;
  int64_t requests = 0;
  int64_t from_cache = 0;

  // A look is due: by another, if one is at it, and twice if another asks for
  // one at the end of the first.
  void Look(Told &told, absl::Time now) {
    Check(g_monitor.tried, "looks");
    Check(g_monitor.taken + (g_monitor.another_looks ? 1 : 0) ==
              (g_monitor.another_asked ? 2 : 1),
          "tries");
    if (g_monitor.taken > 0) LookOnce(told, now);
    if (g_monitor.taken > 1) LookOnce(told, now);
  }

  void LookOnce(Told &told, absl::Time now) {
    if (!watches) return;
    ++told.looks;
    if (g_monitor.unreadable) {
      watches = false;
      return;
    }
    if (g_monitor.ios.in_flight || g_monitor.ios.completed != completed) {
      ++told.uses;
      told.use_from = last_look;
      told.use_at = now;
    }
    completed = g_monitor.ios.completed;
    last_look = now;
  }

  // As the CPUs' parts of the estimate have the last look: then none comes
  // later than a second after the real one, or after the clock was set back by
  // one.
  bool LookIsDue(absl::Time now) const {
    constexpr absl::Duration kSecond = absl::Seconds(1);
    absl::Duration told = now - g_monitor.cells_look_before;
    bool due = told >= kSecond || told <= SharedEstimate::kToldWithin - kSecond;
    absl::Duration since = now - last_look;
    Check(due || (since < kSecond && since > -kSecond), "too-late");
    return due;
  }

  // Whether the kernel lacked what `op` asks for, which it has after it.
  bool Reads(Op op) {
    if (op == Op::kReaddir || op == Op::kReaddirplus) {
      return !std::exchange(has_listing, true);
    }
    if (op == Op::kReadlink) return !std::exchange(has_target, true);
    if (op == Op::kGetxattr || op == Op::kListxattr) {
      return !std::exchange(has_xattrs, true);
    }
    return op == Op::kLookup;
  }
};

bool IsForMetadata(Op op) {
  return op == Op::kLookup || op == Op::kGetattr || op == Op::kReadlink ||
         op == Op::kOpendir || op == Op::kReaddir || op == Op::kReaddirplus ||
         op == Op::kStatfs || op == Op::kGetxattr || op == Op::kListxattr ||
         op == Op::kAccess;
}

void AnyCounters() {
  g_monitor.told = {};
  g_monitor.cells_look_before = g_monitor.cells_look;
  g_monitor.cpu = Either("another CPU") ? 1 : 0;
  g_monitor.tried = false;
  g_monitor.taken = 0;
  g_monitor.another_looks = false;
  g_monitor.another_asked = false;
  g_monitor.unreadable = Either("unreadable");
  g_monitor.ios = {.completed = Any64("completed"),
                   .in_flight = Either("in flight")};
}

void Begin(SpinupMonitor &monitor, Model &model, Told &told) {
  ClockReading now = AnyReading();
  monitor.Begins(now);
  if (model.watches && now.ok() && model.LookIsDue(*now)) {
    model.Look(told, *now);
  }
}

void Answer(SpinupMonitor &monitor, Model &model, Told &told) {
  ClockReading now = AnyReading();
  ProtocolRequest request = {.op = static_cast<Op>(Any32UpTo(
                                 "op", static_cast<uint32_t>(Op::kCount) - 1)),
                             .ino = kObject};
  bool reached = Either("reached the source");
  auto errnum = static_cast<int>(Any32("errno"));
  bool had_name = Either("has the name");
  monitor.Answered(request, reached, had_name, errnum, now);
  if (!IsForMetadata(request.op)) return;
  ++model.requests;
  if (!reached) ++model.from_cache;
  bool answered = errnum == 0 || errnum == ENOENT || errnum == ENODATA;
  if (!model.watches || !answered) return;
  if (model.Reads(request.op) && !had_name && !reached && now.ok()) {
    ++told.answers;
    told.answered_at = *now;
  }
}

void Work(SpinupMonitor &monitor, Model &model, Told &told) {
  ClockReading now = AnyReading();
  uint64_t calls = Any64("calls of the source");
  monitor.Worked(calls, now);
  bool called = std::exchange(model.backing_calls, calls) != calls;
  bool let_go = std::exchange(model.let_go, false);
  if (!model.watches || !now.ok()) return;
  if (called || let_go || model.LookIsDue(*now)) model.Look(told, *now);
}

void Forget(SpinupMonitor &monitor, Model &model) {
  Ino ino = Either("another object") ? kOther : kObject;
  monitor.Forgot(ino);
  model.let_go = true;
  if (ino != kObject) return;
  model.has_listing = false;
  model.has_target = false;
  model.has_xattrs = false;
}

void CheckTold(const Told &expected) {
  const Told &told = g_monitor.told;
  Check(told.looks == expected.looks, "looks");
  Check(told.uses == expected.uses, "uses");
  if (expected.uses != 0) {
    Check(told.use_from == expected.use_from && told.use_at == expected.use_at,
          "use-at");
  }
  Check(told.answers == expected.answers, "answers");
  if (expected.answers != 0) {
    Check(told.answered_at == expected.answered_at, "answered-at");
  }
  // Who tried to look, and left it to another, leaves that one asked. And who
  // has looked leaves nobody's wish.
  if (g_monitor.tried && g_monitor.wanted != nullptr) {
    Check(*g_monitor.wanted == g_monitor.another_looks, "not-heard");
  }
}

void CheckReport(SpinupMonitor &monitor, const Model &model) {
  absl::Time now = AnyTime();
  SpinupMonitor::Report report = monitor.ReportAt(now);
  Check(report.since == kStart, "since");
  Check(report.metadata_requests == model.requests, "requests");
  Check(report.from_cache == model.from_cache, "from-cache");
  Check(report.spinups.has_value() == model.watches, "watches");
  if (report.spinups.has_value()) {
    Check(report.spinups->front().spindown == now - absl::UnixEpoch(),
          "reported-at");
  }
}

// Brings the monitor to any state that its calls can leave, by calls of its
// own: one for each thing it keeps.
void Reach(SpinupMonitor &monitor, Model &model) {
  constexpr std::array kReads = {Op::kReaddir, Op::kReadlink, Op::kGetxattr};
#pragma clang loop unroll(full)
  for (Op op : kReads) {
    if (!Either("read before")) continue;
    monitor.Answered({.op = op, .ino = kObject}, /*reached_backing=*/true,
                     /*kernel_has_name=*/false, 0, kStart);
    ++model.requests;
    if (model.watches) model.Reads(op);
  }
  model.backing_calls = Any64("calls before");
  monitor.Worked(model.backing_calls, ClockReading::Failed(EINVAL));
  if (Either("let go before")) {
    monitor.Forgot(kOther);
    model.let_go = true;
  }
}

// Two cases for crux, which calls no function that may be one of two.
template <bool kWatches>
void Prove() {
  SpinupMonitor monitor(kStart);
  Model model;
  AnyCounters();
  if constexpr (kWatches) {
    absl::Time now = AnyTime();
    monitor.WatchDisks(
        []() -> absl::StatusOr<DiskIos> {
          ++g_monitor.told.looks;
          if (g_monitor.unreadable) return AnyErrno();
          return g_monitor.ios;
        },
        now);
    model.watches = true;
    model.last_look = now;
    Told told = {};
    model.Look(told, now);
    CheckTold(told);
    Check(g_monitor.start == now, "start");
    // From here on others look too.
    g_monitor.wanted = &(monitor.*MemberOf(WantedTag()));
  }
  Reach(monitor, model);
  AnyCounters();
  Told told = {};
  if (Either("begin")) {
    Begin(monitor, model, told);
  } else if (Either("answer")) {
    Answer(monitor, model, told);
  } else if (Either("work")) {
    Work(monitor, model, told);
  } else {
    Forget(monitor, model);
  }
  CheckTold(told);
  // What a call leaves is seen in the next answer, or the next look.
  AnyCounters();
  told = {};
  if (Either("an answer after it")) {
    Answer(monitor, model, told);
  } else {
    Work(monitor, model, told);
  }
  CheckTold(told);
  CheckReport(monitor, model);
#ifdef VACUITY_ACCEPT
  Check(told.answers == 0, "vacuity-accept");
#endif
#ifdef VACUITY_REFUSE
  Check(told.answers != 0, "vacuity-refuse");
#endif
}

}  // namespace
}  // namespace dcfs

int main() {
  if (dcfs::Either("watch")) {
    dcfs::Prove<true>();
  } else {
    dcfs::Prove<false>();
  }
  return 0;
}
