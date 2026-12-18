// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/sysrq_dump.h"

#include <fcntl.h>
#include <sys/inotify.h>
#include <sys/poll.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <unistd.h>

#include <array>
#include <climits>
#include <cstddef>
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
#include "absl/strings/str_split.h"
#include "absl/time/time.h"
#include "dcfs/backing_syscalls.h"
#include "dcfs/fd.h"
#include "dcfs/proc_file.h"
#include "dcfs/syscalls.h"
#include "dcfs/syscalls_process.h"
#include "re2/re2.h"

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
constexpr absl::Duration kNoDumpLimit = absl::Seconds(20);
constexpr absl::Duration kBeforeLimit = absl::Seconds(10);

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
  bool blocked = false;
  bool task = false;
  for (std::string_view line : absl::StrSplit(text, '\n')) {
    blocked = blocked || absl::StartsWith(line, "sysrq: Show Blocked");
    task = task || absl::StartsWith(line, "task:");
    if (absl::StrContains(line, "LLVM Profile Error")) {
      tail.kept.emplace_back(line);
    }
  }
  tail.dumped = blocked && task;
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

// Waits until `log` has `reply`, or the command ends (`parent_gone`, a pidfd
// of it, is readable). An inotify watch on the log wakes it for each write
// there; it is made anew each time, as its events are not read, and before
// the log is, so that no write between is missed. True if the log has it.
bool WaitForReply(const FileDescriptor &parent_gone, std::string_view log,
                  std::string_view reply) {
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
    absl::StatusOr<std::string> text = ReadProcFile(log);
    if (text.ok() && absl::StrContains(*text, reply)) return true;
    std::array<syscalls::PollEntry, 2> entries = {
        syscalls::PollEntry{.fd = *watch, .events = POLLIN},
        syscalls::PollEntry{.fd = parent_gone, .events = POLLIN}};
    absl::StatusOr<int> ready =
        syscalls::poll(entries, absl::InfiniteDuration());
    if (!ready.ok()) {
      LOG(ERROR) << "sysrq: poll: " << ready.status();
      return false;
    }
    if (entries[1].revents != 0) return false;
  }
}

// Sends the keys on `keys`, each after the kernel's reply to the one before in
// `log`: the serial port reports a BREAK with the character it arrives with,
// so a BREAK that comes with others in its FIFO is read as a NUL. The guest
// ending first (`parent_gone`) ends this.
void SendKeys(const FileDescriptor &keys, const FileDescriptor &parent_gone,
              std::string_view log) {
  for (char key : kSysrqKeys) {
    std::string bytes = BreakAndKey(key);
    absl::StatusOr<size_t> sent =
        syscalls::send(keys, bytes.data(), bytes.size(), MSG_NOSIGNAL);
    if (!sent.ok()) {
      LOG(ERROR) << "sysrq: the guest's keys were not sent: " << sent.status();
      return;
    }
    if (!WaitForReply(parent_gone, log, SysrqReply(key))) return;
  }
}

// The watcher: after `wait`, unless `parent_gone` (a pidfd of the command)
// says the command has ended, makes `timed_out` and sends the keys on `keys`;
// ends with the command.
[[noreturn]] void Watch(const FileDescriptor &keys,
                        const FileDescriptor &parent_gone, absl::Duration wait,
                        std::string_view timed_out, std::string_view log) {
  auto events = syscalls::poll(
      parent_gone, POLLIN, static_cast<int>(absl::ToInt64Milliseconds(wait)));
  if (events.ok() && *events == 0) {
    // The verdict first: what the guest prints from here is not judged. With
    // no note of the limit there is no cut, so no keys.
    absl::Status marked = MarkTimedOut(timed_out, log);
    if (marked.ok()) {
      SendKeys(keys, parent_gone, log);
    } else {
      LOG(ERROR) << "sysrq: no limit noted, no keys: " << marked;
    }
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

std::string_view SysrqReply(char key) {
  switch (key) {
    case '9':
      return "sysrq: Loglevel set to 9";
    case 'w':
      return "sysrq: Show Blocked State";
    case 't':
      return "sysrq: Show State";
    case '3':
      return "sysrq: Loglevel set to 3";
    default:
      return "";
  }
}

absl::Duration SysrqWait(absl::Duration limit) {
  return limit > kNoDumpLimit ? limit - kBeforeLimit : absl::InfiniteDuration();
}

absl::Status ForgetLimit(std::string_view timed_out) {
  for (std::string_view suffix : {".at", ".dump", ".hung"}) {
    absl::Status gone = syscalls::unlink(absl::StrCat(timed_out, suffix));
    if (!gone.ok() && !absl::IsNotFound(gone)) return gone;
  }
  return absl::OkStatus();
}

void NoteHang(std::string_view timed_out) {
  Note(absl::StrCat(timed_out, ".hung"), "1").IgnoreError();
}

absl::StatusOr<std::vector<std::string>> CutLogAtLimit(
    std::string_view timed_out, std::string_view log) {
  std::optional<std::string> at = NoteAt(absl::StrCat(timed_out, ".at"));
  size_t limit = 0;
  if (!at.has_value() || !absl::SimpleAtoi(*at, &limit)) {
    return std::vector<std::string>();
  }
  absl::StatusOr<std::string> text = ReadProcFile(log);
  if (!text.ok()) return text.status();
  if (text->size() <= limit) return std::vector<std::string>();
  // Whole lines only: a line the limit falls in came after it.
  size_t last_newline =
      limit == 0 ? std::string::npos : text->rfind('\n', limit - 1);
  size_t cut = last_newline == std::string::npos ? 0 : last_newline + 1;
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

int SysrqAt(absl::Duration limit, std::string_view timed_out,
            std::string_view log, const std::vector<std::string> &command,
            std::string_view path) {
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
  if (SysrqWait(limit) != absl::InfiniteDuration()) {
    absl::StatusOr<pid_t> child = syscalls::fork();
    if (!child.ok()) {
      LOG(ERROR) << "sysrq: fork: " << child.status();
      return kFailed;
    }
    if (*child == 0) {
      // QEMU's end of the socket is not the watcher's.
      pair->second = FileDescriptor();
      Watch(pair->first, *parent_gone, SysrqWait(limit), timed_out, log);
    }
  }
  if (absl::Status moved = syscalls::dup2(pair->second, STDIN_FILENO);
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
