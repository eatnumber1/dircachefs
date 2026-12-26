// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/sysrq_dump.h"

#include <bits/time.h>
#include <fcntl.h>
#include <sys/inotify.h>
#include <sys/poll.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <climits>
#include <csignal>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <ctime>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/log/log.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_split.h"
#include "absl/time/time.h"
#include "bedrock/backing_syscalls.h"
#include "bedrock/fd.h"
#include "bedrock/proc_file.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/syscalls_process.h"
#include "re2/re2.h"
#include "test/qemu/deadlock_verdict.h"
#include "test/qemu/qemu_monitor.h"
#include "test/qemu/qemu_threads.h"
#include "test/qemu/state_dump.h"

namespace dcfs {
namespace {

// The mode of the file that says the limit has passed.
constexpr mode_t kFileMode = 0644;

// Makes the symlink at `path` to `target` (a note held in the link, which
// needs no write), over another.
absl::Status Note(std::string_view path, std::string_view target) {
  syscalls::unlink(path).IgnoreError();
  return syscalls::symlink(target, path);
}

// The target of the note at `path`, or nothing.
std::optional<std::string> NoteAt(std::string_view path) {
  absl::StatusOr<std::string> target = syscalls::readlink(path);
  return target.ok() ? std::optional<std::string>(*target) : std::nullopt;
}

// The statuses of a failure of this program, and of a program it cannot run
// (the shell's 127).
constexpr int kFailed = 1;
constexpr int kCannotRun = 127;

// A limit this long or shorter has no keys sent and no note: its verdict is
// the kill's, as it was. A longer one has the keys ten seconds before it.
constexpr absl::Duration kBeforeLimit = absl::Seconds(10);
// The guest's limit is Bazel's less the smaller of 60 s and a quarter of it
// (russ, 2026-12-19: "Limit class, sizes kept", test/qemu/guest_limits.bzl); a
// run Bazel did not start has the eternal class's 3600 s.
constexpr int64_t kTeardownMarginSeconds = 60;
constexpr int64_t kMarginDivisor = 4;
constexpr int64_t kDefaultBazelLimitSeconds = 3600;
// The dump of a guest past its limit is read for the margin between the limit
// and Bazel's less this slack, and for this long at the least.
constexpr int64_t kDumpSlackSeconds = 5;
constexpr int64_t kMinimumDumpReadSeconds = 1;

// What the printer says on its socket once it has tried for a session of its
// own.
constexpr char kSessionMade = 0;
constexpr char kSessionNotMade = 1;

// Ctrl-A, the escape character of QEMU's console mux.
constexpr char kMuxEscape = '\001';

// What the part of a log cut off at the limit holds that matters: whether the
// kernel's dump of the tasks is in it, and the lines run-qemu.sh must see.
struct Tail {
  bool dumped = false;
  std::vector<std::string> kept;
};

Tail ScanTail(std::string_view text) {
  Tail tail;
  bool header = false;
  bool task = false;
  for (std::string_view line : absl::StrSplit(text, '\n')) {
    // The echo of the sentinel of the key before may come first in the line.
    while (absl::StartsWith(line, kSentinelEcho)) {
      line.remove_prefix(kSentinelEcho.size());
    }
    line = WithoutKernelStamp(line);
    header = header || absl::StartsWith(line, kStateDumpBegin);
    task = task || absl::StartsWith(line, "task:");
    if (absl::StrContains(line, "LLVM Profile Error")) {
      tail.kept.emplace_back(line);
    }
  }
  tail.dumped = header && task;
  return tail;
}

// Makes `timed_out`, and beside it `timed_out`.at, a note of the size of `log`
// (what CutLogAtLimit reads).
// A log that cannot be measured has no note (its size is unknown, not 0, which
// would cut all of it) and so no keys.
absl::Status MarkTimedOut(std::string_view timed_out, std::string_view log) {
  absl::StatusOr<struct stat> size = syscalls::stat(log);
  if (!size.ok()) return size.status();
  absl::StatusOr<FileDescriptor> file =
      syscalls::open(timed_out, O_WRONLY | O_CREAT, kFileMode);
  if (!file.ok()) return file.status();
  return Note(absl::StrCat(timed_out, ".at"), absl::StrCat(size->st_size));
}

// The monotonic clock's time; InfiniteDuration() for a clock that cannot be
// read (logged): a deadline made of it is never reached, and the wait ends
// with the guest's answer or end, as without a deadline.
absl::Duration Monotonic() {
  absl::StatusOr<struct timespec> now =
      syscalls::clock_gettime(CLOCK_MONOTONIC);
  if (!now.ok()) {
    LOG(ERROR) << "sysrq: clock_gettime: " << now.status();
    return absl::InfiniteDuration();
  }
  return absl::DurationFromTimespec(*now);
}

// How long until `deadline` on the monotonic clock; InfiniteDuration() for
// no deadline or a clock that cannot be read.
absl::Duration TimeLeft(absl::Duration deadline) {
  absl::Duration now = Monotonic();
  if (now == absl::InfiniteDuration() || deadline == absl::InfiniteDuration()) {
    return absl::InfiniteDuration();
  }
  return deadline - now;
}

// The times `log` holds `text` (0 for a log that cannot be read).
size_t CountIn(std::string_view log, std::string_view text) {
  absl::StatusOr<std::string> contents = ReadProcFile(log);
  if (!contents.ok()) {
    LOG(ERROR) << "sysrq: reading " << log << ": " << contents.status();
    return 0;
  }
  size_t count = 0;
  for (size_t at = contents->find(text); at != std::string::npos;
       at = contents->find(text, at + text.size())) {
    ++count;
  }
  return count;
}

// Waits until `log` holds `text` more than `before` times, or the command ends
// (`parent_gone`, a pidfd of it, is readable) or `deadline` passes (a guest
// that never prints it: a lockup, a panic, a lost key; the deadline ends a run
// that is already a hang, so it decides what is kept of the dump, not the
// verdict). An inotify watch on the log wakes it for each write there; it is
// made anew each time, as its events are not read, and before the log is, so
// that no write between is missed. True if the log has it.
bool WaitForText(const FileDescriptor &parent_gone, std::string_view log,
                 std::string_view text, size_t before,
                 absl::Duration deadline) {
  for (;;) {
    absl::StatusOr<FileDescriptor> watch = syscalls::inotify_init1(0);
    if (!watch.ok()) {
      LOG(ERROR) << "sysrq: inotify_init1: " << watch.status();
      return false;
    }
    absl::StatusOr<int> added =
        syscalls::inotify_add_watch(*watch, log, IN_MODIFY);
    if (!added.ok()) {
      LOG(ERROR) << "sysrq: watching " << log << ": " << added.status();
      return false;
    }
    if (CountIn(log, text) > before) return true;
    std::array<syscalls::PollEntry, 2> entries = {
        syscalls::PollEntry{.fd = *watch, .events = POLLIN},
        syscalls::PollEntry{.fd = parent_gone, .events = POLLIN}};
    absl::Duration left = TimeLeft(deadline);
    if (left <= absl::ZeroDuration()) return false;
    absl::StatusOr<int> ready = syscalls::poll(entries, left);
    if (!ready.ok()) {
      LOG(ERROR) << "sysrq: poll: " << ready.status();
      return false;
    }
    if (entries[1].revents != 0) return false;
  }
}

// Waits until `log` has not been written for kQuietAfterTheDump, or the
// command ends or `deadline` passes: what follows a dump's end line (its busy
// pools) is read on. The clock decides how much is kept, never a verdict.
void WaitUntilQuiet(const FileDescriptor &parent_gone, std::string_view log,
                    absl::Duration deadline) {
  for (;;) {
    absl::StatusOr<FileDescriptor> watch = syscalls::inotify_init1(0);
    if (!watch.ok()) {
      LOG(ERROR) << "sysrq: inotify_init1: " << watch.status();
      return;
    }
    absl::StatusOr<int> added =
        syscalls::inotify_add_watch(*watch, log, IN_MODIFY);
    if (!added.ok()) {
      LOG(ERROR) << "sysrq: watching " << log << ": " << added.status();
      return;
    }
    std::array<syscalls::PollEntry, 2> entries = {
        syscalls::PollEntry{.fd = *watch, .events = POLLIN},
        syscalls::PollEntry{.fd = parent_gone, .events = POLLIN}};
    absl::Duration left = TimeLeft(deadline);
    if (left <= absl::ZeroDuration()) return;
    absl::StatusOr<int> ready =
        syscalls::poll(entries, std::min(left, kQuietAfterTheDump));
    if (!ready.ok()) {
      LOG(ERROR) << "sysrq: poll: " << ready.status();
      return;
    }
    if (*ready == 0 || entries[1].revents != 0) return;
  }
}

// Sends the keys on `keys` (kSysrqKeys), each after the answer to the one
// before is in `log` and the echo of the sentinel sent after that answer
// (sysrq_dump.h says why), reads on until the log is quiet after the last
// answer, which has the dump's end in front of it, and says which key got
// none if one did not, or no echo. The guest ending first (`parent_gone`) or
// `deadline` ends this.
void SendKeys(const FileDescriptor &keys, const FileDescriptor &parent_gone,
              std::string_view log, absl::Duration deadline) {
  for (const SysrqKey &step : kSysrqKeys) {
    size_t before = CountIn(log, step.answer);
    std::string bytes = BreakAndKey(step.key);
    absl::StatusOr<size_t> sent =
        syscalls::send(keys, bytes.data(), bytes.size(), MSG_NOSIGNAL);
    if (!sent.ok()) {
      LOG(ERROR) << "sysrq: the guest's keys were not sent: " << sent.status();
      return;
    }
    if (!WaitForText(parent_gone, log, step.answer, before, deadline)) {
      LOG(ERROR) << "sysrq: no answer to the key '" << step.key << "' (\""
                 << step.answer << "\" is not in the log)";
      return;
    }
    if (&step == &kSysrqKeys[std::size(kSysrqKeys) - 1]) break;
    size_t echoes = CountIn(log, kSentinelEcho);
    sent = syscalls::send(keys, &kSentinel, 1, MSG_NOSIGNAL);
    if (!sent.ok()) {
      LOG(ERROR) << "sysrq: the guest's keys were not sent: " << sent.status();
      return;
    }
    if (!WaitForText(parent_gone, log, kSentinelEcho, echoes, deadline)) {
      LOG(ERROR) << "sysrq: no echo of the sentinel after the key '" << step.key
                 << "' (\"" << kSentinelEcho << "\" is not in the log)";
      return;
    }
  }
  WaitUntilQuiet(parent_gone, log, deadline);
}

// Gathers QEMU's own state (qemu_monitor.h) from the monitor on `monitor` in a
// process of its own, as the monitor may answer late or never, and prints it
// in one piece once `keys_done` (the watcher's end of a socket, closed when it
// has the guest's last answer) is readable or QEMU has ended (`parent_gone`):
// the console is the log's pipe too, and a block in it among the kernel's
// bytes would hide an answer from the watcher. Its end is the command's.
[[noreturn]] void PrintQemuState(const FileDescriptor &monitor,
                                 const FileDescriptor &keys_done,
                                 const FileDescriptor &parent_gone) {
  std::string state;
  absl::Status gathered = QueryQemuState(monitor, state);
  if (!gathered.ok()) LOG(ERROR) << "sysrq: QEMU's state: " << gathered;
  std::array<syscalls::PollEntry, 2> entries = {
      syscalls::PollEntry{.fd = keys_done, .events = POLLIN},
      syscalls::PollEntry{.fd = parent_gone, .events = POLLIN}};
  absl::StatusOr<int> ready = syscalls::poll(entries, absl::InfiniteDuration());
  if (!ready.ok()) LOG(ERROR) << "sysrq: poll: " << ready.status();
  absl::PrintF("%s", state);
  static_cast<void>(std::fflush(stdout));
  syscalls::_exit(0);
}

// Starts the printer of QEMU's state; the pair's first end is the watcher's
// (closed to say the keys are done). Returns when the printer has said, on
// the pair, that it has its session (below): the kill at the limit must find
// it there, and the keys that bring the limit's dump are sent after. Without
// a printer (a failure, logged) nothing is printed.
std::optional<FileDescriptor> StartPrinter(const FileDescriptor &monitor,
                                           const FileDescriptor &parent_gone) {
  absl::StatusOr<std::pair<FileDescriptor, FileDescriptor>> done =
      syscalls::socketpair(AF_UNIX, SOCK_STREAM, 0);
  if (!done.ok()) {
    LOG(ERROR) << "sysrq: socketpair: " << done.status();
    return std::nullopt;
  }
  absl::StatusOr<pid_t> printer = syscalls::fork();
  if (!printer.ok()) {
    LOG(ERROR) << "sysrq: fork: " << printer.status();
    return std::nullopt;
  }
  if (*printer == 0) {
    done->first = FileDescriptor();
    // A session of its own: it prints after QEMU has ended, and the signal
    // that ends QEMU at the limit goes to the whole process group of the
    // command (GNU timeout's way), so the printer in it would be gone before
    // it wrote. The byte says it has the session, or (1) that it could not.
    char outcome = syscalls::setsid().ok() ? kSessionMade : kSessionNotMade;
    static_cast<void>(
        syscalls::send(done->second, &outcome, 1, MSG_NOSIGNAL).ok());
    PrintQemuState(monitor, done->second, parent_gone);
  }
  absl::StatusOr<std::string> said = ReadAvailable(done->first);
  if (!said.ok() || said->empty() || said->front() != kSessionMade) {
    LOG(ERROR) << "sysrq: the printer of QEMU's state has no session of its "
                  "own: the kill at the limit may take it";
  }
  return std::move(done->first);
}

// QEMU's threads (qemu_threads.h) read now: the lines of this sample, kept
// to print with the other's, as a print among the guest's bytes could hide an
// answer. `started` is the monotonic time the command started.
struct ThreadSample {
  int number = 0;
  absl::Duration wall;
  std::optional<double> stamp;
  std::vector<QemuThread> threads;
};

ThreadSample TakeThreadSample(int number, pid_t qemu, absl::Duration started,
                              std::string_view log) {
  ThreadSample sample = {.number = number, .wall = Monotonic() - started};
  absl::StatusOr<std::string> text = ReadProcFile(log);
  if (text.ok()) sample.stamp = LastGuestStamp(*text);
  absl::StatusOr<std::vector<QemuThread>> threads =
      ReadQemuThreads("/proc", qemu);
  if (threads.ok()) {
    sample.threads = *std::move(threads);
  } else {
    LOG(ERROR) << "sysrq: QEMU's threads: " << threads.status();
  }
  return sample;
}

// Prints the two samples in one piece, the second with its growth over the
// first.
void PrintThreadSamples(const ThreadSample &first, const ThreadSample &second) {
  std::vector<std::string> lines = QemuThreadLines(
      first.number, first.wall, first.stamp, first.threads, nullptr);
  for (std::string &line :
       QemuThreadLines(second.number, second.wall, second.stamp, second.threads,
                       &first.threads)) {
    lines.push_back(std::move(line));
  }
  std::string text;
  for (const std::string &line : lines) absl::StrAppend(&text, line, "\n");
  absl::PrintF("%s", text);
  static_cast<void>(std::fflush(stdout));
}

// Waits until the command ends (`parent_gone` is readable) or `deadline` on the
// monotonic clock passes; true if it has ended.
bool EndsBy(const FileDescriptor &parent_gone, absl::Duration deadline) {
  std::array<syscalls::PollEntry, 1> entries = {
      syscalls::PollEntry{.fd = parent_gone, .events = POLLIN}};
  absl::StatusOr<int> ready = syscalls::poll(
      entries, std::max(TimeLeft(deadline), absl::ZeroDuration()));
  if (!ready.ok()) LOG(ERROR) << "sysrq: poll: " << ready.status();
  return ready.ok() && *ready > 0;
}

// The watcher: SysrqWait(`limit`) after the start, unless `parent_gone` (a
// pidfd of the command) says the command has ended, makes `timed_out` and sends
// the keys on `keys`. A command that has not ended by `limit` (or, with no
// answer, `dump_allowance` later) is noted as killed and killed (SIGTERM).
// QEMU's state (from the monitor on `monitor`) and its threads are printed only
// once the command has ended or is to be killed: the guest still prints, and a
// line of its own must not be broken. Ends with the command.
[[noreturn]] void Watch(const FileDescriptor &keys,
                        const FileDescriptor &monitor,
                        const FileDescriptor &parent_gone, absl::Duration limit,
                        absl::Duration dump_allowance,
                        std::string_view timed_out, std::string_view log,
                        pid_t qemu, absl::Duration started) {
  auto events = syscalls::poll(
      parent_gone, POLLIN,
      static_cast<int>(absl::ToInt64Milliseconds(SysrqWait(limit))));
  if (events.ok() && *events == 0) {
    // The note first: if the guest is killed, what it prints from here is not
    // judged. With no note of the limit there is no cut, so no keys.
    absl::Status marked = MarkTimedOut(timed_out, log);
    if (marked.ok()) {
      ThreadSample first = TakeThreadSample(1, qemu, started, log);
      std::optional<FileDescriptor> keys_done =
          StartPrinter(monitor, parent_gone);
      absl::Duration end = Monotonic() + kBeforeLimit;
      SendKeys(keys, parent_gone, log, end + dump_allowance);
      ThreadSample second = TakeThreadSample(2, qemu, started, log);
      if (!EndsBy(parent_gone, end)) {
        // Without the note it is judged by its whole log, as if it had ended
        // by itself: it passes only if it had printed that its test passed.
        absl::Status noted = Note(absl::StrCat(timed_out, ".killed"), "1");
        if (!noted.ok()) LOG(ERROR) << "sysrq: noting the kill: " << noted;
      }
      keys_done.reset();
      PrintThreadSamples(first, second);
    } else {
      LOG(ERROR) << "sysrq: no limit noted, no keys: " << marked;
    }
    // The kill, at the limit and after the dump's end. A process that has gone
    // is not an error.
    static_cast<void>(syscalls::pidfd_send_signal(parent_gone, SIGTERM).ok());
    // The guest's keys are read as it takes them; the descriptor stays open
    // until the command ends.
    auto ended = syscalls::poll(parent_gone, POLLIN, INT_MAX);
    static_cast<void>(ended);
  }
  syscalls::_exit(0);
}

// The programs to try for `name`: itself with a slash in it, else its name in
// each directory of `path` (an empty one is the current directory).
std::vector<std::string> Candidates(std::string_view name,
                                    std::string_view path) {
  if (absl::StrContains(name, '/')) return {std::string(name)};
  std::vector<std::string> programs;
  for (std::string_view directory : absl::StrSplit(path, ':')) {
    programs.push_back(
        absl::StrCat(directory.empty() ? "." : directory, "/", name));
  }
  return programs;
}

}  // namespace

std::string BreakAndKey(char key) { return std::string{kMuxEscape, 'b', key}; }

int64_t DumpReadSeconds(std::string_view test_timeout) {
  int64_t bazel = 0;
  if (!absl::SimpleAtoi(test_timeout, &bazel) || bazel < 0) {
    bazel = kDefaultBazelLimitSeconds;
  }
  return std::max(bazel - GuestLimitSeconds(test_timeout) - kDumpSlackSeconds,
                  kMinimumDumpReadSeconds);
}

int64_t BazelEndSeconds(std::string_view test_timeout) {
  int64_t bazel = 0;
  if (!absl::SimpleAtoi(test_timeout, &bazel) || bazel < 0) {
    bazel = kDefaultBazelLimitSeconds;
  }
  return bazel - DumpReadSeconds(test_timeout);
}

int64_t GuestLimitSeconds(std::string_view test_timeout) {
  int64_t seconds = 0;
  if (!absl::SimpleAtoi(test_timeout, &seconds) || seconds < 0) {
    seconds = kDefaultBazelLimitSeconds;
  }
  return seconds - std::min(kTeardownMarginSeconds, seconds / kMarginDivisor);
}

absl::Duration SysrqWait(absl::Duration limit) {
  return limit > kNoDumpLimit ? limit - kBeforeLimit : absl::InfiniteDuration();
}

bool KillsAfterDump(absl::Duration limit) {
  return SysrqWait(limit) != absl::InfiniteDuration();
}

absl::Status ForgetLimit(std::string_view timed_out) {
  for (std::string_view suffix : {".at", ".dump", ".hung", ".killed"}) {
    absl::Status gone = syscalls::unlink(absl::StrCat(timed_out, suffix));
    if (!gone.ok() && !absl::IsNotFound(gone)) return gone;
  }
  return absl::OkStatus();
}

void NoteHang(std::string_view timed_out) {
  Note(absl::StrCat(timed_out, ".hung"), "1").IgnoreError();
}

namespace {

// Where to cut `text`, the log: after the last whole line within the limit,
// if `timed_out`.at notes that the limit passed (a line the limit falls in
// came after it); else after the verdict lines of a guest that found its own
// deadlock (deadlock_verdict.h); nullopt for no cut.
absl::StatusOr<std::optional<size_t>> CutOffset(
    std::string_view timed_out, const absl::StatusOr<std::string> &text) {
  std::optional<std::string> at = NoteAt(absl::StrCat(timed_out, ".at"));
  size_t limit = 0;
  if (at.has_value() && absl::SimpleAtoi(*at, &limit)) {
    if (!text.ok()) return text.status();
    if (text->size() <= limit) return std::nullopt;
    size_t last_newline =
        limit == 0 ? std::string::npos : text->rfind('\n', limit - 1);
    return last_newline == std::string::npos ? 0 : last_newline + 1;
  }
  std::optional<size_t> keep =
      text.ok() ? DeadlockKeepBytes(*text) : std::nullopt;
  if (keep.has_value() && *keep >= text->size()) return std::nullopt;
  return keep;
}

// Makes `text` the content of `path`, whole or not at all: written beside it
// and renamed over it.
absl::Status Rewrite(const std::string &path, std::string_view text) {
  std::string beside = absl::StrCat(path, ".judged");
  absl::StatusOr<FileDescriptor> file = BackingOpenat(
      DirFd::kCwd, beside, O_WRONLY | O_CREAT | O_TRUNC, kFileMode);
  if (!file.ok()) return file.status();
  while (!text.empty()) {
    absl::StatusOr<size_t> written =
        BackingWrite(*file, text.data(), text.size());
    if (!written.ok()) return written.status();
    if (*written == 0) {
      return InternalErrorBuilder() << "a write of no byte to " << beside;
    }
    text.remove_prefix(*written);
  }
  return BackingRenameat2(DirFd::kCwd, beside, DirFd::kCwd, path, 0);
}

// CutLogAtLimit for a guest that ended by itself after `timed_out` was noted.
// On an error the log is as it was: the dump's traces in it fail the run.
absl::Status DropDumpsTraces(std::string_view timed_out,
                             const std::string &log) {
  absl::Status forgotten = syscalls::unlink(timed_out);
  if (!forgotten.ok() && !absl::IsNotFound(forgotten)) return forgotten;
  absl::StatusOr<std::string> text = ReadProcFile(log);
  if (!text.ok()) return text.status();
  std::vector<std::string_view> lines = absl::StrSplit(*text, '\n');
  std::vector<bool> traces = StateDumpTraces(lines);
  std::vector<std::string_view> kept;
  for (size_t i = 0; i < lines.size(); ++i) {
    if (!traces[i]) kept.push_back(lines[i]);
  }
  if (kept.size() == lines.size()) return absl::OkStatus();
  return Rewrite(log, absl::StrJoin(kept, "\n"));
}

}  // namespace

absl::StatusOr<std::vector<std::string>> CutLogAtLimit(
    std::string_view timed_out, std::string_view log) {
  if (NoteAt(absl::StrCat(timed_out, ".at")).has_value() &&
      !NoteAt(absl::StrCat(timed_out, ".killed")).has_value()) {
    absl::Status dropped = DropDumpsTraces(timed_out, std::string(log));
    if (!dropped.ok()) return dropped;
    return std::vector<std::string>();
  }
  absl::StatusOr<std::string> text = ReadProcFile(log);
  absl::StatusOr<std::optional<size_t>> offset = CutOffset(timed_out, text);
  if (!offset.ok()) return offset.status();
  if (!offset->has_value()) return std::vector<std::string>();
  size_t cut = **offset;
  Tail tail = ScanTail(std::string_view(*text).substr(cut));
  if (tail.dumped) {
    absl::Status noted = Note(absl::StrCat(timed_out, ".dump"), "1");
    if (!noted.ok()) return noted;
  }
  absl::Status truncated = BackingTruncate(log, static_cast<off_t>(cut));
  if (!truncated.ok()) return truncated;
  return tail.kept;
}

bool HungAsExpected(std::string_view timed_out, std::string_view log,
                    std::string_view kernel_failure) {
  for (std::string_view suffix : {".at", ".dump", ".hung"}) {
    if (!NoteAt(absl::StrCat(timed_out, suffix)).has_value()) return false;
  }
  RE2 failure{re2::StringPiece(kernel_failure.data(), kernel_failure.size())};
  if (!failure.ok()) {
    LOG(ERROR) << "sysrq: KERNEL_FAIL_RE: " << failure.error();
    return false;
  }
  std::vector<std::string_view> lines = absl::StrSplit(log, '\n');
  bool ran = false;
  for (std::string_view line : lines) {
    if (RE2::PartialMatch(line, failure) ||
        absl::StartsWith(line, "DCFS-INVARIANT-VIOLATION ")) {
      return false;
    }
    ran = ran || absl::StrContains(line, "[ RUN      ]");
  }
  return ran;
}

int SysrqAt(absl::Duration limit, absl::Duration dump_allowance,
            std::string_view timed_out, std::string_view log,
            const std::vector<std::string> &command, std::string_view path) {
  absl::StatusOr<FileDescriptor> parent_gone =
      syscalls::pidfd_open(syscalls::getpid());
  if (!parent_gone.ok()) {
    LOG(ERROR) << "sysrq: pidfd_open: " << parent_gone.status();
    return kFailed;
  }
  absl::StatusOr<std::pair<FileDescriptor, FileDescriptor>> pair =
      syscalls::socketpair(AF_UNIX, SOCK_STREAM, 0);
  if (!pair.ok()) {
    LOG(ERROR) << "sysrq: socketpair: " << pair.status();
    return kFailed;
  }
  absl::StatusOr<std::pair<FileDescriptor, FileDescriptor>> monitor =
      syscalls::socketpair(AF_UNIX, SOCK_STREAM, 0);
  if (!monitor.ok()) {
    LOG(ERROR) << "sysrq: socketpair: " << monitor.status();
    return kFailed;
  }
  if (KillsAfterDump(limit)) {
    pid_t qemu = syscalls::getpid();
    absl::Duration started = Monotonic();
    absl::StatusOr<pid_t> child = syscalls::fork();
    if (!child.ok()) {
      LOG(ERROR) << "sysrq: fork: " << child.status();
      return kFailed;
    }
    if (*child == 0) {
      // QEMU's end of the socket is not the watcher's.
      pair->second = FileDescriptor();
      monitor->second = FileDescriptor();
      Watch(pair->first, monitor->first, *parent_gone, limit, dump_allowance,
            timed_out, log, qemu, started);
    }
  }
  // The pidfd is not needed again, and closes before the dup2s: it may have
  // the number of the descriptor 0 or kMonitorFd gets.
  *parent_gone = FileDescriptor();
  if (absl::Status moved = syscalls::dup2(pair->second, STDIN_FILENO);
      !moved.ok()) {
    LOG(ERROR) << "sysrq: dup2: " << moved;
    return kFailed;
  }
  // QEMU's monitor is the descriptor kMonitorFd.
  if (absl::Status moved = syscalls::dup2(monitor->second, kMonitorFd);
      !moved.ok()) {
    LOG(ERROR) << "sysrq: dup2: " << moved;
    return kFailed;
  }
  // execv does not search PATH: each directory of it is tried for a name with
  // no slash, as execvp does: on to the next for a program not there or one
  // that cannot be executed, until the last.
  absl::Status failed = absl::NotFoundError("no directory to look in");
  for (const std::string &program : Candidates(command[0], path)) {
    failed = syscalls::execv(program, command);
    if (!absl::IsNotFound(failed) && !absl::IsPermissionDenied(failed)) break;
  }
  LOG(ERROR) << "sysrq: exec " << command[0] << ": " << failed;
  return kCannotRun;
}

}  // namespace dcfs
