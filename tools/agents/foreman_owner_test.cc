// SPDX-License-Identifier: MIT
// The run owner when the kernel will not let it reap a child that has
// exited: the run must still end and release the lane.
#include "tools/agents/foreman_owner.h"

#include <sys/types.h>

#include <string>
#include <utility>

#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "dcfs/syscalls.h"
#include "dcfs/testonly/assert_ok_and_assign.h"
#include "dcfs/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/agents/foreman.pb.h"
#include "tools/agents/foreman_journal.h"

namespace dcfs::foreman {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::StatusIs;
using ::testing::HasSubstr;

// waitid(2) of a child the kernel has already reaped (the process ignores
// SIGCHLD): ECHILD, while the child's pidfd still says it exited.
absl::StatusOr<pid_t> WaitFindsNoChild(pid_t /*pid*/, int /*options*/) {
  return absl::FailedPreconditionError("waitid: No child processes");
}

TEST(OwnerTest, ARunWhoseChildCannotBeReapedStillEndsAndRecordsTheExit) {
  ASSERT_OK_AND_ASSIGN(std::string run_dir,
                       syscalls::mkdtemp("/tmp/owner.XXXXXX"));
  ASSERT_THAT(syscalls::mkdir(run_dir + "/control", 0755), IsOk());
  ASSERT_OK_AND_ASSIGN(Journal journal,
                       Journal::OpenFile(run_dir + "/journal.jsonl",
                                         Journal::Open::kCreate));
  LaunchSpec launch;
  launch.set_worker_command("true");
  launch.set_reviewer_command("true");

  EXPECT_THAT(RunOwner(launch, run_dir, std::move(journal), WaitFindsNoChild),
              StatusIs(absl::StatusCode::kFailedPrecondition,
                       HasSubstr("No child processes")));

  // The exit the pidfd reported is recorded though the reap failed, and the
  // run released the lane instead of polling the same pidfd again.
  ASSERT_OK_AND_ASSIGN(std::string text, testonly::ReadFileToString(
                                             run_dir + "/journal.jsonl"));
  EXPECT_THAT(text, HasSubstr("[\"exit\",1,\"worker\""));
  EXPECT_THAT(text, HasSubstr("[\"release\",1,"));
  testonly::RemoveAll(run_dir);
}

}  // namespace
}  // namespace dcfs::foreman
