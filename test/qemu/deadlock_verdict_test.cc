// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "test/qemu/deadlock_verdict.h"

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::testing::HasSubstr;

DeadlockedTask Task(std::string pid, std::string name, std::string wait) {
  return DeadlockedTask{
      .pid = std::move(pid), .name = std::move(name), .wait = std::move(wait)};
}

constexpr std::string_view kHeader =
    "DCFS-DEADLOCK: every task of the test waits with no timeout and nothing "
    "is in flight\n";

TEST(DeadlockVerdict, ATaskLineIsParsedAndAnythingElseIsNot) {
  std::optional<DeadlockedTask> task = ParseDeadlockTask(
      "DCFS-DEADLOCK-TASK pid=88 name=mount (x) y waits=poll with timeout -1");
  if (!task.has_value()) FAIL() << "the task line is not parsed";
  const DeadlockedTask &parsed = *task;
  EXPECT_EQ(parsed.pid, "88");
  EXPECT_EQ(parsed.name, "mount (x) y");
  EXPECT_EQ(parsed.wait, "poll with timeout -1");
  for (std::string_view line :
       {"", "DCFS-DEADLOCK-TASK ", "DCFS-DEADLOCK-TASK pid=1 name=a",
        "DCFS-DEADLOCK-TASK name=a pid=1 waits=x",
        "DCFS-DEADLOCK-TASK pid=1 waits=x name=a", "TEST-FAILED"}) {
    EXPECT_FALSE(ParseDeadlockTask(line).has_value()) << line;
  }
}

TEST(DeadlockVerdict, TheLogsDeadlockIsItsHeaderAndTheTaskLinesAfterIt) {
  std::string log = std::string("boot\r\n") + std::string(kHeader) +
                    "DCFS-DEADLOCK-TASK pid=1 name=a waits=pause\r\n"
                    "DCFS-DEADLOCK-TASK pid=2 name=b waits=wait4\n"
                    "TEST-FAILED\n";
  std::optional<std::vector<DeadlockedTask>> deadlock = DeadlockInLog(log);
  if (!deadlock.has_value()) FAIL() << "no deadlock in the log";
  const std::vector<DeadlockedTask> &found = *deadlock;
  ASSERT_EQ(found.size(), 2u);
  EXPECT_EQ(found[1].name, "b");
  EXPECT_FALSE(DeadlockInLog("boot\nTEST-FAILED\n").has_value());
  EXPECT_FALSE(DeadlockInLog(kHeader).has_value());  // no task
  EXPECT_FALSE(
      DeadlockInLog(std::string(kHeader) + "DCFS-DEADLOCK-TASK pid=1 broken\n")
          .has_value());
}

TEST(DeadlockVerdict, TheTextNamesEveryTaskAndWhatToDo) {
  std::vector<DeadlockedTask> tasks;
  tasks.push_back(Task("1", "a", "pause"));
  tasks.push_back(Task("2", "b", "wait4"));
  std::string text = DeadlockVerdictText(tasks);
  EXPECT_THAT(text, HasSubstr("a (pid 1, pause), b (pid 2, wait4)"));
  EXPECT_THAT(text, HasSubstr("ends by an event of its own"));
}

TEST(DeadlockVerdict, TheTestsPartOfTheLogEndsAtItsFailedLine) {
  std::string head = std::string("boot\n") + std::string(kHeader) +
                     "DCFS-DEADLOCK-TASK pid=1 name=a waits=pause\n"
                     "TEST-FAILED\n";
  EXPECT_EQ(DeadlockKeepBytes(head + "sysrq: x\n"), head.size());
  EXPECT_EQ(DeadlockKeepBytes(head), head.size());
  EXPECT_FALSE(DeadlockKeepBytes("boot\n").has_value());
  // The guest ended between the tasks and the failed line; a partial last
  // line; a line that is neither a task nor the failed line.
  EXPECT_FALSE(DeadlockKeepBytes(head.substr(0, head.size() - 12)).has_value());
  EXPECT_FALSE(DeadlockKeepBytes(std::string(kHeader) + "other\nTEST-FAILED\n")
                   .has_value());
  EXPECT_FALSE(
      DeadlockKeepBytes(std::string(kHeader) + "TEST-FAILED").has_value());
}

}  // namespace
}  // namespace dcfs
