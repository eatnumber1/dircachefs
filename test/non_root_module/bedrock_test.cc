// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The libraries of bedrock from another module, in a namespace of its own:
// each public header is included, and a name of each is written as bedrock::.
#include <fcntl.h>
#include <linux/capability.h>
#include <sys/wait.h>

#include <cerrno>
#include <climits>
#include <span>
#include <string>
#include <vector>

#include "absl/status/status.h"
#include "absl/time/time.h"
#include "bedrock/capability_set.h"
#include "bedrock/clock_reading.h"
#include "bedrock/concat.h"
#include "bedrock/dirents.h"
#include "bedrock/environment.h"
#include "bedrock/escape.h"
#include "bedrock/fd.h"
#include "bedrock/file_clock.h"
#include "bedrock/fork_split.h"
#include "bedrock/ioctl_fuse_backing_open.h"
#include "bedrock/ioctl_requests.h"
#include "bedrock/msan.h"
#include "bedrock/poll_timeout.h"
#include "bedrock/proc_file.h"
#include "bedrock/proc_status.h"
#include "bedrock/ret_check.h"
#include "bedrock/span_of.h"
#include "bedrock/status.h"
#include "bedrock/subprocess.h"
#include "bedrock/syscalls.h"
#include "bedrock/syscalls_process.h"
#include "bedrock/termination_signals.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/dm_device.h"
#include "bedrock/testonly/files.h"
#include "bedrock/testonly/ioctl_named_requests.h"
#include "bedrock/testonly/own_filter.h"
#include "bedrock/testonly/process.h"
#include "bedrock/testonly/syscalls_extra.h"
#include "bedrock/testonly/thread_at_fsuid.h"
#include "bedrock/testonly/wrapper_calls.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace other_project {
namespace {

namespace syscalls = ::bedrock::syscalls;

// A fake's counter, without which bedrock/testonly:wrapper_calls does not link.
[[gnu::section("dcfs_wrappers"), gnu::used]] constinit bedrock::WrapperCalls
    calls asm("__dcfs_wrapper_calls_none"){bedrock::WrapperScope::kScenario,
                                           ""};

absl::Status Positive(int value) {
  RET_CHECK_GT(value, 0) << "a macro names what it needs in full";
  return absl::OkStatus();
}

TEST(BedrockTest, AFailedCallKeepsItsErrno) {
  absl::Status opened =
      syscalls::openat(bedrock::DirFd::kCwd, "/nonexistent").status();
  EXPECT_EQ(bedrock::StatusToErrno(opened), ENOENT);
  bedrock::LogIfFailed(bedrock::OkIfErrno(opened, ENOENT), "nothing");
}

TEST(BedrockTest, ARetCheckFailsWithAStatus) {
  EXPECT_TRUE(Positive(1).ok());
  EXPECT_EQ(Positive(0).code(), absl::StatusCode::kInternal);
}

TEST(BedrockTest, AProgramRunsAndItsOutputIsRead) {
  const std::vector<std::string> argv = {"echo", "hello"};
  ASSERT_OK_AND_ASSIGN(
      bedrock::ProgramRun run,
      bedrock::RunProgram("/bin/echo", argv, bedrock::Capture::kStdout));
  EXPECT_EQ(run.output, "hello\n");
  EXPECT_EQ(bedrock::DescribeWaitStatus(run.wait_status),
            bedrock::DescribeWaitStatus(0));
}

TEST(BedrockTest, FilesAreWrittenAndRead) {
  std::string directory = testing::TempDir();
  ASSERT_OK_AND_ASSIGN(std::string made,
                       bedrock::MakeTempDirectory(directory, "bedrock"));
  ASSERT_TRUE(bedrock::WriteStringToFile(made + "/file", "text").ok());
  ASSERT_OK_AND_ASSIGN(std::string text,
                       bedrock::ReadFileToString(made + "/file"));
  EXPECT_EQ(text, "text");
  bedrock::RemoveAll(made);
  EXPECT_FALSE(bedrock::ReadFileToString(made + "/file").ok());
}

TEST(BedrockTest, ProcIsRead) {
  ASSERT_OK_AND_ASSIGN(std::string status,
                       bedrock::ReadProcFile("/proc/self/status"));
  ASSERT_OK_AND_ASSIGN(bedrock::ProcCredentials credentials,
                       bedrock::ParseProcStatus(status));
  EXPECT_EQ(credentials.fsuid, syscalls::fsuid());
  ASSERT_OK_AND_ASSIGN(auto environment, bedrock::ReadEnvironment());
  EXPECT_FALSE(environment.empty());
}

TEST(BedrockTest, SmallTypes) {
  bedrock::CapabilitySet set;
  set.Add(CAP_CHOWN);
  EXPECT_TRUE(set.Has(CAP_CHOWN));
  EXPECT_EQ(bedrock::EscapeBytes("a\n"), "a\\n");
  int values[] = {1, 2};
  EXPECT_EQ(bedrock::SpanOf(values, 2).size(), 2);
  bedrock::KernelWrote(values, sizeof(values));
  EXPECT_TRUE(bedrock::FileClockNow().ok());
  ASSERT_OK_AND_ASSIGN(int forever,
                       syscalls::PollMilliseconds(absl::InfiniteDuration()));
  EXPECT_EQ(forever, -1);
  EXPECT_EQ(bedrock::ModeOfDirentType(DT_DIR), S_IFDIR);
  bedrock::TerminationFlag flag;
  EXPECT_FALSE(flag.IsSet());
  int CONCAT(value_, 1) = 1;
  EXPECT_EQ(value_1, 1);
}

}  // namespace
}  // namespace other_project
