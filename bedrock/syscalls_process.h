// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef BEDROCK_SYSCALLS_PROCESS_H_
#define BEDROCK_SYSCALLS_PROCESS_H_

#include <sched.h>
#include <sys/socket.h>
#include <sys/types.h>

#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/base/nullability.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/fd.h"

namespace bedrock::syscalls {

// Process control, for the benchmark driver (bench/) and the mount.dcfs
// wrapper, which forks the daemon (tools/banned_symbols.txt allows execv from
// this library only). fork(2), execv(2) (returns only on failure; `argv[0]`
// is the program's name for itself, not searched for), waitpid(2) (returns
// the pid it reaped, 0 with WNOHANG when nothing changed), kill(2), dup2(2),
// pause(2), waitid(2), sched_setaffinity(2), sched_getaffinity(2) and
// _exit(2). Also socket(2) and bind(2): the receiving end of the notifications
// a daemon sends through $NOTIFY_SOCKET (sd_notify(3)), which a supervisor
// makes; and connect(2), by which a daemonized dcfs reaches the syslog socket
// once, before its mount (dcfs/syslog_sink.h).
absl::StatusOr<pid_t> fork();
// clone3(2), which glibc does not wrap, as fork(2) is (exit_signal SIGCHLD,
// no flags) but at the pids `set_tid` names, the caller's own pid namespace's
// first, then each ancestor's (alloc_pid, kernel/pid.c (Linux v7.3-rc7)):
// the child's pid, 0 in the child. The child has the caller's one thread
// alone, so only a single-threaded caller may have it call what takes locks.
// Pinned: Clone3FactsTest.SetTidNamesTheInnermostNamespaceFirst
// Pinned: SyscallsProcessTest.Clone3AtATakenPidIsEexist
absl::StatusOr<pid_t> clone3(std::span<const pid_t> set_tid);
absl::Status execv(std::string_view path, std::span<const std::string> argv);
// execve(2): as execv, with the new program's whole environment, each entry
// `NAME=value`. Returns only on failure.
absl::Status execve(std::string_view path, std::span<const std::string> argv,
                    std::span<const std::string> envp);

// What a child does between fork(2) and exec, made before the fork so that
// the child allocates nothing and takes no lock: copies of the program's
// path, argument array and whole environment (each entry `NAME=value`), as
// the null-ended arrays execve(2) takes, and of the directory to enter. The
// child calls Enter, then Exec: both are plain system calls, async-signal-safe
// (fork(2), "async-signal-safe functions"). Neither copies nor moves, the
// arrays pointing into the object.
class ExecPlan {
 public:
  ExecPlan(std::string_view path, std::span<const std::string> argv,
           std::span<const std::string> envp, std::string_view directory);
  ExecPlan(const ExecPlan &) = delete;
  ExecPlan &operator=(const ExecPlan &) = delete;
  ExecPlan(ExecPlan &&) = delete;
  ExecPlan &operator=(ExecPlan &&) = delete;
  ~ExecPlan();

  // chdir(2) to the directory, if there is one: 0, or the errno.
  int Enter() const;
  // execve(2): returns only on failure, with its errno.
  int Exec() const;

 private:
  struct Image;
  absl_nonnull std::unique_ptr<Image> image_;
};

// One step posix_spawn(3) takes in the child before the program runs, in
// the order given (posix_spawn_file_actions_addchdir_np, _addopen and
// _adddup2 of posix_spawn_file_actions_init(3)).
struct SpawnAction {
  enum class Kind { kChdir, kOpen, kDup2 };

  // The child starts in the directory `path`.
  static SpawnAction Chdir(std::string path) {
    return {.kind = Kind::kChdir, .path = std::move(path)};
  }
  // The child's descriptor `target` is `path` opened with `flags` and `mode`.
  static SpawnAction Open(int target, std::string path, int flags,
                          mode_t mode) {
    return {.kind = Kind::kOpen,
            .path = std::move(path),
            .target = target,
            .flags = flags,
            .mode = mode};
  }
  // The child's descriptor `target` is a copy of the caller's `source`.
  static SpawnAction Dup2(int source, int target) {
    return {.kind = Kind::kDup2, .target = target, .source = source};
  }

  Kind kind;
  std::string path = {};
  int target = -1;
  int flags = 0;
  mode_t mode = 0;
  int source = -1;
};

// posix_spawn(3) of the program at `path` (not searched for): the child's
// pid. `argv` and `envp` are as execve's. The error is the one the child's
// start reports (a program that cannot be executed, a directory that cannot
// be entered, a file that cannot be opened).
absl::StatusOr<pid_t> posix_spawn(std::string_view path,
                                  std::span<const SpawnAction> actions,
                                  std::span<const std::string> argv,
                                  std::span<const std::string> envp);
absl::StatusOr<pid_t> waitpid(pid_t pid, int *absl_nullable status,
                              int options);
// What waitid(2) reports of a child: si_pid (0 when WNOHANG found nothing to
// report), si_code (CLD_EXITED, CLD_KILLED or CLD_DUMPED) and si_status (the
// exit status, or the signal that ended the child).
struct WaitIdResult {
  pid_t pid;
  int code;
  int status;
};

// waitid(2) of the child `pid`. WNOWAIT leaves the child to be waited for
// again.
absl::StatusOr<WaitIdResult> waitid(pid_t pid, int options);
absl::Status kill(pid_t pid, int sig);
// socket(2) with SOCK_CLOEXEC added to `type`.
absl::StatusOr<FileDescriptor> socket(int domain, int type, int protocol);
// bind(2): `length` is the address size, as specified by its address family.
absl::Status bind(const FileDescriptor &fd, const sockaddr &address,
                  socklen_t length);
// connect(2): `length` is the address size, as specified by its address
// family.
absl::Status connect(const FileDescriptor &fd, const sockaddr &address,
                     socklen_t length);
// `newfd` is the number the copy gets (STDOUT_FILENO), not a descriptor held.
absl::Status dup2(const FileDescriptor &oldfd, int newfd);
// dup2(2) onto a descriptor held: `newfd` keeps its number, and its owner
// closes it, but it refers to what `oldfd` does from now on (the open file
// it referred to loses this descriptor: closed, as dup2 closes it).
absl::Status dup2(const FileDescriptor &oldfd, const FileDescriptor &newfd);
absl::Status pause();  // returns (EINTR) once a signal handler ran
// shutdown(2) of `how`, SHUT_RD or its like. After SHUT_RD of a stream socket
// of AF_UNIX the peer's sends fail with EPIPE, and reads give what it had sent
// by then and after that the end (net/unix/af_unix.c, Linux v7.3-rc7:
// unix_stream_sendmsg and unix_stream_read_generic look at RCV_SHUTDOWN).
// Pinned: SyscallsProcessTest.ShutdownOfTheReaderKeepsWhatWasSent
absl::Status shutdown(const FileDescriptor &fd, int how);
// sched_setaffinity(2): sets the CPU affinity mask of thread or process `pid`
// (0 for the calling thread).
absl::Status sched_setaffinity(pid_t pid, const cpu_set_t &mask);
// sched_getaffinity(2): the CPUs thread or process `pid` (0 for the calling
// thread) may run on. EINVAL on a kernel built for more CPUs than a cpu_set_t
// holds, CPU_SETSIZE.
absl::StatusOr<cpu_set_t> sched_getaffinity(pid_t pid);
// sched_setscheduler(2): the policy and static priority of thread or process
// `pid` (0 for the calling thread): SCHED_FIFO or SCHED_RR with a priority
// from 1 up makes a thread run in preference to any ordinary one.
absl::Status sched_setscheduler(pid_t pid, int policy, int priority);
[[noreturn]] void _exit(int status);
// _Exit(3): ends the process as _exit does. Only the exit that follows a
// failed credential restore (backing.cc) calls it; a forked child calls _exit.
// The name is libc's, which -Wreserved-identifier cannot know.
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wreserved-identifier"
[[noreturn]] void _Exit(int status);
#pragma clang diagnostic pop

}  // namespace bedrock::syscalls

// Code in namespace dcfs writes these names unqualified.
namespace dcfs {
// NOLINTNEXTLINE(google-build-using-namespace): they moved out of dcfs.
using namespace bedrock;
namespace syscalls {
// NOLINTNEXTLINE(google-build-using-namespace): they moved out of dcfs.
using namespace bedrock::syscalls;
}  // namespace syscalls
}  // namespace dcfs

#endif  // BEDROCK_SYSCALLS_PROCESS_H_
