// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Which access time a read stamps (DueAtime, dcfs/metadata_cache.cc, as it is),
// for crux-llvm.

// Proved, for any times of the object and any time of the clock since 1970:
// - A time is due by strictatime always, and by relatime if the access time is
//   not after the modify or the change time, or is a day old or more, as the
//   kernel has it (fs/inode.c:relatime_need_update, Linux v6.18). Seconds and
//   nanoseconds are compared as they are, also where the nanoseconds are a
//   second or more.
//   One case differs: an access time more than 2^63 - 1 seconds before the
//   clock. The kernel's subtraction wraps there and finds it less than a day
//   old; dcfs, and the proof, find it a day old. It matters only if the modify
//   and the change time are earlier still.
// - It is the time that the caller gave, but where the change time is later
//   than that: then it is that of the fine clock, which also says how old the
//   access time is.
// - The fine clock is read then alone, and once. Its error is the answer.

// Not covered: noatime, which no caller asks with, and whether the source of
// the times gives the ones that the kernel would compare.

#include <cstdint>
#include <ctime>
#include <optional>
#include <utility>

#include "absl/base/nullability.h"
#include "absl/status/statusor.h"
#include "absl/time/time.h"
#include "absl/types/optional_ref.h"
#include "bedrock/clock_reading.h"
#include "bedrock/status.h"
#include "dcfs/context.h"
#include "dcfs/metadata_cache.h"
#include "tools/parser_proof/cleared.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/xattr_context.h"

namespace dcfs {
namespace {

constexpr int64_t kSecond = 1'000'000'000;
constexpr int64_t kDay = 86'400;

// A time of a file: what the file system says, whatever it is.
struct timespec AnyFileTime(const void *absl_nonnull seconds,
                            const void *absl_nonnull nanoseconds) {
  return {.tv_sec = static_cast<time_t>(Any64(seconds)),
          .tv_nsec = Any32(nanoseconds)};
}

struct timespec AnyClockTime(const void *absl_nonnull seconds,
                             const void *absl_nonnull nanoseconds) {
  struct timespec time = {.tv_sec = static_cast<time_t>(Any64(seconds)),
                          .tv_nsec = Any32(nanoseconds)};
  Assume(time.tv_sec >= 0 && time.tv_nsec < kSecond);
  return time;
}

bool Before(const struct timespec &a, const struct timespec &b) {
  return std::pair(a.tv_sec, a.tv_nsec) < std::pair(b.tv_sec, b.tv_nsec);
}

bool IsDue(AtimePolicy policy, const RawTimes &times,
           const struct timespec &now) {
  if (policy == AtimePolicy::kStrict) return true;
  bool newer =
      Before(times.mtime, times.atime) && Before(times.ctime, times.atime);
  __int128 age = static_cast<__int128>(now.tv_sec) - times.atime.tv_sec;
  return !newer || age >= kDay;
}

struct FineClock {
  struct timespec time = {};
  int error = 0;
  int reads = 0;
};
FineClock g_fine;

ClockReading ReadFineClock() {
  ++g_fine.reads;
  if (g_fine.error != 0) return ClockReading::Failed(g_fine.error);
  return absl::TimeFromTimespec(g_fine.time);
}

// Whether `stamp` is the time of the `clock` if one is due, and none if not.
void CheckStamp(absl::optional_ref<const struct timespec> stamp, bool due,
                const struct timespec &clock) {
  Check(stamp.has_value() == due, "due");
  if (!stamp.has_value()) return;
  Check(stamp->tv_sec == clock.tv_sec && stamp->tv_nsec == clock.tv_nsec,
        "stamp");
#ifdef VACUITY_ACCEPT
  Check(g_fine.reads == 0, "vacuity-accept");
#endif
}

void Prove() {
  RawTimes times = {.atime = AnyFileTime("atime", "atime-ns"),
                    .mtime = AnyFileTime("mtime", "mtime-ns"),
                    .ctime = AnyFileTime("ctime", "ctime-ns")};
  struct timespec now = AnyClockTime("now", "now-ns");
  constexpr uint32_t kMaxErrno = 4095;
  g_fine = {.time = AnyClockTime("fine", "fine-ns"),
            .error = static_cast<int>(Any32UpTo("fine-error", kMaxErrno))};
  AtimePolicy policy =
      Either("strict") ? AtimePolicy::kStrict : AtimePolicy::kRelative;
  // Of the Context what DueAtime looks at.
  Storage<Context> storage;
  Context &ctx = *Cleared(storage.value);
  ctx.atime = policy;
  new (&ctx.fine_now) decltype(ctx.fine_now)(ReadFineClock);

  absl::StatusOr<std::optional<struct timespec>> due =
      DueAtime(ctx, times, now);

  bool fine = Before(now, times.ctime);
  Check(g_fine.reads == (fine ? 1 : 0), "fine-clock-read");
  int error = fine ? g_fine.error : 0;
  Check(CarriedErrno(due.status()) == error, "fine-clock-error");
#ifdef VACUITY_REFUSE
  Check(due.ok(), "vacuity-refuse");
#endif
  const struct timespec &clock = fine ? g_fine.time : now;
  if (due.ok()) CheckStamp(*due, IsDue(policy, times, clock), clock);
}

}  // namespace
}  // namespace dcfs

int main() {
  dcfs::Prove();
  return 0;
}
