// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// When a sync point runs, what it does to the cache and what it logs
// (dcfs/periodic_sync.cc, as it is: all of it), for crux-llvm, over the stubs
// of a point's steps, of the dirty rows' ages and counts, of the cache's
// database and of the log (periodic_sync_stubs.cc, log_ghost_stubs.cc).
//
// Proved, whatever fails, for one call at any time, with any settings of the
// kernel's writeback, in any state that earlier calls may have left (STARTS: no
// point is under way; one is, alone or beside one that waits for its proof; one
// waits, whose proof has come or has not), and as it leaves such a state, so
// for any calls in any order:
// - a point begins only if none is under way. With a period one begins once
//   that has passed since the last began, or since the start; or, if the timer
//   has come, for a row that is old enough and for nothing else. With none
//   (vm.dirty_writeback_centisecs = 0) one begins only for a row that is old
//   enough, at most once an expiry, and the timer begins none;
// - the caller is told of each point once, before its first step;
// - of a point that is under way each call takes one step, and one that begins
//   takes its first at once, if a row is old enough; without one the backing
//   filesystem is not touched. A point knows of the one that waits for its
//   proof as it takes its first step;
// - a point that has committed, and has ended without its proof, waits,
//   in place of an earlier one; it goes on, alone, once it is proved and no
//   other is under way. Nothing else ends it;
// - which rows are old enough, and when the timer is wanted, is asked for the
//   time of the call, once the last row there is has been noted with that time;
// - a point's end comes with the cache's durable point, once, after all that it
//   committed, but for one that had waited for its proof, whose own came
//   before; nothing is synced if nothing was committed; and no call that ends
//   no point makes one;
// - what is left is counted once at the end, from what the point tried, or from
//   what it left if rows wait for a proof; after that, what has changed
//   meanwhile is noted;
// - the clock of the points moves with their beginnings alone: a program's sync
//   (SyncNow) leaves it;
// - a program's sync syncs once, whatever is due; it is answered with the
//   failure, of the sync or of the cache's durable point, which comes after a
//   success alone;
// - a point's failure (its own, else that of the count, else an object's), and
//   that of a program's sync, is a line at WARNING, with the error: always if
//   the last one succeeded, or if the errno is another than the last line's,
//   and else if a minute has passed since that line, or the clock was set back.
//   What was said, and when, is remembered. It says how many rows are kept, or
//   that nobody could count them, and how long ago the last success was, or the
//   start;
// - an object that may be gone is no failure, and is a line at WARNING, once in
//   a run;
// - a failure of the cache's durable point is a line at ERROR, with the error;
//   nothing else is logged at WARNING or above;
// - if the clock cannot be read no point begins or goes on, and nothing is
//   changed; that is said once a minute at most;
// - one call at a time takes a step: one that finds another at it changes
//   nothing. It has said so before it tries, and the one that takes the step
//   answers that there is more to all who said so until it gave the lock back,
//   at the last moment too: no step is lost. No lock is tried if no point is
//   under way or proved, no period is over, and the timer neither came nor is
//   wanted: so for most answers. With no period one is tried only if a row has
//   come since the ages were last noted, or if one is old enough by what was
//   noted then and no point began within an expiry;
// - unless more is to do, the timer is set if there is one, if a row drives a
//   point once all that is done, and if the kernel has a period: for when it is
//   wanted, unless it is set for no later;
// - a timer that came counts until no point is under way, and then for the next
//   that may begin;
// - the daemon is told whether more is to do.
//
// Not covered: what a step does and which rows are old enough, and when a timer
// is wanted (the harnesses of the sync points; dcfs/dirty_ages_test.cc); the
// cache's poison after a failed durable point; two objects that may be gone
// (one is met twice); a fraction of a second in the clock and the settings, but
// for when the last point was; that the daemon goes on calling, and sets the
// timer that it is asked for.

#include <array>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <type_traits>

#include "absl/base/nullability.h"
#include "absl/random/random.h"
#include "absl/status/status.h"
#include "absl/time/time.h"
#include "bedrock/clock_reading.h"
#include "bedrock/sqlite.h"
#include "bedrock/status.h"
#include "dcfs/context.h"
#include "dcfs/disk_wait.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/periodic_sync.h"
#include "dcfs/protocol_events.h"
#include "dcfs/sync_failures.h"
#include "dcfs/sync_point.h"
#include "dcfs/testonly/assert_may_wait_for_disk.h"
#include "dcfs/time_ticks.h"
#include "tools/parser_proof/cleared.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/log_ghost.h"
#include "tools/parser_proof/periodic_sync_ghost.h"

namespace dcfs {
namespace {

// The private members: an explicit instantiation may name them
// ([temp.spec.general]).
template <typename Tag, auto kMember>
struct Expose {
  friend constexpr auto MemberOf(Tag) { return kMember; }
};
struct FailuresTag {};
constexpr auto MemberOf(FailuresTag);
template struct Expose<FailuresTag, &PeriodicSync::failures_>;
struct LastGoodTag {};
constexpr auto MemberOf(LastGoodTag);
template struct Expose<LastGoodTag, &SyncFailures::last_good_>;
struct LastLineTag {};
constexpr auto MemberOf(LastLineTag);
template struct Expose<LastLineTag, &SyncFailures::last_line_>;
struct LastErrnoTag {};
constexpr auto MemberOf(LastErrnoTag);
template struct Expose<LastErrnoTag, &SyncFailures::last_errno_>;
struct FailedTag {};
constexpr auto MemberOf(FailedTag);
template struct Expose<FailedTag, &SyncFailures::last_failed_>;
struct SaidGoneTag {};
constexpr auto MemberOf(SaidGoneTag);
template struct Expose<SaidGoneTag, &PeriodicSync::said_may_be_gone_>;
struct LastSyncTag {};
constexpr auto MemberOf(LastSyncTag);
template struct Expose<LastSyncTag, &PeriodicSync::last_sync_>;
struct PointTag {};
constexpr auto MemberOf(PointTag);
template struct Expose<PointTag, &PeriodicSync::sync_point_>;
struct UnprovedTag {};
constexpr auto MemberOf(UnprovedTag);
template struct Expose<UnprovedTag, &PeriodicSync::unproved_>;
struct WasProvedTag {};
constexpr auto MemberOf(WasProvedTag);
template struct Expose<WasProvedTag, &PeriodicSync::point_was_proved_>;
struct SetTimerTag {};
constexpr auto MemberOf(SetTimerTag);
template struct Expose<SetTimerTag, &PeriodicSync::set_timer_>;
struct TimerDueTag {};
constexpr auto MemberOf(TimerDueTag);
template struct Expose<TimerDueTag, &PeriodicSync::timer_due_>;
struct TimerCameTag {};
constexpr auto MemberOf(TimerCameTag);
template struct Expose<TimerCameTag, &PeriodicSync::timer_came_>;
struct WasHeldTag {};
constexpr auto MemberOf(WasHeldTag);
template struct Expose<WasHeldTag, &PeriodicSync::was_held_>;
struct AgedTag {};
constexpr auto MemberOf(AgedTag);
template struct Expose<AgedTag, &PeriodicSync::aged_>;
struct UnderWayTag {};
constexpr auto MemberOf(UnderWayTag);
template struct Expose<UnderWayTag, &PeriodicSync::under_way_>;
struct ProvedPastTag {};
constexpr auto MemberOf(ProvedPastTag);
template struct Expose<ProvedPastTag, &PeriodicSync::proved_past_>;
struct PartTag {};
constexpr auto MemberOf(PartTag);
template struct Expose<PartTag, &SyncPoint::part_>;
struct CommittedAtTag {};
constexpr auto MemberOf(CommittedAtTag);
template struct Expose<CommittedAtTag, &SyncPoint::committed_at_>;

// What there is before the call: each a run of its own, so that crux knows
// which points there are. kBeside: one is under way, and another waits.
enum class Starts : uint8_t { kIdle, kUnderWay, kBeside, kWaiting, kProved };
constexpr Starts kStarts = Starts::STARTS;
constexpr bool kHasPoint =
    kStarts == Starts::kUnderWay || kStarts == Starts::kBeside;
constexpr bool kHasWaiting = kStarts == Starts::kBeside ||
                             kStarts == Starts::kWaiting ||
                             kStarts == Starts::kProved;
// Whether the call is a program's sync.
constexpr bool kIsAsked = ASKED;
// Whether the daemon has given a timer.
constexpr bool kHasTimer = HAS_TIMER;

enum class Line : uint8_t { kNoTime, kFailed, kMayBeGone, kUndurable, kAsked };
using enum Line;
constexpr auto kLines = std::to_array<NamedLine>({
    {.level = LogLevel::kWarning,
     .begins = "no periodic sync point, and no access time of a listing"},
    {.level = LogLevel::kWarning,
     .begins = "periodic sync of the backing filesystems failed, "},
    {.level = LogLevel::kWarning, .begins = "sync point: passed over "},
    {.level = LogLevel::kError,
     .begins = "sync point: fsync of the cache's WAL failed"},
    {.level = LogLevel::kError,
     .begins = "DCFS_IOC_SYNC: fsync of the cache's WAL failed"},
});

// A T that is never destroyed.
template <typename T>
union Storage {
  Storage() : none() {}
  Storage(const Storage &) = delete;
  Storage &operator=(const Storage &) = delete;
  Storage(Storage &&) = delete;
  Storage &operator=(Storage &&) = delete;
  ~Storage() {}
  char none;
  T value;
};

class Events : public ProtocolEvents {
 public:
  void CacheMadeDurable(Context &) override { ++g_periodic.cache_events; }
  void DaemonWorked(Context &, bool more) override {
    ++g_periodic.told_worked;
    g_periodic.told_more = more;
  }
};

// The seconds between two lines that say the same.
constexpr int64_t kMinute = 60;
// chosen: more than any date, and far from what an absl::Time saturates at.
constexpr int64_t kMostSeconds = int64_t{1} << 40;

int64_t AnySeconds(const void *absl_nonnull name) {
  auto seconds = static_cast<int64_t>(Any64(name));
  Assume(seconds >= 0 && seconds < kMostSeconds);
  return seconds;
}

// The state, in whole seconds, but for when the last point was.
struct Before {
  int64_t now = 0;
  int64_t period = 0;
  int64_t expiry = 0;
  int64_t started = 0;
  int64_t last = 0;
  int64_t last_micros = 0;
  bool succeeded = false;
  int64_t last_good = 0;
  bool warned = false;
  int64_t last_warning = 0;
  int last_errno = 0;
  bool failed = false;
  bool gone_said = false;
  bool timer_came = false;
  bool timer_set = false;
  int64_t timer_at = 0;
  int64_t timer_wanted = 0;
  // The last row that was noted for the ages, and when it was; the last there
  // is.
  uint64_t moved_seq = 0;
  int64_t moved_at = 0;
  uint64_t seq = 0;
  // The oldest row of each kind, when each was first seen as the ages were last
  // noted, and whether nothing has changed since.
  uint64_t any_seq = 0;
  uint64_t atime_seq = 0;
  int64_t any_seen = 0;
  int64_t atime_seen = 0;
  bool noted = false;
  // Whether a row is old enough, and how old one that only was read is then.
  bool old = false;
  int64_t atime_wait = 0;
  // Whether the point that goes on was one that waited for its proof; and the
  // one that waits: its rows, and when it committed.
  bool was_proved = false;
  DirtyBounds waiting;
  uint64_t committed_at = 0;
};
Before g_before;
// Whether, before the call, a row may drive a point, and the timer is set for
// no time that is soon enough.
bool g_any_row;
bool g_wants_timer;
// PeriodicSync::kNever.
constexpr int64_t kNever = std::numeric_limits<int64_t>::max();
// The clock of SyncNow.
bool g_no_clock;

absl::Time At(int64_t seconds) { return absl::FromUnixSeconds(seconds); }

// TimeTicks of the last point.
int64_t LastTicks() {
  return TimeTicks(At(g_before.last)) + g_before.last_micros;
}

// The whole seconds that have passed since.
int64_t SinceTheLast() {
  return g_before.now - g_before.last - (g_before.last_micros == 0 ? 0 : 1);
}

void AnyRows(DirtyState &dirty) {
  dirty.any = Either("any");
  dirty.atime = Either("atime");
  dirty.any_seq = Any64("any-seq");
  dirty.atime_seq = Any64("atime-seq");
  g_before.seq = Any64("seq");
  dirty.seq = g_before.seq;
  g_before.moved_seq = Any64("moved-seq");
  dirty.moved_seq = g_before.moved_seq;
  g_before.moved_at = AnySeconds("moved-at");
  dirty.moved_at = At(g_before.moved_at);
  dirty.changes = Any64("changes");
  dirty.proved_at = Any64("proved-at");
  g_periodic.old = {.mutation = Any64("old-mutation"),
                    .atime = Any64("old-atime")};
  g_before.old =
      (dirty.any_seq != 0 && dirty.any_seq <= g_periodic.old.mutation) ||
      (dirty.atime_seq != 0 && dirty.atime_seq <= g_periodic.old.atime);
}

// What the ages were last noted for, maybe by a run with another `seq`. Of the
// rows that are still the oldest, one that is old enough has waited since it
// was first seen (dcfs/dirty_ages_test.cc, ARowIsAsOldAsTheFirstPairThatHasIt).
void AnyAges(Context &ctx, PeriodicSync &sync) {
  Before &before = g_before;
  before.any_seq = ctx.dirty.any_seq;
  before.atime_seq = ctx.dirty.atime_seq;
  auto &aged = sync.*MemberOf(AgedTag());
  aged.seq = Any64("aged-seq");
  aged.any_seq = Any64("aged-any-seq");
  aged.atime_seq = Any64("aged-atime-seq");
  before.any_seen = AnySeconds("aged-any-seen");
  before.atime_seen = AnySeconds("aged-atime-seen");
  aged.any_seen = TimeTicks(At(before.any_seen));
  aged.atime_seen = TimeTicks(At(before.atime_seen));
  before.noted = aged.seq == before.seq && aged.any_seq == before.any_seq &&
                 aged.atime_seq == before.atime_seq;
  ctx.writeback.holds_times_back = Either("holds-times-back");
  int64_t half_a_day = AnySeconds("atime-expiry");
  ctx.writeback.atime_expiry = absl::Seconds(half_a_day);
  before.atime_wait =
      (ctx.writeback.holds_times_back ? half_a_day : before.expiry) +
      before.period;
  const DirtyBounds &old = g_periodic.old;
  Assume(!before.noted || before.any_seq == 0 ||
         before.any_seq > old.mutation ||
         before.now - before.any_seen >= before.expiry + before.period);
  Assume(!before.noted || before.atime_seq == 0 ||
         before.atime_seq > old.atime ||
         before.now - before.atime_seen >= before.atime_wait);
  g_periodic.ages = &ctx.dirty.ages;
  if (Either("any-seen")) {
    g_periodic.any_seen = {.known = true, .at = At(AnySeconds("any-seen-at"))};
  }
  if (Either("atime-seen")) {
    g_periodic.atime_seen = {.known = true,
                             .at = At(AnySeconds("atime-seen-at"))};
  }
}

// The points there are. (One that waited for its proof goes on alone: it was
// the one that waits, and none begins meanwhile.)
void AnyPoints(const Context &ctx, PeriodicSync &sync) {
  std::optional<SyncPoint> &waiting = sync.*MemberOf(UnprovedTag());
  if (kHasWaiting) {
    g_before.waiting = {.mutation = Any64("waiting-mutation"),
                        .atime = Any64("waiting-atime")};
    waiting.emplace(g_before.waiting);
    g_before.committed_at = Any64("committed-at");
    (*waiting.*MemberOf(CommittedAtTag())).seq = g_before.committed_at;
    sync.*MemberOf(ProvedPastTag()) = g_before.committed_at;
    auto &part = *waiting.*MemberOf(PartTag());
    part = std::remove_reference_t<decltype(part)>::kProof;
    bool proved = ctx.dirty.proved_at > g_before.committed_at;
    if (!kHasPoint) Assume(proved == (kStarts == Starts::kProved));
    g_before.was_proved = kStarts == Starts::kProved;
  }
  if (kHasPoint) {
    std::optional<SyncPoint> &point = sync.*MemberOf(PointTag());
    sync.*MemberOf(UnderWayTag()) = true;
    point.emplace(DirtyBounds{.mutation = Any64("tried-mutation"),
                              .atime = Any64("tried-atime")},
                  kHasWaiting && Either("knows-it"));
    if (!kHasWaiting) g_before.was_proved = Either("was-proved");
    sync.*MemberOf(WasProvedTag()) = g_before.was_proved;
  }
}

// A timer for no later is soon enough for any row, one made now among them.
int64_t SoonEnough() {
  return g_before.now + g_before.expiry + g_before.period +
         absl::ToInt64Seconds(WritebackSettings::kAfterTheKernel);
}

void AnyState(Context &ctx, PeriodicSync &sync) {
  Before &before = g_before;
  ctx.writeback.period = absl::Seconds(before.period);
  ctx.writeback.expiry = absl::Seconds(before.expiry);
  AnyRows(ctx.dirty);
  AnyAges(ctx, sync);
  g_periodic.committed = Either("committed");
  before.last = AnySeconds("last");
  before.last_micros = static_cast<int64_t>(Any64("last-micros"));
  // (A little more than the microseconds of a second: as TimeTicks has room.)
  Assume(before.last_micros >= 0 && before.last_micros < kTicksPerSecond);
  sync.*MemberOf(LastSyncTag()) = LastTicks();
  before.succeeded = Either("succeeded");
  before.last_good = AnySeconds("last-good");
  SyncFailures &failures = sync.*MemberOf(FailuresTag());
  if (before.succeeded) {
    failures.*MemberOf(LastGoodTag()) = At(before.last_good);
  }
  before.warned = Either("warned");
  before.last_warning = AnySeconds("last-warning");
  before.last_errno = static_cast<int>(Any32("last-errno"));
  if (before.warned) {
    failures.*MemberOf(LastLineTag()) = At(before.last_warning);
    failures.*MemberOf(LastErrnoTag()) = before.last_errno;
  } else {
    before.last_errno = 0;
  }
  before.failed = Either("failed");
  failures.*MemberOf(FailedTag()) = before.failed;
  before.gone_said = Either("gone-said");
  if (before.gone_said) (sync.*MemberOf(SaidGoneTag())).insert(kGoneObject);
  before.timer_wanted = AnySeconds("timer-wanted");
  g_periodic.timer_due = At(before.timer_wanted);
  before.timer_came = Either("timer-came");
  sync.*MemberOf(TimerCameTag()) = before.timer_came;
  before.timer_set = Either("timer-set");
  before.timer_at = AnySeconds("timer-at");
  if (before.timer_set) {
    sync.*MemberOf(TimerDueTag()) = TimeTicks(At(before.timer_at));
  }
  sync.*MemberOf(WasHeldTag()) = Either("was-held");
  g_periodic.was_held = &(sync.*MemberOf(WasHeldTag()));
  g_any_row = ctx.dirty.any_seq != 0 || ctx.dirty.atime_seq != 0;
  g_wants_timer = kHasTimer && before.period != 0 &&
                  (ctx.dirty.any || ctx.dirty.atime) &&
                  (!before.timer_set || before.timer_at > SoonEnough());
  AnyPoints(ctx, sync);
}

// The line of a failure `status` (0: none), if the rule lets it through.
void CheckFailureLine(uintptr_t status) {
  const Before &before = g_before;
  const WrittenLine &line = LineOf(kFailed);
  int error =
      status == 0
          ? 0
          : StatusToErrno(*reinterpret_cast<const absl::Status *>(&status));
  bool repeat = before.failed && error == before.last_errno;
  bool a_minute_ago = !before.warned || before.now < before.last_warning ||
                      before.now - before.last_warning >= kMinute;
  bool said = status != 0 && (!repeat || a_minute_ago);
  Check(line.times == (said ? 1 : 0), "failure-not-said");
  if (!said) return;
  Check(line.status == status, "line-of-another-failure");
  Check(g_periodic.kept_said == 1 && g_periodic.since_said == 1, "half-a-line");
  Check(g_periodic.said_uncounted == g_periodic.rows_uncounted,
        "uncounted-rows-not-said");
  Check(g_periodic.rows_uncounted || g_periodic.rows_said == g_periodic.rows,
        "another-count-said");
  Check(g_periodic.since_a_success == before.succeeded, "since-not-said");
  int64_t since = before.succeeded ? before.last_good : before.started;
  Check(g_periodic.age_said == absl::Seconds(before.now - since),
        "another-age-said");
}

void CheckDurableLine(Line line, bool said) {
  Check(LineOf(line).times == (said ? 1 : 0), "undurable-not-said");
  Check(!said || LineOf(line).status == g_periodic.undurable,
        "line-of-another-failure");
}

// What the next failure's line goes by.
void CheckMemory(const PeriodicSync &sync, bool ran, uintptr_t failed) {
  const Before &before = g_before;
  const SyncFailures &failures = sync.*MemberOf(FailuresTag());
  const std::optional<absl::Time> &good = failures.*MemberOf(LastGoodTag());
  bool now_good = ran && failed == 0;
  Check(good.has_value() == (now_good || before.succeeded), "a-success");
  Check(!good.has_value() ||
            *good == At(now_good ? before.now : before.last_good),
        "the-last-success");
  Check(failures.*MemberOf(FailedTag()) == (ran ? failed != 0 : before.failed),
        "a-failure");
  bool said = LineOf(kFailed).times > 0;
  Check(said || (failures.*MemberOf(LastErrnoTag()) == before.last_errno &&
                 failures.*MemberOf(LastLineTag()) ==
                     (before.warned ? At(before.last_warning)
                                    : absl::InfinitePast())),
        "the-last-line");
  if (!said || failed == 0) return;
  Check(failures.*MemberOf(LastLineTag()) == At(before.now), "the-last-line");
  Check(failures.*MemberOf(LastErrnoTag()) ==
            StatusToErrno(*reinterpret_cast<const absl::Status *>(&failed)),
        "the-last-lines-errno");
}

// The cache's durable point: whether there was one, after all else.
void CheckDurable(bool wanted) {
  bool failed = g_periodic.undurable != 0;
  Check(g_periodic.durable_points <= (wanted ? 1 : 0), "a-durable-point");
  Check(g_periodic.durable_points == 1 || !wanted || failed,
        "no-durable-point");
  Check(!wanted || failed || !g_periodic.committed, "commits-not-durable");
  Check(g_periodic.durable_points == 0 || g_periodic.failure_asked,
        "durable-though-refused");
  Check(g_periodic.cache_events == g_periodic.wal_syncs, "event");
  Check(g_periodic.durable_at == 0 ||
            (g_periodic.durable_at > g_periodic.begun_at &&
             g_periodic.durable_at > g_periodic.stepped_at &&
             g_periodic.durable_at > g_periodic.counted_at),
        "durable-before-the-end");
}

// Whether a point begins.
bool Begins(bool under_way) {
  const Before &before = g_before;
  if (under_way) return false;
  if (before.period == 0) {
    return !before.timer_came && before.old && SinceTheLast() >= before.expiry;
  }
  if (before.timer_came) return before.old;
  return SinceTheLast() >= before.period;
}

void CheckCounted(bool ended, bool changed) {
  CountedBy how = CountedBy::kNothing;
  if (ended && g_before.was_proved) {
    how = CountedBy::kCleared;
  } else if (ended && g_periodic.step_failed == 0 && g_periodic.some_wait) {
    how = CountedBy::kDriving;
  } else if (ended) {
    how = CountedBy::kUntried;
  }
  Check(g_periodic.counted_by == how ||
            (g_periodic.counted_by == CountedBy::kNothing &&
             how == CountedBy::kDriving && g_periodic.uncounted != 0),
        "counted-otherwise");
  Check(g_periodic.noted_at == 0 || g_periodic.noted_at > g_periodic.counted_at,
        "change-noted-too-early");
  bool counted = ended && !g_before.was_proved && g_periodic.uncounted == 0;
  Check((g_periodic.noted_at != 0) == (counted && changed), "change-not-noted");
}

// `drives`: whether a row drives a point after the call.
void CheckTimer(const PeriodicSync &sync, bool more, bool drives) {
  const Before &before = g_before;
  int64_t due = sync.*MemberOf(TimerDueTag());
  bool wanted = !more && kHasTimer && before.period != 0 && drives;
  bool stands = before.timer_set && (before.timer_at <= SoonEnough() ||
                                     before.timer_at <= before.timer_wanted);
  bool set = wanted && !stands;
  Check(g_periodic.timers_set == (set ? 1 : 0), "timer");
  Check(!set || g_periodic.timer_after ==
                    absl::Seconds(before.timer_wanted - before.now),
        "timer-for-another-time");
  int64_t was = before.timer_set ? TimeTicks(At(before.timer_at)) : kNever;
  Check(due == (set ? TimeTicks(At(before.timer_wanted)) : was), "timer-kept");
}

constexpr bool kUnderWayBefore = kHasPoint || kStarts == Starts::kProved;

// Whether the lock of the steps may be taken: if there may be something to do,
// and never for an answer that nothing follows.
bool MayLock() {
  const Before &before = g_before;
  if (kUnderWayBefore || before.timer_came) return true;
  if (before.period == 0) {
    if (!g_any_row) return false;
    if (!before.noted) return true;
    bool any_waited =
        before.any_seq != 0 && before.now - before.any_seen >= before.expiry;
    bool atime_waited = before.atime_seq != 0 &&
                        before.now - before.atime_seen >= before.atime_wait;
    return SinceTheLast() >= before.expiry && (any_waited || atime_waited);
  }
  return SinceTheLast() >= before.period || g_wants_timer;
}

// What a look without the lock goes by while the kernel has no period: the rows
// that were the oldest as their ages were noted.
void CheckAges(const PeriodicSync &sync) {
  if (!g_periodic.aged || g_before.period != 0) return;
  auto ticks = [](const FirstSeenAt &seen) {
    return TimeTicks(seen.known ? seen.at : absl::UnixEpoch());
  };
  const auto &aged = sync.*MemberOf(AgedTag());
  Check(aged.seq == g_before.seq && aged.any_seq == g_before.any_seq &&
            aged.atime_seq == g_before.atime_seq &&
            aged.any_seen == ticks(g_periodic.any_seen) &&
            aged.atime_seen == ticks(g_periodic.atime_seen),
        "ages-not-shown");
}

// What a call of RunDueSyncPoint was, and what it should have done.
struct Call {
  bool no_time = false;
  // Whether nothing was to be done: for that, or as another takes a step.
  bool left_alone = false;
  // What it answered, and whether the point goes on.
  bool answer = false;
  bool more = false;
  bool begins = false;
  bool steps = false;
  // Whether it ended a point, and with which failure (0: none).
  bool ended = false;
  uintptr_t failed = 0;
};

Call RunOnce(Context &ctx, PeriodicSync &sync) {
  AssertMayWaitForDisk();
  Request state;
  Call call = {.no_time = Either("no-time")};
  ClockReading now = ClockReading(At(g_before.now));
  if (call.no_time) now = ClockReading::Failed(EPERM);
  call.answer =
      sync.RunDueSyncPoint(state, now, DiskRef<void()>([&ctx] {
                             ++g_periodic.begins;
                             g_periodic.begun_at = ++g_periodic.events;
                             // (It may write the access times of
                             // listings, in rows younger than any.)
                             if (Either("begin-commits")) {
                               g_periodic.committed = true;
                               DirtyState &dirty = ctx.dirty;
                               dirty.seq = Any64("seq-as-one-begins");
                               dirty.atime = true;
                               if (dirty.atime_seq == 0) {
                                 dirty.atime_seq = dirty.seq;
                               }
                               Assume(dirty.seq > g_periodic.old.atime);
                             }
                           }));
  call.left_alone = call.no_time || g_periodic.another_steps;
  call.begins = !call.left_alone && Begins(kUnderWayBefore);
  call.steps =
      (!call.left_alone && kUnderWayBefore) || (call.begins && g_before.old);
  call.more = call.steps && g_periodic.more;
  call.ended = call.steps && !call.more;
  call.failed = g_periodic.step_failed;
  if (call.failed == 0) call.failed = g_periodic.uncounted;
  if (call.failed == 0) call.failed = g_periodic.object_failed;
  return call;
}

// The point that began tries the rows that are old enough, and knows of the
// one that waits for its proof.
void CheckBegunPoint(const SyncPoint *absl_nullable waiting) {
  Check(g_periodic.tried.mutation == g_periodic.old.mutation &&
            g_periodic.tried.atime == g_periodic.old.atime,
        "point-of-other-rows");
  Check(g_periodic.knew == waiting && g_periodic.beside == (waiting != nullptr),
        "unproved-one-not-known");
}

void CheckSteps(const PeriodicSync &sync, const Call &call) {
  Check(g_periodic.begins == (call.begins ? 1 : 0), "begins");
  Check(g_periodic.steps == (call.steps ? 1 : 0), "steps");
  Check(g_periodic.begun_at == 0 || !call.steps ||
            g_periodic.begun_at < g_periodic.stepped_at,
        "step-before-the-beginning");
  Check(call.answer == (call.more || g_periodic.another_asked), "more");
  Check(g_periodic.told_worked == (call.no_time ? 0 : 1) &&
            g_periodic.told_more == call.answer,
        "the-daemon-not-told");
  Check(sync.*MemberOf(LastSyncTag()) ==
            (call.begins ? TimeTicks(At(g_before.now)) : LastTicks()),
        "last-sync");
  if (call.steps && call.begins) {
    CheckBegunPoint(kHasWaiting ? &*(sync.*MemberOf(UnprovedTag())) : nullptr);
  }
  Check((sync.*MemberOf(PointTag())).has_value() ==
            (call.more || (call.left_alone && kHasPoint)),
        "point-kept");
}

// The point that waits for its proof: the one that did, or the one that ended.
void CheckWaiting(const PeriodicSync &sync, const Call &call) {
  const std::optional<SyncPoint> &waiting = sync.*MemberOf(UnprovedTag());
  bool stays = kHasWaiting && (kStarts != Starts::kProved || call.left_alone);
  bool comes = call.ended && g_periodic.awaits_proof;
  Check(waiting.has_value() == (stays || comes), "waiting-point-kept");
  if (!waiting.has_value()) return;
  const DirtyBounds &rows = comes ? g_periodic.tried : g_before.waiting;
  uint64_t at = comes ? g_periodic.committed_at : g_before.committed_at;
  Check(waiting->AwaitsProof() && waiting->Tried().mutation == rows.mutation &&
            waiting->Tried().atime == rows.atime &&
            (*waiting.*MemberOf(CommittedAtTag())).seq == at,
        "another-point-waits");
}

// What the next call goes by, besides the points and the lines.
void CheckNoted(const DirtyState &dirty, const PeriodicSync &sync,
                const Call &call) {
  const Before &before = g_before;
  bool proved = call.left_alone ? kHasPoint : call.more;
  Check(sync.*MemberOf(WasProvedTag()) == (proved && before.was_proved),
        "proof-noted");
  Check(sync.*MemberOf(TimerCameTag()) ==
            (before.timer_came && (call.left_alone || kUnderWayBefore)),
        "timer-came-noted");
  bool moved = !call.no_time && before.moved_seq != before.seq;
  Check(dirty.moved_seq == (moved ? before.seq : before.moved_seq) &&
            dirty.moved_at == At(moved ? before.now : before.moved_at),
        "last-row-noted");
  Check((sync.*MemberOf(SaidGoneTag())).contains(kGoneObject) ==
            (before.gone_said || (call.ended && g_periodic.met > 0)),
        "gone-one-noted");
}

// The lines that are not of a failure.
void CheckOtherLines(const Call &call) {
  Check(LineOf(kNoTime).times == (call.no_time && g_periodic.logs_now ? 1 : 0),
        "no-time-not-said");
  Check(!call.no_time || g_periodic.log_every == kMinute, "not-once-a-minute");
  bool gone = call.ended && g_periodic.met > 0 && !g_before.gone_said;
  const WrittenLine &line = LineOf(kMayBeGone);
  Check(line.times == (gone ? 1 : 0), "gone-not-said");
  Check(!gone || (line.number == 1 && line.last_number == kGoneObject),
        "another-object-gone");
  Check(LineOf(kAsked).times == 0 && g_log.others == 0, "another-line");
}

// The lock of the steps, and what a look without it goes by next.
void CheckLock(const PeriodicSync &sync) {
  Check(!g_periodic.tried_to_step || MayLock(), "a-lock-for-nothing");
  Check(!g_periodic.another_steps || sync.*MemberOf(WasHeldTag()), "not-heard");
  const std::optional<SyncPoint> &waiting = sync.*MemberOf(UnprovedTag());
  Check(
      sync.*MemberOf(UnderWayTag()) == (sync.*MemberOf(PointTag())).has_value(),
      "a-point-not-shown");
  Check(sync.*MemberOf(ProvedPastTag()) ==
            (waiting.has_value() ? (*waiting.*MemberOf(CommittedAtTag())).seq
                                 : std::numeric_limits<uint64_t>::max()),
        "a-proof-not-shown");
}

void ProvePoint(Context &ctx, PeriodicSync &sync) {
  Call call = RunOnce(ctx, sync);
  CheckSteps(sync, call);
  CheckWaiting(sync, call);
  CheckNoted(ctx.dirty, sync, call);
  bool was_proved = kUnderWayBefore && g_before.was_proved;
  bool durable = (call.begins && !call.steps) || (call.ended && !was_proved);
  CheckDurable(durable);
  CheckDurableLine(kUndurable, durable && g_periodic.undurable != 0);
  CheckFailureLine(call.ended ? call.failed : 0);
  CheckMemory(sync, call.ended, call.failed);
  CheckOtherLines(call);
  CheckCounted(call.ended, g_periodic.changed);
  CheckTimer(sync, call.more || call.left_alone,
             ctx.dirty.any || ctx.dirty.atime);
  CheckLock(sync);
  CheckAges(sync);
#ifdef VACUITY_ACCEPT
  if (call.ended && call.failed == 0 && LineOf(kMayBeGone).times == 1) {
    Check(false, "vacuity-accept");
  }
#endif
#ifdef VACUITY_REFUSE
  if (LineOf(kFailed).times == 1) Check(false, "vacuity-refuse");
#endif
}

// The points, the timer and the rows' ages are left as they were.
void CheckLeftAlone(const DirtyState &dirty, const PeriodicSync &sync) {
  Call none = {.no_time = true, .left_alone = true};
  Check((sync.*MemberOf(PointTag())).has_value() == kHasPoint, "point-kept");
  CheckWaiting(sync, none);
  CheckNoted(dirty, sync, none);
  CheckTimer(sync, /*more=*/true, /*drives=*/false);
}

void ProveAsked(Request &request, const DirtyState &dirty, PeriodicSync &sync) {
  AssertMayWaitForDisk();
  g_no_clock = Either("no-clock");
  absl::Status answer = sync.SyncNow(request);
  uintptr_t failed = g_periodic.step_failed;
  bool ran = !g_no_clock;
  Check(g_periodic.syncs == (ran ? 1 : 0), "synced");
  Check(g_periodic.begins == 0 && g_periodic.steps == 0, "a-point-begins");
  Check(sync.*MemberOf(LastSyncTag()) == LastTicks(), "last-sync");
  bool durable = ran && failed == 0;
  CheckDurable(durable);
  uintptr_t told = failed != 0 ? failed : g_periodic.undurable;
  if (ran) Check(answer.ok() == (told == 0), "answer");
  if (ran && told != 0) {
    Check(StatusToErrno(answer) ==
              StatusToErrno(*reinterpret_cast<const absl::Status *>(&told)),
          "another-errno");
  }
  Check(ran || !answer.ok(), "answer-without-a-clock");
  CheckDurableLine(kAsked, durable && g_periodic.undurable != 0);
  CheckFailureLine(failed);
  CheckMemory(sync, ran, failed);
  Check(LineOf(kNoTime).times == 0 && LineOf(kMayBeGone).times == 0 &&
            LineOf(kUndurable).times == 0 && g_log.others == 0,
        "another-line");
  CheckLeftAlone(dirty, sync);
#ifdef VACUITY_ACCEPT
  if (answer.ok()) Check(false, "vacuity-accept");
#endif
#ifdef VACUITY_REFUSE
  if (LineOf(kFailed).times == 1) Check(false, "vacuity-refuse");
#endif
}

// The first period counts from the start, and a timer that came is noted and no
// longer set.
void CheckStart(PeriodicSync &sync) {
  Check(sync.*MemberOf(LastSyncTag()) == TimeTicks(At(g_before.started)),
        "first-period");
  sync.*MemberOf(TimerDueTag()) = 0;
  sync.OnSyncTimer();
  Check(
      sync.*MemberOf(TimerCameTag()) && sync.*MemberOf(TimerDueTag()) == kNever,
      "timer-came");
}

void Prove() {
  Request state;
  g_log = {.named = kLines};
  Storage<sqlite3::Connection> db;
  Storage<std::remove_reference_t<decltype(Context::mounts)>> mounts;
  Storage<absl::BitGen> numbers;
  Events events;
  Storage<Context> ctx;
  // In place: a move would read what the map of another leaves unset.
  new (Cleared(ctx.value))
      Context{.db = db.value, .mounts = mounts.value, .rng = numbers.value};
  ctx.value.events = &events;
  // (Made anew: crux does not get through the end of the one that is there.)
  new (&ctx.value.now) decltype(Context::now)([]() -> ClockReading {
    if (g_no_clock) return ClockReading::Failed(EPERM);
    return At(g_before.now);
  });
  g_before.now = AnySeconds("now");
  g_periodic.now = At(g_before.now);
  g_before.period = AnySeconds("period");
  g_before.expiry = AnySeconds("expiry");
  g_before.started = AnySeconds("started");
  Storage<PeriodicSync> sync;
  std::construct_at(Cleared(sync.value), ctx.value, At(g_before.started));
  if (kHasTimer) {
    // (In place too: crux does not get through the end of an empty one.)
    using SetTimer =
        std::remove_reference_t<decltype(sync.value.*MemberOf(SetTimerTag()))>;
    new (&(sync.value.*MemberOf(SetTimerTag())))
        SetTimer([](absl::Duration after) {
          ++g_periodic.timers_set;
          g_periodic.timer_after = after;
        });
  }
  CheckStart(sync.value);
  AnyState(ctx.value, sync.value);
  if (kIsAsked) {
    ProveAsked(state, ctx.value.dirty, sync.value);
  } else {
    ProvePoint(ctx.value, sync.value);
  }
}

}  // namespace
}  // namespace dcfs

int main() {
  dcfs::Prove();
  return 0;
}
