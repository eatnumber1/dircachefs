// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#ifndef BEDROCK_TESTONLY_PROCESS_H_
#define BEDROCK_TESTONLY_PROCESS_H_

#include <sys/types.h>

#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "bedrock/fd.h"

namespace bedrock {

// How a child ended, from the status waitpid(2) stored: "exited with status N"
// or "was killed by signal N", for a message.
std::string DescribeWaitStatus(int wait_status);

// Runs a command and waits for it, as system(3) does without a shell:
// `argv[0]` is the program's path (no PATH search), the rest its arguments;
// `argv` is not empty. OK if it exits 0; otherwise the Status names the
// command and how it ended (DescribeWaitStatus; "exited with status 127" if
// the program could not be executed). Its output goes to this process's.
absl::Status RunCommand(const std::vector<std::string> &argv);

// Runs a program of the new file `path`, a copy of the guest's /bin/busybox,
// which does nothing until EndProgram: its pid. While it runs the kernel
// refuses an open of the file for writing with ETXTBSY (include/linux/fs.h:
// get_write_access).
absl::StatusOr<pid_t> RunCopiedProgram(const std::string &path);

// Kills `pid`, a child, and waits for it.
absl::Status EndProgram(pid_t pid);

// Joins `thread`, whose tid is `tid`, and returns once /proc has no entry of
// it: a join returns as the kernel clears the tid, early in the thread's exit.
void JoinUntilGone(std::thread &thread, pid_t tid);

// The descriptors process `pid` has open on the file at `path`, lowest first:
// the entries of /proc/<pid>/fd that stat(2) follows to the same inode.
absl::StatusOr<std::vector<int>> DescriptorsOn(pid_t pid,
                                               std::string_view path);

// A Unix datagram socket bound to `path` (unix(7)), for a test that stands in
// for the peer a daemon notifies through $NOTIFY_SOCKET (sd_notify(3)). The
// socket file stays at `path` until the caller unlinks it. InvalidArgument if
// `path` does not fit sockaddr_un's sun_path; otherwise bind(2)'s errno.
absl::StatusOr<FileDescriptor> BoundUnixDatagramSocket(std::string_view path);

// A descriptor of a new user namespace in which uid 0 and gid 0 are `outside`
// in this process's, for an idmapped mount (MOUNT_ATTR_IDMAP). A child
// unshares it and waits; the descriptor keeps the namespace once the child is
// reaped, which it is on every return.
absl::StatusOr<FileDescriptor> UserNamespaceMappingRootTo(uid_t outside);

// The same with `map` as its uid_map and its gid_map: a line for each run of
// ids, "INSIDE OUTSIDE COUNT\n".
absl::StatusOr<FileDescriptor> UserNamespaceWithMap(std::string_view map);

}  // namespace bedrock

// Code in namespace dcfs writes these names unqualified.
namespace dcfs {
// NOLINTNEXTLINE(google-build-using-namespace): they moved out of dcfs.
using namespace bedrock;
}  // namespace dcfs

#endif  // BEDROCK_TESTONLY_PROCESS_H_
