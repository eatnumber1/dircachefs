// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// How a daemon starts and tells the mount command that waits for it (the
// wrapper) how that went (dcfs/startup_channel.cc, as it is: all of it), for
// crux-llvm, over the stubs of its system calls, of the report's bytes and of
// the log (syscalls_startup_channel.cc, log_ghost_stubs.cc). A run for each
// PART: a warning, a word that dcfs serves, a word that the start failed, and
// the two halves of the fork.
//
// Proved, whatever fails, for any reports, warnings and errors:
// - kWarn, kReady, kFail: with a channel, the daemon sends what it was asked to
//   tell, all of it, however little a send takes, up to the first that fails;
//   without one it does nothing, but that a mount given to it is closed.
//   - A warning leaves the channel open for the report. One that cannot be sent
//     is a line at ERROR, with the error.
//   - A report comes once: the channel is closed after it, whatever fails, and
//     there is none then. A failed close of it is a line at ERROR.
//   - "Ready" takes the mount with its first byte. Whatever fails, the daemon
//     has no descriptor of the mount left, and lets go of it before the
//     channel. The answer is the failure of the send, but OK where the wrapper
//     is gone (EPIPE, ECONNRESET).
//   - A failure is told with the words of its status and the exit status for
//     it. One that cannot be sent is a line at ERROR with those words and the
//     error of the send.
// - kDaemon: the child of the fork lets go of the wrapper's end, begins a
//   session, leaves the directory it was started in and has the null device
//   for its standard files; the answer is a reporter that has
//   sent nothing. The first of these that fails is told as a failure of the
//   start, and is the answer. A pair of sockets or a fork that fails is the
//   answer, with nothing left open.
// - kWrapper: the parent never returns. It lets go of the daemon's end before
//   it reads, reads to the end or to a failure, and has all of that decoded.
//   - Each warning is a line at WARNING.
//   - Told that dcfs serves, it attaches the mount that came, at the mount
//     point's own descriptor, and exits with 0. If that fails, the failure is a
//     line at ERROR, and its exit status is the wrapper's.
//   - Told of a failure, it says it at ERROR, and exits with the status told.
//   - Told nothing, it waits for the daemon, and says so at ERROR with how the
//     daemon ended, an exit status or a signal, or that nobody could tell.
//   - A read that fails is a line at ERROR, with the error and the daemon's
//     number, and the exit status a failure's; nothing is attached.
//   - After a failed attach and a failed read it waits once for the daemon,
//     whose cache is free then, and has let go of the mount and of the channel
//     before: the daemon would not end otherwise. A daemon that is reaped
//     already is no failure.
// - In every part, nothing but these lines and those of failed closes is logged
//   at WARNING or above.
//
// Not covered: what sendmsg(2) and recvmsg(2) do with a descriptor and with a
// peer that is gone (startup_channel_test.cc; bedrock's tests of its calls),
// and a recvmsg that lost a descriptor, which fails with no errno; how a report
// is encoded and decoded, and that a start is told as ready only if it was
// (startup_report, startup_report_round_trip); texts of another length than 3
// bytes to send, more than two messages of one or two bytes to receive, a
// second mount among them, and more than one warning; the words of lines beyond
// those that tell one from another; that the daemon does end.

#include <sys/wait.h>

#include <array>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <string_view>

#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"
#include "dcfs/exit_status.h"
#include "dcfs/startup_channel.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/log_ghost.h"
#include "tools/parser_proof/proof_only/raw_answer.h"
#include "tools/parser_proof/startup_channel_ghost.h"

namespace dcfs {
namespace {

enum class Part : uint8_t { kWarn, kReady, kFail, kDaemon, kWrapper };
constexpr Part kPart = Part::PART;

enum class Line : uint8_t {
  kWarningLost,
  kFailureLost,
  kChannelUnclosed,
  kMountUnclosed,
  kWrappersEndUnclosed,
  kDaemonsEndUnclosed,
  kReadEndUnclosed,
  kUnread,
  kUnwaited,
  kEndUnknown,
  kEnded,
  kSaidError,
  kSaidWarning,
};
using enum Line;
constexpr auto kLines = std::to_array<NamedLine>({
    {.level = LogLevel::kError,
     .begins = "Could not send a warning to the waiting wrapper: "},
    {.level = LogLevel::kError,
     .begins = "Could not tell the waiting wrapper that the start failed ("},
    {.level = LogLevel::kError, .begins = "Could not close the startup"},
    {.level = LogLevel::kWarning,
     .begins = ": ",
     .after = "the close of the daemon's copy of its mount"},
    {.level = LogLevel::kWarning,
     .begins = ": ",
     .after = "the close of the wrapper's end"},
    {.level = LogLevel::kWarning,
     .begins = ": ",
     .after = "the close of the daemon's end"},
    {.level = LogLevel::kWarning,
     .begins = ": ",
     .after = "the close of the startup channel"},
    {.level = LogLevel::kError, .begins = "Could not read the startup report"},
    {.level = LogLevel::kWarning,
     .begins = ": ",
     .after = "the wait for the daemon's exit"},
    {.level = LogLevel::kError, .begins = " (how is unknown: "},
    {.level = LogLevel::kError, .begins = " ("},
    {.level = LogLevel::kError, .begins = {}},
    {.level = LogLevel::kWarning, .begins = {}},
});

int ClosedAt(int number) {
  return g_startup.closed_at[static_cast<size_t>(number)];
}

// The errno of a failure as it lies in memory.
int ErrnoOf(uintptr_t failed) {
  return StatusToErrno(*reinterpret_cast<const absl::Status *>(&failed));
}

// `line` was written once if there was a failure, with it, and else never.
void CheckLine(Line line, uintptr_t failed, const void *absl_nonnull what) {
  const WrittenLine &written = LineOf(line);
  Check(written.times == (failed != 0 ? 1 : 0) &&
            (failed == 0 || written.status == failed),
        what);
}

void CheckUnclosed(Line line, int number) {
  CheckLine(line, g_startup.unclosed[static_cast<size_t>(number)],
            "failed-close-not-said");
}

// A descriptor whose owner ends closes too: that this failed is a line at ERROR
// with the error alone. How many there are of the wrapper's, for the mount and
// its mount point.
int OwnersLines() {
  return (g_startup.unclosed[static_cast<size_t>(kMount)] == 0 ? 0 : 1) +
         (g_startup.unclosed[static_cast<size_t>(kMountPoint)] == 0 ? 0 : 1);
}

int TimesOf(Line line) { return LineOf(line).times; }

// At WARNING and above there were `expected` lines and one for each close that
// failed, and no more: the lines that a part does not ask for by name too.
void CheckNoOther(int expected) {
  int written = g_log.others;
  for (const WrittenLine &line : g_log.lines) written += line.times;
  for (uintptr_t unclosed : g_startup.unclosed) {
    if (unclosed != 0) ++expected;
  }
  Check(written == expected, "another-line");
}

// What was encoded has gone, all of it, or up to the first failure.
void CheckSent() {
  Check(g_startup.encoded == 1, "encoded");
  Check(g_startup.sends > 0 &&
            (g_startup.unsent != 0 || g_startup.sent == kEncodedSize),
        "not-all-sent");
}

// A report is the last that the channel takes.
void CheckReported(const StartupReporter &reporter) {
  CheckSent();
  Check(!reporter.pending() && ClosedAt(kChildEnd) > g_startup.sent_at,
        "channel-not-closed");
  CheckUnclosed(kChannelUnclosed, kChildEnd);
}

// A report of `failed`.
void CheckFailureTold(uintptr_t failed) {
  Check(!g_startup.ready, "told-as-ready");
  Check(g_startup.in_words == failed && g_startup.message_size == 1 &&
            g_startup.message == g_startup.words,
        "told-in-other-words");
  Check(g_startup.exit_status_of == failed &&
            g_startup.exit_status == g_startup.exit_status_told,
        "told-with-another-exit-status");
  CheckLine(kFailureLost, g_startup.unsent, "lost-failure-not-said");
  Check(g_startup.unsent == 0 || (g_startup.texts_said == 1 &&
                                  g_startup.texts[0] == g_startup.words),
        "lost-words-not-said");
}

void ProveWarn(StartupReporter &reporter, bool pending) {
  char warning = static_cast<char>(Any32("warning"));
  reporter.Warn(std::string_view(&warning, 1));
  Check(reporter.pending() == pending && ClosedAt(kChildEnd) == 0,
        "report-not-pending");
  if (!pending) return;
  CheckSent();
  Check(g_startup.bytes[0] == kEncodedWarning && g_startup.warning == warning,
        "another-warning-told");
  CheckLine(kWarningLost, g_startup.unsent, "lost-warning-not-said");
#ifdef VACUITY_ACCEPT
  // Each byte in a call of its own.
  bool found_accept = g_startup.sends == kEncodedSize && g_startup.unsent == 0;
  Check(!found_accept, "vacuity-accept");
#endif
#ifdef VACUITY_REFUSE
  if (g_startup.sent == 1 && g_startup.unsent != 0) {
    Check(false, "vacuity-refuse");
  }
#endif
}

void ProveReady(StartupReporter &reporter, bool pending) {
  absl::Status answer = reporter.Ready(Numbered(kMount));
  Check(ClosedAt(kMount) != 0, "mount-kept");
  CheckUnclosed(pending ? kMountUnclosed : kSaidError, kMount);
  if (!pending) {
    Check(answer.ok(), "answer");
    return;
  }
  CheckReported(reporter);
  Check(g_startup.bytes[0] == kEncodedReport && g_startup.ready &&
            g_startup.message_size == 0,
        "not-told-as-ready");
  Check(g_startup.mount_sent == (g_startup.sent > 0), "mount-not-sent");
  Check(ClosedAt(kMount) < ClosedAt(kChildEnd), "mount-kept-at-the-end");
  int error = g_startup.unsent == 0 ? 0 : ErrnoOf(g_startup.unsent);
  bool gone = error == EPIPE || error == ECONNRESET;
  Check(answer.ok() == (error == 0 || gone), "answer");
  Check(answer.ok() || StatusToErrno(answer) == error, "another-errno");
#ifdef VACUITY_ACCEPT
  // (nomerge, here and below: clang makes one call of the two, with the name
  // that the path chooses, and crux reads no name that is not one literal.)
  bool found_accept = answer.ok() && gone;
  [[clang::nomerge]] Check(!found_accept, "vacuity-accept");
#endif
#ifdef VACUITY_REFUSE
  [[clang::nomerge]] Check(answer.ok(), "vacuity-refuse");
#endif
}

void ProveFail(StartupReporter &reporter, bool pending) {
  absl::Status failed = AnyErrno();
  reporter.Fail(failed);
  if (!pending) return;
  CheckReported(reporter);
  CheckFailureTold(Inlined(failed));
#ifdef VACUITY_ACCEPT
  if (g_startup.unsent == 0) Check(false, "vacuity-accept");
#endif
#ifdef VACUITY_REFUSE
  if (g_startup.unsent != 0) Check(false, "vacuity-refuse");
#endif
}

void ProveReporter() {
  bool pending = Either("pending");
  StartupReporter reporter(Numbered(pending ? kChildEnd : -1));
  if (kPart == Part::kWarn) ProveWarn(reporter, pending);
  if (kPart == Part::kReady) ProveReady(reporter, pending);
  if (kPart == Part::kFail) ProveFail(reporter, pending);
  Check(pending || g_startup.encoded == 0, "told-though-nobody-waits");
  // ("Ready" gives its failure to its caller.)
  CheckNoOther(g_startup.unsent != 0 && kPart != Part::kReady ? 1 : 0);
}

// The daemon has told what failed as it left the wrapper.
void CheckStillAttached(const absl::Status &answer, uintptr_t failed) {
  Check(StatusToErrno(answer) == ErrnoOf(failed), "another-errno");
  CheckSent();
  Check(ClosedAt(kChildEnd) > g_startup.sent_at, "channel-not-closed");
  CheckUnclosed(kChannelUnclosed, kChildEnd);
  CheckFailureTold(failed);
}

// The daemon's half has left the wrapper, or has told what failed.
void CheckDaemon(const absl::StatusOr<StartupReporter> &reporter) {
  uintptr_t failed = g_startup.attached_still;
  Check(ClosedAt(kParentEnd) != 0, "wrappers-end-kept");
  CheckUnclosed(kWrappersEndUnclosed, kParentEnd);
  Check(reporter.ok() == (failed == 0), "answer");
  if (!reporter.ok()) {
    CheckStillAttached(reporter.status(), failed);
    return;
  }
  Check(g_startup.at_the_root && g_startup.nulled[0] && g_startup.nulled[1] &&
            g_startup.nulled[2],
        "not-detached");
  Check(ClosedAt(kNull) != 0, "null-device-kept");
  Check(
      reporter->pending() && ClosedAt(kChildEnd) == 0 && g_startup.encoded == 0,
      "report-not-pending");
}

void ProveFork() {
  g_startup.child =
      kPart == Part::kDaemon ? 0 : static_cast<int>(Any32("child"));
  Assume(kPart == Part::kDaemon || g_startup.child > 0);
  MountPoint at = {.directory = Numbered(kMountPoint), .path = "/m"};
  absl::StatusOr<StartupReporter> reporter = ForkDaemon(at);
  uintptr_t failed =
      g_startup.no_channel != 0 ? g_startup.no_channel : g_startup.no_fork;
  Check(at.directory.valid() && ClosedAt(kMountPoint) == 0,
        "mount-point-let-go");
  if (failed != 0) {
    Check(!reporter.ok() && StatusToErrno(reporter.status()) == ErrnoOf(failed),
          "another-errno");
    Check(g_startup.no_channel != 0 ||
              (ClosedAt(kParentEnd) != 0 && ClosedAt(kChildEnd) != 0),
          "channel-kept");
    CheckNoOther(0);
    return;
  }
  Check(kPart == Part::kDaemon, "wrapper-returns");
  CheckDaemon(reporter);
  CheckNoOther(g_startup.unsent != 0 ? 1 : 0);
#ifdef VACUITY_ACCEPT
  if (kPart == Part::kDaemon && reporter.ok()) Check(false, "vacuity-accept");
#endif
#ifdef VACUITY_REFUSE
  if (kPart == Part::kDaemon && !reporter.ok()) Check(false, "vacuity-refuse");
#endif
}

// The lines of the wrapper beside its warnings: what it was told, or what it
// could not do; and, after that, a wait that failed.
int LinesAtExit() {
  bool failed = g_startup.unread != 0 || g_startup.unattached != 0;
  if (g_startup.told_ready && !failed) return 0;
  return 1 + (failed ? TimesOf(kUnwaited) : 0);
}

// A failed wait is said, but that of a daemon that is reaped already.
void CheckWaited() {
  Check(g_startup.waits == 1, "not-waited-for");
  Check(!g_startup.mount_received ||
            (ClosedAt(kMount) != 0 && ClosedAt(kMount) < g_startup.waited_at),
        "mount-kept-from-the-daemon");
  Check(ClosedAt(kParentEnd) < g_startup.waited_at, "channel-kept");
  uintptr_t unwaited = g_startup.unwaited;
  if (unwaited != 0 && ErrnoOf(unwaited) == ECHILD) unwaited = 0;
  CheckLine(kUnwaited, unwaited, "failed-wait-not-said");
}

void CheckAttached(int status) {
  Check(g_startup.attaches == 1, "not-attached");
  uintptr_t failed = g_startup.unattached;
  Check(TimesOf(kSaidError) == OwnersLines() + (failed != 0 ? 1 : 0) &&
            (failed == 0 || LineOf(kSaidError).status == failed),
        "failed-attach-not-said");
  // "attaching the mount at ", and where.
  Check(failed == 0 || (g_startup.texts_added == 2 &&
                        g_startup.added[0] == 'a' && g_startup.added[1] == '/'),
        "mount-point-not-said");
  if (failed == 0) {
    Check(status == 0 && g_startup.waits == 0, "attached-but-not-ok");
    return;
  }
  // (The text is added to the error that the attach gave: its errno stays.)
  Check(g_startup.exit_status_of == failed &&
            status == g_startup.exit_status_told,
        "another-exit-status");
  CheckWaited();
}

// Told nothing: how the daemon ended.
void CheckEnded() {
  Check(g_startup.waits == 1, "not-waited-for");
  CheckLine(kEndUnknown, g_startup.unwaited, "unknown-end-not-said");
  bool known = g_startup.unwaited == 0;
  Check(TimesOf(kEnded) == (known ? 1 : 0), "end-not-said");
  if (!known) return;
  int ended = g_startup.wait_status;
  Check(g_startup.texts[g_startup.warnings + 1] ==
            (WIFSIGNALED(ended) ? kKilled : kExited),
        "another-end-said");
  Check(g_startup.number_said ==
            (WIFSIGNALED(ended) ? WTERMSIG(ended) : WEXITSTATUS(ended)),
        "another-status-said");
}

// The report, as it was told.
void CheckTold(int status) {
  size_t warnings = g_startup.warnings;
  Check(TimesOf(kSaidWarning) == static_cast<int>(warnings) &&
            (warnings == 0 || g_startup.texts[0] == g_startup.warning),
        "warning-not-said");
  if (g_startup.told_ready) {
    CheckAttached(status);
    return;
  }
  Check(g_startup.attaches == 0, "attached-after-a-failure");
  Check(status == g_startup.told_status, "another-exit-status");
  Check(g_startup.texts[warnings] == g_startup.message, "message-not-said");
  if (g_startup.told_nothing) {
    CheckEnded();
    return;
  }
  Check(TimesOf(kSaidError) == 1 + OwnersLines(), "message-not-said");
  Check(g_startup.waits == 0, "waits-for-nothing");
}

void CheckUnread(int status) {
  CheckLine(kUnread, g_startup.unread, "failed-read-not-said");
  Check(LineOf(kUnread).number == g_startup.child, "another-process-said");
  Check(status == kMountExitFailure, "another-exit-status");
  Check(g_startup.decoded == 0 && g_startup.attaches == 0 &&
            TimesOf(kSaidError) == OwnersLines() && TimesOf(kSaidWarning) == 0,
        "told-though-unread");
  CheckWaited();
}

}  // namespace

void AtExit(int status) {
  Check(kPart == Part::kWrapper, "the-daemon-exits");
  CheckUnclosed(kDaemonsEndUnclosed, kChildEnd);
  CheckUnclosed(kReadEndUnclosed, kParentEnd);
  if (g_startup.unread != 0) {
    CheckUnread(status);
  } else {
    Check(g_startup.decoded == 1, "not-decoded");
    CheckTold(status);
  }
  CheckNoOther(static_cast<int>(g_startup.warnings) + LinesAtExit());
#ifdef VACUITY_ACCEPT
  if (g_startup.attaches == 1 && status == 0) Check(false, "vacuity-accept");
#endif
#ifdef VACUITY_REFUSE
  if (g_startup.told_nothing) Check(false, "vacuity-refuse");
#endif
}

namespace {

void Prove() {
  g_log = {.named = kLines};
  if (kPart == Part::kDaemon || kPart == Part::kWrapper) {
    ProveFork();
  } else {
    ProveReporter();
  }
}

}  // namespace
}  // namespace dcfs

int main() {
  dcfs::Prove();
  return 0;
}
