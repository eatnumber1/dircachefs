// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/agents/process_table.h"

#include <sys/types.h>

#include <array>
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status_macros.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/agents/guard_cases_testonly.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::testing::AnyOf;
using ::testing::Contains;
using ::testing::ElementsAre;
using ::testing::Field;
using ::testing::Le;
using ::testing::Not;
using ::testing::Optional;
using ::testing::SizeIs;

// The first are from `ps -eo args` (2026-11-10): a native install runs by its
// versioned path, and OpenCode's server by its .exe.
TEST(IsAgentTest, KnowsTheCommandLinesOfTheAgents) {
  for (std::string_view line :
       {"claude", "claude -p --input-format stream-json --verbose",
        "/home/russ/.local/share/claude/versions/2.1.316 --resume "
        "/home/russ/.claude/projects/x/y.jsonl",
        "/home/russ/.local/bin/claude daemon run --json-path x",
        "/home/russ/.npm-packages/bin/opencode run --standalone",
        "/home/russ/.npm-packages/lib/node_modules/@opencode/cli/bin/"
        "opencode.exe serve --stdio --port 0",
        "node /x/claude-code/cli.js", "agy -p hi"}) {
    EXPECT_TRUE(IsAgent(line)) << line;
  }
  for (std::string_view line :
       {"grep claude notes", "vim claudes.txt", "python3 claude_test.py",
        "less /x/claude/versions/y", "bash -c echo"}) {
    EXPECT_FALSE(IsAgent(line)) << line;
  }
}

TEST(LaneOfTest, ReadsTheLaneOfADirectory) {
  EXPECT_EQ(LaneOf("/a/lanes/lane-9"), "lane-9");
  EXPECT_EQ(LaneOf("/a/lanes/lane-9/x"), "lane-9");
  EXPECT_EQ(LaneOf("/a/lanes/lane-9.gate/x"), "lane-9");
  EXPECT_EQ(LaneOf("/a/x"), "");
}

// The other tests read a made table; this one is the kernel's.
TEST(ProcessTableTest, ReadsThisProcess) {
  ProcessTable table = ProcessTable::OfThisProcess();
  pid_t self = syscalls::getpid();
  ASSERT_OK_AND_ASSIGN(std::optional<ProcessTable::Entry> entry,
                       table.Read(self));
  EXPECT_THAT(entry, Optional(Field(&ProcessTable::Entry::parent,
                                    syscalls::getppid())));
  EXPECT_THAT(table.Directory(self),
              IsOkAndHolds(*syscalls::readlink("/proc/self/cwd")));
  ASSERT_OK_AND_ASSIGN(std::vector<pid_t> above, table.Ancestors(self));
  EXPECT_THAT(above, Contains(syscalls::getppid()));

  ASSERT_OK_AND_ASSIGN(ProcessTable::Caller caller, table.FindCaller());
  for (pid_t pid : above) {
    ASSERT_OK_AND_ASSIGN(std::optional<std::string> line,
                         table.CommandLine(pid));
    if (!line.has_value() || !IsAgent(*line)) continue;
    EXPECT_THAT(caller.top, Optional(pid));
    return;
  }
  if (caller.top.has_value()) EXPECT_EQ(*caller.top, above.front());
}

constexpr std::string_view kQuietLane = "/home/test/dircachefs/lanes/lane-11";
constexpr pid_t kInit = 1;
constexpr pid_t kOrphan = 510;
constexpr pid_t kReaper = 520;
constexpr pid_t kReaped = 521;
constexpr pid_t kTest = 530;

// Two orphans of a lane without an agent, and a test that a run in it started.
FakeProcesses WithOrphans() {
  FakeProcesses processes;
  processes.Add({.pid = kInit, .name = "init", .directory = "/", .parent = 0});
  processes.Add({.pid = kOrphan,
                 .name = "loop",
                 .directory = kQuietLane,
                 .parent = kInit});
  processes.Add(
      {.pid = kReaper, .name = "systemd", .directory = "/", .parent = kInit});
  processes.Add({.pid = kReaped,
                 .name = "loop",
                 .directory = kQuietLane,
                 .parent = kReaper});
  processes.Add(
      {.pid = kTest, .name = "x_test", .directory = "/tmp", .parent = kReaped});
  return processes;
}

// Whether the guard would let the caller stop `pid`. It would not for an error.
absl::StatusOr<bool> MayStop(const ProcessTable &table, pid_t pid) {
  ASSIGN_OR_RETURN(bool is_callers, table.IsCallers(pid));
  if (is_callers) return true;
  ASSIGN_OR_RETURN(std::string directory, table.OwningDirectory(pid, kMain));
  ASSIGN_OR_RETURN(std::optional<std::string> orphan,
                   table.WhyOrphan(pid, directory));
  return orphan.has_value();
}

// A guard that reads less must not allow more.
TEST(ProcessTableTest, AFileThatCannotBeReadAllowsNoKill) {
  constexpr auto kPids =
      std::to_array<pid_t>({kInit, kCaller, kHook, kOrphan, kReaper, kReaped,
                            kTest, kOtherAgent, kForeign});
  FakeProcesses whole = WithOrphans();
  EXPECT_THAT(MayStop(whole.Table(), kOrphan), IsOkAndHolds(true));
  EXPECT_THAT(MayStop(whole.Table(), kReaped), IsOkAndHolds(true));
  EXPECT_THAT(MayStop(whole.Table(), kForeign), IsOkAndHolds(false));
  for (pid_t broken : kPids) {
    for (std::string_view file :
         {"stat", "cmdline", "comm", "cwd", "environ"}) {
      FakeProcesses processes = WithOrphans();
      processes.Break(broken, file);
      for (pid_t pid : kPids) {
        ASSERT_OK_AND_ASSIGN(bool may_stop, MayStop(whole.Table(), pid));
        EXPECT_THAT(MayStop(processes.Table(), pid),
                    AnyOf(Not(IsOk()), IsOkAndHolds(Le(may_stop))))
            << pid << " without the " << file << " of " << broken;
      }
    }
  }
}

TEST(ProcessTableTest, AnEntryThatCannotBeReadIsAnError) {
  FakeProcesses processes = WithOrphans();
  processes.Break(kOrphan, "stat");
  EXPECT_THAT(processes.Table().WhyOrphan(kOrphan, kQuietLane), Not(IsOk()));
  processes.Break(kReaped, "stat");
  EXPECT_THAT(processes.Table().OwningDirectory(kTest, ""), Not(IsOk()));
  processes = WithOrphans();
  processes.Break(kInit, "stat");
  EXPECT_THAT(processes.Table().WhyOrphan(kOrphan, kQuietLane), Not(IsOk()));
}

TEST(ProcessTableTest, APatternIsMatchedWithWhatCanBeRead) {
  FakeProcesses processes = WithOrphans();
  EXPECT_THAT(processes.Table().Matching({.pattern = "^loop"}),
              IsOkAndHolds(ElementsAre(kOrphan, kReaped)));
  EXPECT_THAT(processes.Table().Matching({.pattern = "("}), Not(IsOk()));
  processes.Break(kOrphan, "comm");
  EXPECT_THAT(processes.Table().Matching({.pattern = "^loop"}), Not(IsOk()));
  EXPECT_THAT(ProcessTable({.root = "/dev/null"}).Matching({.pattern = "a"}),
              Not(IsOk()));
}

// A thread of the kernel has no command line.
TEST(ProcessTableTest, AnEmptyCommandLineReadsAsTheName) {
  FakeProcesses processes = WithOrphans();
  processes.Write(kOrphan, "cmdline", "");
  EXPECT_THAT(processes.Table().CommandLine(kOrphan),
              IsOkAndHolds(Optional(std::string("loop"))));
  processes.Break(kOrphan, "comm");
  EXPECT_THAT(processes.Table().CommandLine(kOrphan), Not(IsOk()));
}

// Entries that change as they are read may name each other as parents.
TEST(ProcessTableTest, TheWalkToTheAncestorsEnds) {
  constexpr pid_t kFirst = 1000;
  constexpr pid_t kLast = 1100;
  constexpr size_t kMost = 64;
  FakeProcesses processes;
  for (pid_t pid = kFirst; pid < kLast; ++pid) {
    processes.Add(
        {.pid = pid, .name = "x", .directory = "/", .parent = pid + 1});
  }
  EXPECT_THAT(processes.Table().Ancestors(kFirst), IsOkAndHolds(SizeIs(kMost)));
  processes.Add(
      {.pid = kFirst + 1, .name = "x", .directory = "/", .parent = kFirst + 1});
  EXPECT_THAT(processes.Table().Ancestors(kFirst),
              IsOkAndHolds(ElementsAre(kFirst + 1)));
}

TEST(ProcessTableTest, WhatIsNoProcessOfALaneIsNoOrphan) {
  FakeProcesses processes = WithOrphans();
  ProcessTable table = processes.Table();
  EXPECT_THAT(table.WhyOrphan(kOrphan, kMain), IsOkAndHolds(std::nullopt));
  EXPECT_THAT(table.WhyOrphan(kReaped + 1, kQuietLane),
              IsOkAndHolds(std::nullopt));
  EXPECT_THAT(table.OwningDirectory(kReaper, ""), IsOkAndHolds("/"));
}

// /proc also has files, and an entry may go after it is listed.
TEST(ProcessTableTest, AnOrphanIsOneBesideEntriesThatAreGone) {
  FakeProcesses processes = WithOrphans();
  ASSERT_THAT(
      syscalls::symlink("x", absl::StrCat(processes.root(), "/meminfo")),
      IsOk());
  ASSERT_THAT(syscalls::symlink("gone", absl::StrCat(processes.root(), "/777")),
              IsOk());
  EXPECT_THAT(MayStop(processes.Table(), kOrphan), IsOkAndHolds(true));
}

// A session of Claude Code is known by a variable that others lack.
TEST(ProcessTableTest, AnEnvironmentWithoutASessionSaysNothing) {
  FakeProcesses processes;
  processes.Write(kHook, "environ", "HOME=/home/test");
  processes.Write(kForeign, "environ", "HOME=/home/test");
  EXPECT_THAT(processes.Table().IsCallers(kForeign), IsOkAndHolds(false));
}

}  // namespace
}  // namespace dcfs
