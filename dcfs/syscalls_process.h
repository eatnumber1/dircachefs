// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef DCFS_SYSCALLS_PROCESS_H_
#define DCFS_SYSCALLS_PROCESS_H_

#include <sched.h>
#include <sys/socket.h>
#include <sys/types.h>

#include <span>
#include <string>
#include <string_view>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "dcfs/fd.h"

namespace dcfs::syscalls {

// Process control, for the benchmark driver (bench/) and the mount.dcfs
// wrapper, which forks the daemon (tools/banned_symbols.txt allows execv from
// this library only). fork(2), execv(2) (returns only on failure; `argv[0]`
// is the program's name for itself, not searched for), waitpid(2) (returns
// the pid it reaped, 0 with WNOHANG when nothing changed), kill(2), dup2(2),
// pause(2), waitid(2), sched_setaffinity(2) and _exit(2). Also socket(2) and
// bind(2): the receiving end of the notifications a daemon sends through
// $NOTIFY_SOCKET (sd_notify(3)), which a supervisor makes; and connect(2), by
// which a daemonized dcfs reaches the syslog socket once, before its mount
// (dcfs/syslog_sink.h).
absl::StatusOr<pid_t> fork();
// clone3(2), which glibc does not wrap, as fork(2) is (exit_signal SIGCHLD,
// no flags) but at the pids `set_tid` names, the caller's own pid namespace's
// first, then each ancestor's (alloc_pid, kernel/pid.c (Linux v7.3-rc7)):
// the child's pid, 0 in the child. The child has the caller's one thread
// alone, so only a single-threaded caller may have it call what takes locks.
absl::StatusOr<pid_t> clone3(std::span<const pid_t> set_tid);
absl::Status execv(std::string_view path, std::span<const std::string> argv);
absl::StatusOr<pid_t> waitpid(pid_t pid, int *status, int options);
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
absl::Status pause();  // returns (EINTR) once a signal handler ran
// sched_setaffinity(2): sets the CPU affinity mask of thread or process `pid`
// (0 for the calling thread).
absl::Status sched_setaffinity(pid_t pid, const cpu_set_t &mask);
[[noreturn]] void _exit(int status);

}  // namespace dcfs::syscalls

#endif  // DCFS_SYSCALLS_PROCESS_H_
