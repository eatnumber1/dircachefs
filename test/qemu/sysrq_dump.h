// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef TEST_QEMU_SYSRQ_DUMP_H_
#define TEST_QEMU_SYSRQ_DUMP_H_

// The host's side of a hung guest's dump. Ten seconds before the kill,
// run-qemu.sh has the guest's console get a BREAK and sysrq keys, so that the
// guest kernel (not its userspace, which may be stuck) prints every task's
// state and stack. QEMU reads the console from its standard input, a socket
// this program holds the other end of; a mux on the console turns Ctrl-A b
// into the BREAK. The dump is no verdict (CutLogAtLimit). Notes beside the file
// `timed-out` (symlinks): .at the log's size when the limit was noted, .killed
// the guest was killed, .dump the dump is in what was cut, .hung the verdict
// was HANG-SUSPECTED; --begin forgets them (a boot's own).
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/time/time.h"
#include "test/qemu/state_dump.h"

namespace dcfs {

// A sysrq key a hung guest is sent, and the line of its log that says the
// handler is done. The next key waits for it (on Linux 7.x's nbcon console a
// printer thread prints after the interrupt that took the key; printk's order
// makes an answer that is out the end of what came before it) and then for
// the echo of a sentinel sent after it (kSentinel), as a BREAK sent while the
// interrupt or the printer is busy can be lost (serial_lsr_in's BREAK flag;
// QEMU's 16550 has one BREAK flag per batch, so two BREAKs in one write
// do not work either).
struct SysrqKey {
  char key;
  std::string_view answer;
};

// The character sent after a key's answer (a plain one, with no BREAK, which
// cannot be lost as one can), and what the guest's console echoes for it
// (Ctrl-_, ECHOCTL's "^_"). The tty layer echoes it after the key's interrupt
// is over, under the port's lock: on 7.3.9 uart_write's uart_port_lock takes
// the nbcon console (serial_core.h:__uart_port_nbcon_acquire, nbcon.c:
// nbcon_device_try_acquire) that the printer thread owns while it prints a
// record, so the echo comes after the thread has let go of the port.
inline constexpr char kSentinel = '\037';
inline constexpr std::string_view kSentinelEcho = "^_";

// The keys: 9 (the console shows every message: the guest runs at loglevel 3;
// its handler's last line is "Loglevel set to 9") and t (every task:
// sysrq_handle_showstate is show_state(), then show_all_workqueues(), whose
// first line is the answer: drivers/tty/sysrq.c:sysrq_handle_showstate,
// kernel/workqueue.c:show_all_workqueues, Linux 6.12.122, 6.18.68 and
// 7.3.9). A key with no answer ends at the dump's allowance with what is in
// the log, and the probe says which.
inline constexpr SysrqKey kSysrqKeys[] = {
    {.key = '9', .answer = "Loglevel set to 9"},
    {.key = 't', .answer = kStateDumpEnd}};

// What QEMU's console mux reads as a BREAK, then the key: Ctrl-A b, `key`.
std::string BreakAndKey(char key);

// After the last answer the dump's busy pools follow: the log is read on until
// it has not grown for this long, or the allowance ends. That decides how much
// is kept, never a verdict.
inline constexpr absl::Duration kQuietAfterTheDump = absl::Milliseconds(500);

// How long after the start of a run with the kill at `limit` the run is timed
// out and the keys are sent: ten seconds before the kill, for a limit over
// twenty seconds (the ten seconds are the dump's, and the limit for the
// verdict is that much shorter); InfiniteDuration() for a limit of twenty
// seconds or less (or none, 0), which has no keys and no note, so that its
// verdict is the kill's, as it was for the boots of --boots and --power-cut
// that have little time left.
absl::Duration SysrqWait(absl::Duration limit);

// The guest's time limit, in seconds, from Bazel's TEST_TIMEOUT
// (`test_timeout`, the target's `timeout` class: test/qemu/guest_limits.bzl)
// less a margin for the teardown and the log collection, the smaller of 60 s
// and a quarter of it, so that the dump (SysrqWait), the guest's kill and
// Bazel's come in that order. 3540 s, the margin of 3600, for no or a
// non-numeric TEST_TIMEOUT (a manual run). run-qemu.sh asks for it through
// `pressure_probe --guest-limit`, uml_runner calls it: the one rule.
int64_t GuestLimitSeconds(std::string_view test_timeout);

// How long a guest past its limit is read for its dump, in seconds: the margin
// between the limit (GuestLimitSeconds) and Bazel's (`test_timeout`) less a
// few seconds, so that the run ends its own way before Bazel stops it. For a
// guest not meant to hang that clock decides how much of the dump is kept,
// never the verdict, which is the limit's; for one meant to hang
// (--expect-hang) a dump cut short is a verdict, as it fails the hang.
int64_t DumpReadSeconds(std::string_view test_timeout);

// When a guest still progressing is ended with its log instead of being
// killed by Bazel, in seconds from the start: Bazel's limit (`test_timeout`)
// less what the dump and the host report need (DumpReadSeconds). It can only
// turn a run that Bazel would kill anyway into one that ends with its log, so
// it decides diagnostics, never a verdict that would otherwise pass.
int64_t BazelEndSeconds(std::string_view test_timeout);

// A boot of this many seconds or less has no dump before its end (SysrqWait),
// and a hang expected of one cannot be dumped as meant (--expect-hang, and
// expect_hang_refusal in refusals.bzl).
inline constexpr absl::Duration kNoDumpLimit = absl::Seconds(20);

// Forgets the notes of an earlier boot beside `timed_out` (--begin).
// A note that cannot be removed is an error (a stale one would cut this
// boot's log): unknown is not absent.
absl::Status ForgetLimit(std::string_view timed_out);

// Notes that the verdict of the run was HANG-SUSPECTED (--verdict).
void NoteHang(std::string_view timed_out);

// The log the verdict reads (pressure_probe --end; docs in README.md, "Guest
// timeout"). Noted .at and .killed: `log` is cut after its last whole line
// within the limit. Noted .at alone (the guest ended by itself): `timed_out` is
// removed, and so are the dump's own traces (state_dump.h). No note: only a
// guest's own deadlock verdict cuts (deadlock_verdict.h), after TEST-FAILED.
// Returns the lines of what was cut to put back at the end: a lost coverage
// profile ("LLVM Profile Error"). Makes the note .dump if what was cut has the
// kernel's dump of its tasks. On an error nothing is lost from the log.
absl::StatusOr<std::vector<std::string>> CutLogAtLimit(
    std::string_view timed_out, std::string_view log);

// Whether a run that did not pass hung as meant (DCFS_EXPECT_HANG,
// sysrq_hang_test): the limit passed (.at), the verdict was HANG-SUSPECTED
// (.hung), the kernel's dump of its tasks came (.dump), and `log`, as cut at
// the limit, has the test binary's gtest "[ RUN      ]" line and no kernel
// failure (a line `kernel_failure`, run-qemu.sh's KERNEL_FAIL_RE, an RE2
// pattern, matches) or dcfs invariant violation: a panic, a boot that died, or
// a guest stuck before its test ran is no hang as meant.
bool HungAsExpected(std::string_view timed_out, std::string_view log,
                    std::string_view kernel_failure);

// Whether SysrqAt kills the command itself, after the dump (LIMIT over 20 s):
// then no `timeout` of the same limit may wrap it, whose kill would come at a
// time, mid-dump on a slow host. A limit of 20 s or less is `timeout`'s.
bool KillsAfterDump(absl::Duration limit);

// --sysrq-at LIMIT COMMAND...: runs COMMAND as this process, with its exit
// status and a socket for its standard input. SysrqWait(LIMIT) after the start
// it notes the limit and sends the keys. A command still running at LIMIT and
// after its dump (or, with no answer, `dump_allowance` after LIMIT) is noted as
// killed and killed (SIGTERM). None of it for a LIMIT of 20 s or less. A
// command that cannot run is status 127; one with no slash is looked for in
// `path`, a PATH (an empty one: the current directory).
int SysrqAt(absl::Duration limit, absl::Duration dump_allowance,
            std::string_view timed_out, std::string_view log,
            const std::vector<std::string> &command, std::string_view path);

}  // namespace dcfs

#endif  // TEST_QEMU_SYSRQ_DUMP_H_
