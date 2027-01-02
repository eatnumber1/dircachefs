// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The lines that dcfs logs at most once a minute, or once
// (dcfs/dir_cache_fs.cc: LogBadTimes, LogUnread, LogUncachedReply;
// dcfs/backing.cc: WarnUncached, AnswerUnrecorded, NoteIfRootIsRefused;
// dcfs/passthrough_registrar.cc: Register), for crux-llvm, over the stubs of
// the log (log_ghost_stubs.cc) and of the registration (open_stubs.cc).
//
// Proved, for one call of any of them in any state that earlier calls may have
// left, and so for any calls in any order:
// - a time that is no time, a reply from what could not be recorded, and an
//   attribute that could not be read before a write, share one limit: a line
//   comes if none came in the last minute, or if the clock cannot be read, or
//   if it was set back; an attribute that could not be read again has a limit
//   of its own, and neither holds the other back;
// - a time that is no time is told once for an inode of which the kernel holds
//   a lookup, and one that the limit held back is not taken for told;
// - a line has the level, the inode and the failure of its call, there is one,
//   and no other line; a time that is no time has no failure, and a reply from
//   what could not be recorded says no inode;
// - of what could not be recorded a row that is gone is no failure of the
//   cache, and of what could not be read again a stale inode none of the
//   backing file system: no line;
// - that the server refuses root is an ERROR, with the export's option that
//   mends it, told once, and only where the server checks who asks;
// - the kernel's refusal of passthrough for the whole connection (EPERM) is
//   told once, and no file is registered after it; its refusals of single files
//   are told once, and the next file is asked for all the same;
// - that dcfs may hold no descriptor on a written file is told as it starts.
//
// Not covered:
// - that the requests call these (the harnesses of the requests), and that the
//   last FORGET lets an inode be told of again (harness_forget.cc);
// - a fraction of a second in the clock;
// - what the lines say after their beginning.

#include <asm-generic/errno.h>

#include <array>
#include <atomic>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <optional>

#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/time/time.h"
#include "bedrock/clock_reading.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"
#include "dcfs/backing.h"
#include "dcfs/context.h"
#include "dcfs/dir_cache_fs.h"
#include "dcfs/metadata_cache.h"
#include "dcfs/passthrough_registrar.h"
#include "dcfs/time_ticks.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/log_ghost.h"
#include "tools/parser_proof/open_file_state.h"
#include "tools/parser_proof/open_ghost.h"
#include "tools/parser_proof/proof_only/raw_answer.h"

namespace dcfs {

namespace {
struct BadTimesTag {};
struct UnreadTag {};
struct UncachedReplyTag {};
struct OffTag {};
struct ToldTag {};
}  // namespace
constexpr auto MemberOf(BadTimesTag);
template struct Expose<BadTimesTag, &DirCacheFS::LogBadTimes>;
constexpr auto MemberOf(UnreadTag);
template struct Expose<UnreadTag, &DirCacheFS::LogUnread>;
constexpr auto MemberOf(UncachedReplyTag);
template struct Expose<UncachedReplyTag, &DirCacheFS::LogUncachedReply>;
constexpr auto MemberOf(OffTag);
template struct Expose<OffTag, &PassthroughRegistrar::off_>;
constexpr auto MemberOf(ToldTag);
template struct Expose<ToldTag, &PassthroughRegistrar::told_file_refused_>;

namespace {

enum class Line : uint8_t {
  kBadTimes,
  kUnread,
  kUncompared,
  kUncachedReply,
  kUnrecorded,
  kRootRefused,
  kOff,
  kFileRefused,
  kNoneHeld,
};
using enum Line;
constexpr auto kNamed = std::to_array<NamedLine>({
    {.level = LogLevel::kWarning,
     .begins = "inode ",
     .says = ": the backing reports a time that is no time"},
    {.level = LogLevel::kWarning,
     .begins = "inode ",
     .says = ": its attributes could not be read again"},
    {.level = LogLevel::kWarning, .begins = "inode ", .says = "what"},
    {.level = LogLevel::kError, .begins = ": the backing change happened"},
    {.level = LogLevel::kError,
     .begins = "inode ",
     .says = ": answered with the "},
    {.level = LogLevel::kError,
     .begins = "the NFS server refuses root what dcfs has to do as root: "
               "export SOURCE with no_root_squash"},
    {.level = LogLevel::kInfo,
     .begins = "the kernel left FUSE passthrough off for this connection"},
    {.level = LogLevel::kInfo,
     .begins = "the kernel refused passthrough for a backing file"},
    {.level = LogLevel::kWarning,
     .begins = "holding no descriptors on written files"},
});

// The clock, in whole seconds, and whether it can be read.
int64_t g_seconds;
bool g_no_clock;

// chosen: more than any date, and far from what an absl::Time saturates at.
constexpr int64_t kMostSeconds = int64_t{1} << 40;

int64_t AnySecond(const void *absl_nonnull name) {
  auto second = static_cast<int64_t>(Any64(name));
  Assume(second >= 0 && second < kMostSeconds);
  return second;
}

// TimeTicks of a whole second.
int64_t Ticks(int64_t second) { return second * kTicksPerSecond; }

// When a limit's last line was, if there was one.
struct Last {
  bool any = false;
  int64_t second = 0;
};
Last SetLast(std::atomic<int64_t> &last, const void *absl_nonnull any,
             const void *absl_nonnull name) {
  Last was = {.any = Either(any), .second = AnySecond(name)};
  last = was.any ? Ticks(was.second) : Context::kNoWarningYet;
  return was;
}

// The seconds between two lines under one limit.
constexpr int64_t kMinute = 60;

// Whether the limit lets a line through now.
bool May(const Last &last) {
  return g_no_clock || !last.any || g_seconds < last.second ||
         g_seconds - last.second >= kMinute;
}

// Each limit's last line is as it was, but for that of a line that came now.
void CheckLast(int64_t now, const Last &was, bool came,
               const void *absl_nonnull check) {
  int64_t before = was.any ? Ticks(was.second) : Context::kNoWarningYet;
  Check(now == (came ? Ticks(g_seconds) : before), check);
}

// `line` came once if `came`, and none else.
void CheckLines(Line line, bool came) {
  for (size_t at = 0; at < kNamed.size(); ++at) {
    bool this_one = at == static_cast<size_t>(line) && came;
    Check(g_log.lines[at].times == (this_one ? 1 : 0), "lines");
  }
  Check(g_log.others == 0, "another-line");
}

absl::Status AnyFailure() {
  if (Either("no-failure")) return absl::OkStatus();
  return Either("row-gone") ? absl::Status(absl::StatusCode::kNotFound, "")
                            : AnyErrno();
}

void CheckAcceptIsReached([[maybe_unused]] bool came,
                          [[maybe_unused]] const Last &uncached,
                          [[maybe_unused]] const Last &unread) {
#ifdef VACUITY_ACCEPT
  Check(!came || !uncached.any || !unread.any, "vacuity-accept");
#endif
}

// The lines under the two limits.
void ProveLimited(World &world) {
  DirCacheFS &fs = world.fs();
  Context &ctx = world.ctx();
  g_seconds = AnySecond("now");
  g_no_clock = Either("no-clock");
  Last uncached = SetLast(ctx.last_uncached_warning, "a-line", "line-at");
  Last unread = SetLast(ctx.last_unread_warning, "an-unread", "unread-at");
  bool counted = Either("looked-up");
  if (counted) LookupCounts(fs).emplace(kId, 1);
  auto &warned = BadTimeWarned(fs);
  bool told = Either("told");
  if (told) warned.insert(kId);
  absl::Status failed = AnyFailure();
  bool lost = !failed.ok() && !absl::IsNotFound(failed);

  uint32_t which = Any32("which");
  Assume(which <= static_cast<size_t>(kUnrecorded));
  auto line = static_cast<Line>(which);
  bool wanted = false;
  switch (line) {
    case kBadTimes: {
      ReplyAttr reply;
      bool bad = Either("bad-times");
      if (bad) reply.raw_times.emplace();
      (fs.*MemberOf(BadTimesTag()))(kId, reply);
      wanted = bad && !told;
      break;
    }
    case kUnread:
      (fs.*MemberOf(UnreadTag()))(kId, failed);
      wanted = CarriedErrno(failed) != ESTALE;
      break;
    case kUncompared:
      WarnUncached(ctx, kId, failed, "what");
      wanted = !failed.ok();
      break;
    case kUncachedReply:
      (fs.*MemberOf(UncachedReplyTag()))("reply", failed);
      wanted = lost;
      break;
    case kUnrecorded:
      AnswerUnrecorded(ctx, kId, "attributes", failed);
      wanted = lost;
      break;
    case kRootRefused:
    case kOff:
    case kFileRefused:
    case kNoneHeld:
      break;
  }
  bool came = wanted && May(line == kUnread ? unread : uncached);
  CheckLines(line, came);
  CheckLast(ctx.last_uncached_warning, uncached,
            came && line != kUnread && !g_no_clock, "last-line");
  CheckLast(ctx.last_unread_warning, unread,
            came && line == kUnread && !g_no_clock, "last-unread");
  Check(
      warned.contains(kId) == (told || (came && line == kBadTimes && counted)),
      "told-of");
  const WrittenLine &written = LineOf(line);
  Check(!came || line == kUncachedReply || written.number == kId, "inode");
  Check(!came || line == kBadTimes || written.status == Inlined(failed),
        "failure");
  CheckAcceptIsReached(came, uncached, unread);
}

void ProveRoot(World &world) {
  Context &ctx = world.ctx();
  bool checks = Either("checks-the-requester");
  bool said = Either("said");
  ctx.filesystem.checks_the_requester = checks;
  ctx.said_root_is_refused = said;
  absl::Status failed = AnyFailure();
  NoteIfRootIsRefused(ctx, failed);
  bool came = checks && !said && StatusToErrno(failed) == EACCES;
  CheckLines(kRootRefused, came);
  Check(ctx.said_root_is_refused == (said || came), "said");
}

void ProvePassthrough(World &world) {
  PassthroughRegistrar registrar;
  registrar.set_device(world.device());
  FileDescriptor fd = NewDescriptor(world.ctx());
  bool off = Either("off");
  bool told = Either("told-of-a-file");
  registrar.*MemberOf(OffTag()) = off;
  registrar.*MemberOf(ToldTag()) = told;
  g_open.kernel.registered = false;
  g_open.not_registered = 0;
  g_open.registrations = 0;
  g_log = {.named = kNamed};
  std::optional<BackingId> id = registrar.Register(fd);
  Check(g_open.registrations == (off ? 0 : 1), "asked-for-again");
  uintptr_t refused = g_open.not_registered;
  Check(id.has_value() == (!off && refused == 0), "registered");
  bool connection =
      refused != 0 &&
      CarriedErrno(*reinterpret_cast<const absl::Status *>(&refused)) == EPERM;
  bool file = refused != 0 && !connection;
  CheckLines(connection ? kOff : kFileRefused, connection || (file && !told));
  Check(registrar.*MemberOf(OffTag()) == (off || connection), "off");
  Check(registrar.*MemberOf(ToldTag()) == (told || file), "told");
#ifdef VACUITY_REFUSE
  Check(!file || !told, "vacuity-refuse");
#endif
}

void Prove() {
  g_log = {.named = kNamed};
  size_t max_held = Any64("max-held");
  World world(max_held);
  Check(LineOf(kNoneHeld).times == (max_held == 0 ? 1 : 0) && g_log.others == 0,
        "none-held-not-said");
  g_log = {.named = kNamed};
  // (Made anew: crux does not get through the end of the one that is there.)
  new (&world.ctx().now) decltype(Context::now)([]() -> ClockReading {
    if (g_no_clock) return ClockReading::Failed(EPERM);
    return absl::FromUnixSeconds(g_seconds);
  });
  if (Either("limited")) {
    ProveLimited(world);
  } else if (Either("root")) {
    ProveRoot(world);
  } else {
    ProvePassthrough(world);
  }
}

}  // namespace

}  // namespace dcfs

int main() {
  dcfs::Prove();
  return 0;
}
