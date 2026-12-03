// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The child table's file and the handle that a recycled pid does not match.
#include "tools/agents/foreman_children.h"

#include <sys/types.h>

#include <string>

#include "absl/algorithm/container.h"
#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "dcfs/syscalls.h"
#include "dcfs/testonly/assert_ok_and_assign.h"
#include "dcfs/testonly/files.h"
#include "gmock/gmock.h"
#include "google/protobuf/json/json.h"
#include "gtest/gtest.h"
#include "tools/agents/foreman.pb.h"

namespace dcfs::foreman {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::StatusIs;
using ::testing::Not;

// A pid above pid_max's ceiling, 4194304 (proc(5), /proc/sys/kernel/pid_max):
// no process has it.
constexpr pid_t kNoSuchPid = 0x7ffffff0;

TEST(ProcessStartTicksTest, ARunningProcessHasANumericStartTime) {
  ASSERT_OK_AND_ASSIGN(std::string ticks,
                       ProcessStartTicks(syscalls::getpid()));
  EXPECT_FALSE(ticks.empty());
  EXPECT_TRUE(absl::c_all_of(ticks, absl::ascii_isdigit)) << ticks;
}

TEST(ProcessStartTicksTest, TheSameProcessHasTheSameStartTimeTwice) {
  ASSERT_OK_AND_ASSIGN(std::string first,
                       ProcessStartTicks(syscalls::getpid()));
  ASSERT_OK_AND_ASSIGN(std::string second,
                       ProcessStartTicks(syscalls::getpid()));
  EXPECT_EQ(first, second);
}

TEST(ProcessStartTicksTest, ThereIsNoStartTimeForAPidNobodyHas) {
  EXPECT_THAT(ProcessStartTicks(kNoSuchPid),
              StatusIs(absl::StatusCode::kNotFound));
}

class ChildTableFileTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(dir_, syscalls::mkdtemp("/tmp/children.XXXXXX"));
    path_ = dir_ + "/children.json";
  }
  void TearDown() override { testonly::RemoveAll(dir_); }

  static ChildTable TableOf(const std::string &state) {
    ChildTable table;
    Child &child = *table.add_children();
    child.set_role("worker");
    child.set_pid(4242);
    child.set_start_ticks("123456");
    child.set_state(state);
    return table;
  }

  std::string dir_;
  std::string path_;
};

TEST_F(ChildTableFileTest, TheFileHoldsTheTableAsJson) {
  ASSERT_THAT(WriteChildTable(path_, TableOf("running")), IsOk());
  ASSERT_OK_AND_ASSIGN(std::string json, testonly::ReadFileToString(path_));
  ChildTable read;
  ASSERT_THAT(google::protobuf::json::JsonStringToMessage(json, &read), IsOk());
  ASSERT_EQ(read.children_size(), 1);
  EXPECT_EQ(read.children(0).role(), "worker");
  EXPECT_EQ(read.children(0).pid(), 4242);
  EXPECT_EQ(read.children(0).start_ticks(), "123456");
  EXPECT_EQ(read.children(0).state(), "running");
}

TEST_F(ChildTableFileTest, ANewTableReplacesTheOldAndLeavesNoTemporaryFile) {
  ASSERT_THAT(WriteChildTable(path_, TableOf("reserved")), IsOk());
  ASSERT_THAT(WriteChildTable(path_, TableOf("exited")), IsOk());
  ASSERT_OK_AND_ASSIGN(std::string json, testonly::ReadFileToString(path_));
  EXPECT_THAT(json, ::testing::HasSubstr("exited"));
  EXPECT_THAT(json, Not(::testing::HasSubstr("reserved")));
  EXPECT_THAT(
      testonly::ListDirectory(dir_),
      ::absl_testing::IsOkAndHolds(::testing::ElementsAre("children.json")));
}

TEST_F(ChildTableFileTest, ADirectoryThatIsNotThereIsAnError) {
  EXPECT_THAT(WriteChildTable(dir_ + "/missing/children.json", TableOf("x")),
              StatusIs(absl::StatusCode::kNotFound));
}

}  // namespace
}  // namespace dcfs::foreman
