// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The program lane_sandbox_guest_test runs inside the sandbox, to see what the
// sandbox shows it. One subcommand per question, one line per answer on
// standard output:
//   exists PATH...   `PATH yes` or `PATH no`
//   list DIR         the names in DIR, one per line
//   write PATH       opens PATH for writing, creating it: `write ok` or
//                    `write ERRNO` (the number)
//   make-and-write PATH
//                    makes the missing directories above PATH (mkdir -p),
//                    `mkdir ERRNO` if one cannot be made, then as `write`: one
//                    process, since every run has a new HOME tmpfs
//   read PATH        the contents of PATH
//   open PATH        opens PATH for reading and reads a byte: `open ok chr
//                    MAJOR:MINOR` for a character device (`open ok other`
//                    for anything else) or `open ERRNO` (the number)
//   readlink PATH    the target of the symbolic link PATH
//   owner PATH       `UID GID` of the file PATH (stat(2), so a link's target)
//   env              the environment, `NAME=VALUE` lines
//   runas UID GID PROGRAM [ARG...]
//                    drops to the ids, with no supplementary group, and
//                    executes PROGRAM (argv[0] its own path): how the guest
//                    test runs the launcher as an ordinary user
//   daemon           `ready app=PID daemon=PID` (pids as this process sees
//                    them) once a daemonized grandchild is running; then waits
//                    for a signal
//   catch-term RUN_MARKER TERM_MARKER
//                    creates RUN_MARKER, prints `ready`, then waits; on
//                    SIGTERM it creates TERM_MARKER and exits 0: a file is
//                    what a payload that saw the signal leaves
//   statvfs PATH     statvfs(3) on PATH: `statvfs ro` or `statvfs rw`
//   connect PATH     connects a Unix stream socket to PATH: `connect ok` or
//                    `connect ERRNO` (the number)
// The BUILD rule links it with fully_static_link (except under a sanitizer):
// the sandbox shows it /usr, and no dynamic loader or library of the guest.

#include <fcntl.h>
// include-cleaner looks for sigaction and SIGTERM in <signal.h>, not <csignal>.
// NOLINTNEXTLINE(modernize-deprecated-headers): the declarations' header
#include <signal.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/sysmacros.h>
#include <sys/un.h>
#include <unistd.h>

#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/status_macros.h"
#include "absl/status/statusor.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_format.h"
#include "absl/strings/str_split.h"
#include "dcfs/backing_syscalls.h"
#include "dcfs/fd.h"
#include "dcfs/status.h"
#include "dcfs/syscalls.h"
#include "dcfs/syscalls_process.h"
#include "dcfs/testonly/files.h"

namespace {

using dcfs::FileDescriptor;
namespace syscalls = dcfs::syscalls;

// What the daemon tells its parent: its pid in decimal, which has at most 7
// digits (pid_max is at most 2^22 = 4194304, proc_sys_kernel(5)).
constexpr size_t kPidTextBytes = 8;

// The mode a file `write` creates gets.
constexpr mode_t kCreatedMode = 0600;

absl::Status Exists(const std::vector<std::string_view> &paths) {
  for (std::string_view path : paths) {
    absl::PrintF("%s %s\n", path, syscalls::stat(path).ok() ? "yes" : "no");
  }
  return absl::OkStatus();
}

absl::Status List(std::string_view dir) {
  ASSIGN_OR_RETURN(std::vector<std::string> names,
                   dcfs::testonly::ListDirectory(dir));
  for (const std::string &name : names) absl::PrintF("%s\n", name);
  return absl::OkStatus();
}

absl::Status Write(std::string_view path) {
  absl::StatusOr<FileDescriptor> fd =
      syscalls::open(path, O_WRONLY | O_CREAT, kCreatedMode);
  if (fd.ok()) {
    absl::PrintF("write ok\n");
  } else {
    absl::PrintF("write %d\n", dcfs::StatusToErrno(fd.status()));
  }
  return absl::OkStatus();
}

// The mode `make-and-write` makes a directory with.
constexpr mode_t kMadeDirectoryMode = 0700;

absl::Status MakeAndWrite(std::string_view path) {
  std::string made;
  std::vector<std::string_view> parts =
      absl::StrSplit(path.substr(1), '/', absl::SkipEmpty());
  for (size_t i = 0; i + 1 < parts.size(); ++i) {
    absl::StrAppend(&made, "/", parts[i]);
    absl::Status status = syscalls::mkdir(made, kMadeDirectoryMode);
    if (!status.ok() && dcfs::StatusToErrno(status) != EEXIST) {
      absl::PrintF("mkdir %d\n", dcfs::StatusToErrno(status));
      return absl::OkStatus();
    }
  }
  return Write(path);
}

absl::Status Read(std::string_view path) {
  ASSIGN_OR_RETURN(std::string contents,
                   dcfs::testonly::ReadFileToString(path));
  absl::PrintF("%s", contents);
  return absl::OkStatus();
}

absl::Status Open(std::string_view path) {
  absl::StatusOr<FileDescriptor> fd = syscalls::open(path, O_RDONLY);
  if (!fd.ok()) {
    absl::PrintF("open %d\n", dcfs::StatusToErrno(fd.status()));
    return absl::OkStatus();
  }
  ASSIGN_OR_RETURN(struct stat st, dcfs::backing::Fstat(*fd));
  char byte = 0;
  absl::StatusOr<size_t> got = dcfs::backing::Read(*fd, &byte, sizeof(byte));
  if (!got.ok()) {
    absl::PrintF("open %d\n", dcfs::StatusToErrno(got.status()));
  } else if (S_ISCHR(st.st_mode)) {
    absl::PrintF("open ok chr %u:%u\n", major(st.st_rdev), minor(st.st_rdev));
  } else {
    absl::PrintF("open ok other\n");
  }
  return absl::OkStatus();
}

absl::Status Readlink(std::string_view path) {
  ASSIGN_OR_RETURN(std::string target, syscalls::readlink(path));
  absl::PrintF("%s\n", target);
  return absl::OkStatus();
}

absl::Status Owner(std::string_view path) {
  ASSIGN_OR_RETURN(struct stat st, syscalls::stat(path));
  absl::PrintF("%u %u\n", st.st_uid, st.st_gid);
  return absl::OkStatus();
}

absl::Status Statvfs(std::string_view path) {
  struct statvfs st = {};
  if (statvfs(std::string(path).c_str(), &st) != 0) {
    return dcfs::ErrnoToStatus(errno, "statvfs");
  }
  absl::PrintF("statvfs %s\n", (st.f_flag & ST_RDONLY) != 0 ? "ro" : "rw");
  return absl::OkStatus();
}

// Whether a Unix stream socket connects to `path`: what a mistaken `docker`
// or `systemctl` would do to a host service's socket. A socket file that is
// only read-only is still connectable, so the answer is the sandbox's own.
absl::Status Connect(std::string_view path) {
  struct sockaddr_un address = {};
  if (path.size() >= sizeof(address.sun_path)) {
    return absl::InvalidArgumentError("socket path too long");
  }
  address.sun_family = AF_UNIX;
  path.copy(address.sun_path, path.size());
  int sock = ::socket(AF_UNIX, SOCK_STREAM, 0);
  if (sock < 0) return dcfs::ErrnoToStatus(errno, "socket");
  int result = ::connect(sock, reinterpret_cast<struct sockaddr *>(&address),
                         sizeof(address));
  int error = errno;
  ::close(sock);
  if (result == 0) {
    absl::PrintF("connect ok\n");
  } else {
    absl::PrintF("connect %d\n", error);
  }
  return absl::OkStatus();
}

// UID, GID and the program, at least.
constexpr size_t kRunAsMinimumArguments = 3;

// Drops to the ids and executes the program. The groups first, with the
// supplementary groups: after the user id is dropped the process may no longer
// change them (setresuid(2), setgroups(2): CAP_SETGID).
absl::Status RunAs(const std::vector<std::string_view> &args) {
  uint32_t uid = 0;
  uint32_t gid = 0;
  if (args.size() < kRunAsMinimumArguments ||
      !absl::SimpleAtoi(args[0], &uid) || !absl::SimpleAtoi(args[1], &gid)) {
    return absl::InvalidArgumentError("usage: runas UID GID PROGRAM [ARG...]");
  }
  RETURN_IF_ERROR(syscalls::setgroups({}));
  RETURN_IF_ERROR(syscalls::setresgid(gid, gid, gid));
  RETURN_IF_ERROR(syscalls::setresuid(uid, uid, uid));
  std::vector<std::string> argv(args.begin() + 2, args.end());
  return syscalls::execv(argv[0], argv);
}

// /proc/self/environ holds the NAME=VALUE entries, each ended by a NUL
// (proc_pid_environ(5)).
absl::Status Env() {
  ASSIGN_OR_RETURN(std::string environment,
                   dcfs::testonly::ReadFileToString("/proc/self/environ"));
  for (std::string_view entry :
       absl::StrSplit(environment, '\0', absl::SkipEmpty())) {
    absl::PrintF("%s\n", entry);
  }
  return absl::OkStatus();
}

// Leaves a grandchild that is in its own session and whose parent has gone,
// the way a daemon is made: it is reparented to the sandbox's pid 1.
absl::Status Daemon() {
  ASSIGN_OR_RETURN(auto ready, syscalls::socketpair(AF_UNIX, SOCK_STREAM, 0));
  ASSIGN_OR_RETURN(pid_t middle, syscalls::fork());
  if (middle == 0) {
    absl::StatusOr<pid_t> daemon = syscalls::fork();
    if (!daemon.ok()) syscalls::_exit(1);
    if (*daemon != 0) syscalls::_exit(0);
    if (!syscalls::setsid().ok()) syscalls::_exit(1);
    std::string pid = absl::StrCat(syscalls::getpid());
    if (!dcfs::backing::Write(ready.second, pid.data(), pid.size()).ok()) {
      syscalls::_exit(1);
    }
    while (true) syscalls::pause().IgnoreError();
  }
  int wait_status = 0;
  RETURN_IF_ERROR(syscalls::waitpid(middle, &wait_status, 0).status());
  // Blocks until the daemon says it runs: the event, not a delay.
  char buf[kPidTextBytes];
  ASSIGN_OR_RETURN(size_t length,
                   dcfs::backing::Read(ready.first, buf, sizeof(buf)));
  absl::PrintF("ready app=%d daemon=%s\n", syscalls::getpid(),
               std::string_view(buf, length));
  if (std::fflush(stdout) != 0) return absl::InternalError("fflush failed");
  while (true) syscalls::pause().IgnoreError();
}

// The path catch-term's handler creates: argv's own string, set before the
// handler is installed and read only by it.
// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables)
std::string_view g_term_marker;

// Creates the marker and ends: the one thing the payload does with a SIGTERM.
void OnTerm(int /*signal*/) {
  syscalls::open(g_term_marker, O_WRONLY | O_CREAT, kCreatedMode).IgnoreError();
  syscalls::_exit(0);
}

// Waits with a SIGTERM handler that leaves a file at `term_marker`.
absl::Status CatchTerm(std::string_view run_marker,
                       std::string_view term_marker) {
  RETURN_IF_ERROR(
      syscalls::open(run_marker, O_WRONLY | O_CREAT, kCreatedMode).status());
  g_term_marker = term_marker;
  struct sigaction action = {};
  action.sa_handler = OnTerm;
  if (sigaction(SIGTERM, &action, nullptr) != 0) {
    return absl::InternalError("sigaction failed");
  }
  absl::PrintF("ready\n");
  if (std::fflush(stdout) != 0) return absl::InternalError("fflush failed");
  while (true) syscalls::pause().IgnoreError();
}

// The answer of the subcommand `args[0]` with the arguments after it.
absl::Status Dispatch(const std::vector<std::string_view> &args) {
  if (args.empty()) {
    return absl::InvalidArgumentError("usage: see the file header");
  }
  std::string_view command = args[0];
  std::vector<std::string_view> rest(args.begin() + 1, args.end());
  if (command == "exists") {
    return Exists(rest);
  }
  if (command == "runas") {
    return RunAs(rest);
  }
  if (command == "env") {
    return Env();
  }
  if (command == "daemon") {
    return Daemon();
  }
  if (rest.size() != 1) {
    return absl::InvalidArgumentError("usage: see the file header");
  }
  if (command == "list") {
    return List(rest[0]);
  }
  if (command == "write") {
    return Write(rest[0]);
  }
  if (command == "make-and-write") {
    return MakeAndWrite(rest[0]);
  }
  if (command == "read") {
    return Read(rest[0]);
  }
  if (command == "open") {
    return Open(rest[0]);
  }
  if (command == "owner") {
    return Owner(rest[0]);
  }
  if (command == "readlink") {
    return Readlink(rest[0]);
  }
  if (command == "statvfs") {
    return Statvfs(rest[0]);
  }
  if (command == "connect") {
    return Connect(rest[0]);
  }
  return absl::InvalidArgumentError("usage: see the file header");
}

}  // namespace

// `catch-term RUN_MARKER TERM_MARKER` and its program name: the one subcommand
// that takes the raw arguments (the handler keeps it), so it is chosen before
// Dispatch.
constexpr int kCatchTermArguments = 4;
constexpr size_t kCatchTermRunMarkerIndex = 2;
constexpr size_t kCatchTermTermMarkerIndex = 3;

// NOLINTNEXTLINE(bugprone-exception-escape): only std::bad_alloc can escape.
int main(int argc, char **argv) {
  absl::Status status =
      (argc == kCatchTermArguments && std::string_view(argv[1]) == "catch-term")
          ? CatchTerm(argv[kCatchTermRunMarkerIndex],
                      argv[kCatchTermTermMarkerIndex])
          : Dispatch(std::vector<std::string_view>(argv + 1, argv + argc));
  if (std::fflush(stdout) != 0 && status.ok()) {
    status = absl::InternalError("fflush failed");
  }
  if (!status.ok()) {
    absl::FPrintF(stderr, "lane_sandbox_probe: %s\n", status.ToString());
    return 1;
  }
  return 0;
}
