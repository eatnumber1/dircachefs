// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// umount.fuse.dcfs: the unmount and the wait for the daemon
// (dcfs/umount_helper.cc, UmountAndWait and all that it calls there, as it
// is), for crux-llvm, over the stubs of its system calls, of the texts and of
// the log (syscalls_umount_wait.cc, log_ghost_stubs.cc).
//
// Proved, for any answers of these calls, failures included:
// - umount(8) is run once, whatever was found before, with "-i", the options
//   given, the target and the caller's environment. If it cannot be run, or
//   waited for, the failure is the answer, with what was done; if it does not
//   exit with 0, its own exit status is, or 32 if a signal ended it. After
//   either, nothing is waited for.
// - Nothing is looked at for a lazy unmount or for one in another namespace.
//   Else what to wait for is all opened before the unmount: the fusectl, the
//   connection below that very one, and the lock file at the device's name. Any
//   of them that cannot be had, no mount table and a mount that is not a dcfs
//   leave nothing to wait for, and are no failure. The target's canonical path
//   is asked for if and only if nothing is mounted at the path as given; and
//   each of the others is, once the one before it is had.
// - The daemon is waited for if and only if there is something to wait for, the
//   unmount was done, the connection's name leads to no file or to another than
//   the one held, and the name of fusectl to the one held. A name whose file
//   cannot be told is a failure.
// - The wait is a shared lock of the lock file, let go of at once. A wait that
//   fails is the answer; an unlock that fails is a line at WARNING, and none.
// - A lock file that cannot be opened is a line at WARNING, but where there is
//   none. Each descriptor is closed; a close that fails is a line at ERROR.
//   There is no other at WARNING or above.
//
// Not covered: what the kernel does: that the connection's name goes with the
// superblock, that a fusectl that was unmounted is another file, and that a
// lock goes with the process that held it (kernel_facts_passthrough_test.cc,
// kernel_facts_test.cc); how the texts are made (DaemonLockPath:
// mount_dcfs_test.cc) and what the topmost mount is (harness_mountinfo.cc);
// another number of options than two; what is said at INFO.

#include <sys/wait.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "bedrock/status.h"
#include "dcfs/mount_dcfs.h"
#include "dcfs/umount_helper.h"
#include "tools/parser_proof/io_ghost.h"
#include "tools/parser_proof/log_ghost.h"
#include "tools/parser_proof/umount_wait_ghost.h"

namespace dcfs {
namespace {

enum class Line : uint8_t { kLockFileUnopened, kLockKept, kUnclosed };
using enum Line;
constexpr auto kLines = std::to_array<NamedLine>({
    {.level = LogLevel::kWarning,
     .begins = ": cannot open the lock file of device "},
    {.level = LogLevel::kWarning,
     .begins = ": ",
     .after = "the daemon's lock file stays locked"},
    {.level = LogLevel::kError, .begins = {}},
});

bool Asked(int number) { return g_umount.asked[static_cast<size_t>(number)]; }
bool Found(int number) { return g_umount.found[static_cast<size_t>(number)]; }

// umount.fuse.dcfs's own status where umount(8) has none (mount(8)'s "mount
// failure").
constexpr int kMountFailure = 32;

// `line` was written once if there was a failure, with it, and else never.
void CheckLine(Line line, uintptr_t failed, const void *absl_nonnull what) {
  const WrittenLine &written = LineOf(line);
  Check(written.times == (failed != 0 ? 1 : 0) &&
            (failed == 0 || written.status == failed),
        what);
}

// The mount table was asked for the target, and, where nothing is there, for
// its canonical path, if that is known.
void CheckPathsAsked() {
  Check(g_umount.table_read == (g_umount.at_target != Mounted::kNotAsked),
        "target-not-asked");
  Check((g_umount.at_target == Mounted::kNothing) == g_umount.resolve_asked,
        "canonical-path-not-resolved");
  Check(g_umount.resolved == (g_umount.at_canonical != Mounted::kNotAsked),
        "canonical-path-not-asked");
}

// What was looked at before the unmount, and whether there is something to wait
// for.
bool CheckLookedAt(bool here_and_now) {
  Check(g_umount.table_asked == here_and_now, "table-asked-for");
  bool dcfs = g_umount.at_target == Mounted::kDcfs ||
              g_umount.at_canonical == Mounted::kDcfs;
  CheckPathsAsked();
  Check(dcfs == Asked(kFusectl), "looks-at-anothers-mount");
  Check(Found(kFusectl) == Asked(kConnection), "connection-not-looked-for");
  Check(Found(kConnection) == Asked(kLockFile), "lock-file-not-looked-for");
  CheckLine(kLockFileUnopened, g_umount.unopened_lock,
            "unopened-lock-file-not-said");
  return dcfs && Found(kFusectl) && Found(kConnection) && Found(kLockFile);
}

// What is added to a step's failure: how that begins, and how the name at its
// end does; none for one that is given as it came.
void CheckSaid() {
  char first = 0;
  char last = 0;
  if (g_umount.failed_step == Step::kSpawn) {
    first = 'r';
    last = '/';
  }
  if (g_umount.failed_step == Step::kWaitForUmount) {
    first = 'w';
    last = '/';
  }
  if (g_umount.failed_step == Step::kAskNamed) {
    first = '/';
    last = '/';
  }
  if (g_umount.failed_step == Step::kLock) {
    first = 'w';
    last = ' ';
  }
  Check(g_umount.added_first == first && g_umount.added_last == last,
        "step-not-said");
}

// The answer is OK, or the first failure, with what step that was.
void CheckAnswer(const absl::Status &answer) {
  bool failed = g_umount.failed_step != Step::kNothing;
  Check(answer.ok() == !failed, "answer");
  if (!failed) return;
  const auto &failure =
      *reinterpret_cast<const absl::Status *>(&g_umount.failure);
  Check(StatusToErrno(answer) == StatusToErrno(failure), "another-errno");
  CheckSaid();
}

// umount(8) ran once, and ended well: else its exit status is told.
bool CheckRun() {
  Check(g_umount.runs == 1, "not-run-once");
  if (!g_umount.ended) return false;
  int ended = g_umount.wait_status;
  bool well = WIFEXITED(ended) && WEXITSTATUS(ended) == 0;
  Check(well == (g_umount.failed_step != Step::kUmount),
        "umounts-failure-lost");
  Check(well || g_umount.told_status ==
                    (WIFEXITED(ended) ? WEXITSTATUS(ended) : kMountFailure),
        "another-exit-status");
  return well;
}

// Whether the name of what is held leads to that still.
bool StillNamed(const NameGhost &name) {
  return !name.gone && name.device == name.held_device &&
         name.inode == name.held_inode;
}

// Whether the daemon was to be waited for, once umount(8) ended well.
bool ToWait() {
  Check(g_umount.connection.asked || g_umount.failed_step == Step::kAskHeld,
        "connection-not-asked");
  if (g_umount.failed_step == Step::kAskHeld ||
      g_umount.failed_step == Step::kAskNamed) {
    return false;
  }
  if (StillNamed(g_umount.connection)) return false;
  Check(g_umount.fusectl.asked, "fusectl-not-asked");
  return StillNamed(g_umount.fusectl);
}

void Prove() {
  g_log = {.named = kLines};
  UmountArgs args;
  args.target = kTarget;
  args.lazy = Either("lazy");
  args.other_namespace = Either("other-namespace");
  // (Texts of which each byte is written: a vector that grows moves them
  // whole.)
  args.forwarded = std::vector<std::string>(kForwarded.size());
  args.forwarded[0] = kForwarded[0];
  args.forwarded[1] = kForwarded[1];
  bool here_and_now = !args.lazy && !args.other_namespace;

  absl::Status answer = UmountAndWait(args);

  CheckAnswer(answer);
  bool found = CheckLookedAt(here_and_now);
  bool to_wait = CheckRun() && found && ToWait();
  Check(g_umount.waits == (to_wait ? 1 : 0), "waited-for-the-daemon");
  bool waited = to_wait && g_umount.failed_step != Step::kLock;
  Check(g_umount.unlocks == (waited ? 1 : 0), "lock-kept");
  CheckLine(kLockKept, g_umount.unlocked, "kept-lock-not-said");
  Check(!g_umount.open[kFusectl] && !g_umount.open[kConnection] &&
            !g_umount.open[kLockFile],
        "descriptor-kept");
  Check(LineOf(kUnclosed).times == g_umount.unclosed && g_log.others == 0,
        "another-line");
#ifdef VACUITY_ACCEPT
  if (waited && answer.ok()) Check(false, "vacuity-accept");
#endif
#ifdef VACUITY_REFUSE
  if (to_wait && !answer.ok()) Check(false, "vacuity-refuse");
#endif
}

}  // namespace
}  // namespace dcfs

int main() {
  dcfs::Prove();
  return 0;
}
