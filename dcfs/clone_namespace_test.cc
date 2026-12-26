// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// InPrivateMountNamespace: what `body` runs in, what it gets back, and where
// the caller is after it (the failures of each call are clone_source_test's).
// The caller is a forked child: it leaves its own namespace and comes back.

#include "dcfs/clone_namespace.h"

#include <fcntl.h>
#include <sys/types.h>

#include <cerrno>
#include <string>
#include <string_view>

#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "bedrock/fd.h"
#include "bedrock/status.h"
#include "bedrock/syscalls.h"
#include "bedrock/syscalls_process.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOkAndHolds;

constexpr int kAsExpected = 0;
constexpr int kWrong = 1;
// chosen: the shift of a child's exit status in its wait status (wait(2),
// WEXITSTATUS).
constexpr int kExitStatusShift = 8;

ino_t MountNamespace() {
  absl::StatusOr<struct stat> st = syscalls::stat("/proc/thread-self/ns/mnt");
  return st.ok() ? st->st_ino : 0;
}

// In a child: `body` runs in another mount namespace than the caller's and
// reads the link of a descriptor of its own, its error comes back, and the
// caller is in its namespace again. `body` fails with EIO if all that held
// inside, and with ENOTSUP if not.
int RunInChild() {
  ino_t before = MountNamespace();
  absl::StatusOr<FileDescriptor> dir =
      syscalls::open("/", O_PATH | O_DIRECTORY);
  if (before == 0 || !dir.ok()) return kWrong;
  absl::StatusOr<FileDescriptor> failed = InPrivateMountNamespace(
      [&before, &dir](ReadFdLink read_link) -> absl::StatusOr<FileDescriptor> {
        std::string path = ProcFdPath(*dir);
        absl::StatusOr<std::string> target =
            read_link(std::string_view(path).substr(path.rfind('/') + 1));
        bool apart = MountNamespace() != before;
        return target.ok() && *target == "/" && apart
                   ? ErrnoToStatus(EIO, "the body ran apart")
                   : ErrnoToStatus(ENOTSUP, "the body did not");
      });
  if (StatusToErrno(failed.status()) != EIO) return kWrong;
  return MountNamespace() == before ? kAsExpected : kWrong;
}

TEST(CloneNamespaceTest, TheBodyRunsApartAndTheCallerComesBack) {
  ASSERT_OK_AND_ASSIGN(pid_t child, syscalls::fork());
  if (child == 0) syscalls::_exit(RunInChild());
  int status = -1;
  ASSERT_THAT(syscalls::waitpid(child, &status, 0), IsOkAndHolds(child));
  EXPECT_EQ(status, kAsExpected << kExitStatusShift);
}

}  // namespace
}  // namespace dcfs
