// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Host test of the host-process record of a hung UML guest
// (uml_host_procs.h), over a fake /proc tree: the stat line's fields, the
// descendants found through the children files, and the lines a person reads.
#include "test/qemu/uml_host_procs.h"

#include <sys/types.h>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status_matchers.h"
#include "absl/strings/str_cat.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::testing::AllOf;
using ::testing::ElementsAre;
using ::testing::Field;
using ::testing::HasSubstr;
using ::testing::Not;
using ::testing::Optional;
using ::testing::SizeIs;

// The processes of the trees below.
constexpr pid_t kKernel = 10;
constexpr pid_t kFirst = 11;
constexpr pid_t kSecond = 12;
constexpr pid_t kGrandchild = 13;
constexpr pid_t kStranger = 50;
constexpr pid_t kAbsent = 77;
constexpr std::size_t kBeyondTheBound = 5;
constexpr int64_t kDaemonTicks = 725;
constexpr int64_t kStartTicks = 5;
constexpr int64_t kMinorFaults = 123456;
constexpr int64_t kMajorFaults = 42;
constexpr int64_t kNameTicks = 3;

// A stat line: pid, name, state, fields 4 to 9, the faults (fields 10 to 13:
// minflt, then the children's 77, majflt, the children's 88), utime and stime
// (given as text: they are what a test is about) and the rest.
std::string StatLine(pid_t pid, std::string_view comm, std::string_view state,
                     std::string_view utime, std::string_view stime,
                     std::string_view start = "5",
                     std::string_view minflt = "0",
                     std::string_view majflt = "0") {
  return absl::StrCat(pid, " (", comm, ") ", state, " 1 1 1 0 -1 4194304 ",
                      minflt, " 77 ", majflt, " 88 ", utime, " ", stime,
                      " 0 0 20 0 1 0 ", start, " 1000 100 1844 1 2 3\n");
}

TEST(ParseHostProcStatTest, ReadsStateAndTheSumOfUserAndSystemTicks) {
  EXPECT_THAT(
      ParseHostProcStat(StatLine(kKernel, "daemon", "R", "700", "25")),
      Optional(AllOf(Field("comm", &HostProcStat::comm, "daemon"),
                     Field("state", &HostProcStat::state, 'R'),
                     Field("ticks", &HostProcStat::cpu_ticks, kDaemonTicks),
                     Field("start", &HostProcStat::start_ticks, kStartTicks))));
}

TEST(ParseHostProcStatTest, ANameWithSpacesAndParenthesesIsWhole) {
  EXPECT_THAT(
      ParseHostProcStat(StatLine(kKernel, "a (b) c", "S", "1", "2")),
      Optional(AllOf(Field("comm", &HostProcStat::comm, "a (b) c"),
                     Field("state", &HostProcStat::state, 'S'),
                     Field("ticks", &HostProcStat::cpu_ticks, kNameTicks))));
}

// Fields 10 and 12 are this process's, 11 and 13 its children's (77, 88).
TEST(ParseHostProcStatTest, ReadsItsOwnFaultsNotItsChildrens) {
  EXPECT_THAT(
      ParseHostProcStat(
          StatLine(kKernel, "a (b) c", "R", "1", "2", "5", "123456", "42")),
      Optional(AllOf(Field("minor", &HostProcStat::min_faults, kMinorFaults),
                     Field("major", &HostProcStat::maj_faults, kMajorFaults))));
}

TEST(ParseHostProcStatTest, TextThatIsNoStatLineIsRefused) {
  EXPECT_EQ(ParseHostProcStat(""), std::nullopt);
  EXPECT_EQ(ParseHostProcStat("1 (x) R 1 2\n"), std::nullopt);
  EXPECT_EQ(ParseHostProcStat("no parentheses 1 2 3"), std::nullopt);
}

// What a fake process has: the text of each file, "" for one not made, and
// the children of each task.
struct FakeProc {
  std::string stat;
  std::string syscall = {};
  std::string wchan = {};
  std::vector<std::string> task_children = {""};
};

// The root of the fake trees started 50 s after boot (stat's 5000 ticks) and
// is 100 s old; one that has used 95 s of CPU has a share of 0.95.
constexpr double kRootAge = 100.0;
constexpr std::string_view kBusyStat = "9500";

class HostProcsTest : public testing::Test {
 protected:
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(proc_,
                         MakeTempDirectory(testing::TempDir(), "hostprocs"));
  }
  void TearDown() override { RemoveAll(proc_); }

  void Make(pid_t pid, const FakeProc &fake) {
    std::string base = absl::StrCat(proc_, "/", pid);
    ASSERT_THAT(MakeDirectory(base), IsOk());
    ASSERT_THAT(MakeDirectory(base + "/task"), IsOk());
    pid_t tid = pid;
    for (const std::string &children : fake.task_children) {
      std::string task = absl::StrCat(base, "/task/", tid++);
      ASSERT_THAT(MakeDirectory(task), IsOk());
      ASSERT_THAT(WriteStringToFile(task + "/children", children), IsOk());
    }
    for (const auto &[name, text] :
         {std::pair<std::string_view, const std::string &>("stat", fake.stat),
          {"syscall", fake.syscall},
          {"wchan", fake.wchan}}) {
      if (text.empty()) {
        continue;
      }
      ASSERT_THAT(WriteStringToFile(absl::StrCat(base, "/", name), text),
                  IsOk());
    }
  }

  std::vector<std::string> Lines(pid_t root,
                                 std::optional<double> age = kRootAge) {
    return HostProcLines(TakeHostProcSnapshot(proc_, root, age));
  }

  std::string proc_;
};

// The kernel has two tasks, the second of which has the children kFirst and
// kSecond; kFirst has a child, kGrandchild. kStranger is not in the tree.
TEST_F(HostProcsTest, TheKernelAndAllItsDescendantsAreFoundThroughTasks) {
  Make(kKernel,
       {.stat = StatLine(kKernel, "linux", "S", "1", "1"),
        .task_children = {"", absl::StrCat(kFirst, " ", kSecond, " \n")}});
  Make(kFirst, {.stat = StatLine(kFirst, "stub", "t", "0", "0"),
                .task_children = {absl::StrCat(kGrandchild, " ")}});
  Make(kSecond, {.stat = StatLine(kSecond, "stub", "t", "0", "0")});
  Make(kGrandchild, {.stat = StatLine(kGrandchild, "stub", "R", "5", "5")});
  Make(kStranger, {.stat = StatLine(kStranger, "other", "R", "5", "5")});
  HostProcSnapshot snapshot = TakeHostProcSnapshot(proc_, kKernel, kRootAge);
  EXPECT_THAT(snapshot.procs,
              ElementsAre(Field("pid", &HostProcSample::pid, kKernel),
                          Field("pid", &HostProcSample::pid, kFirst),
                          Field("pid", &HostProcSample::pid, kSecond),
                          Field("pid", &HostProcSample::pid, kGrandchild)));
  EXPECT_FALSE(snapshot.truncated);
}

// The share is the group's utime+stime over the age.
TEST_F(HostProcsTest, TheShareIsTheCpuOfTheStatOverTheAge) {
  Make(kKernel, {.stat = StatLine(kKernel, "spin", "R", kBusyStat, "0", "5000"),
                 .syscall = "running\n",
                 .wchan = "0\n"});
  EXPECT_THAT(
      Lines(kKernel),
      ElementsAre(
          "UML-HOST-PROC pid=10 comm=spin state=R "
          "syscall=running wchan=0 rip=- min_flt=0 maj_flt=0 cpu_s=95.00 "
          "age_s=100.00 share=0.95"));
}

// A page-fault loop shows as faults far beyond the others' beside a high share.
TEST_F(HostProcsTest, TheFaultCountsAreOnTheLine) {
  Make(kKernel, {.stat = StatLine(kKernel, "stub", "R", "9500", "0", "5000",
                                  "123456", "42"),
                 .syscall = "running\n",
                 .wchan = "0\n"});
  EXPECT_THAT(Lines(kKernel),
              ElementsAre(AllOf(HasSubstr(" min_flt=123456 maj_flt=42 cpu_s="),
                                HasSubstr("share=0.95"))));
}

TEST_F(HostProcsTest, FaultsAreUnknownWhenTheStatCannotBeRead) {
  Make(kKernel, {});
  EXPECT_THAT(Lines(kKernel), ElementsAre(HasSubstr(" min_flt=? maj_flt=? ")));
}

TEST_F(HostProcsTest, AProcessWithLittleCpuWhileRunnableHasALowShare) {
  Make(kKernel, {.stat = StatLine(kKernel, "wait", "R", "100", "0", "5000"),
                 .syscall = "running\n"});
  EXPECT_THAT(Lines(kKernel),
              ElementsAre(AllOf(HasSubstr("state=R"), HasSubstr("cpu_s=1.00"),
                                HasSubstr("share=0.01"))));
}

TEST_F(HostProcsTest, AFieldTheKernelRefusesIsNotedAndTheDumpGoesOn) {
  Make(kKernel, {.stat = StatLine(kKernel, "linux", "S", "1", "1", "5000"),
                 .task_children = {absl::StrCat(kFirst, " ")}});
  Make(kFirst, {});
  std::vector<std::string> lines = Lines(kKernel);
  ASSERT_THAT(lines, SizeIs(2));
  EXPECT_THAT(lines[0], HasSubstr("notes=[syscall: NOT_FOUND; wchan: "
                                  "NOT_FOUND]"));
  EXPECT_THAT(lines[1], AllOf(HasSubstr("comm=? "), HasSubstr("cpu_s=? "),
                              HasSubstr("age_s=? share=?"),
                              HasSubstr("stat: NOT_FOUND")));
}

TEST_F(HostProcsTest, ALineWithNoNotesEndsWithTheShare) {
  Make(kKernel, {.stat = StatLine(kKernel, "x", "S", "1", "1", "5000"),
                 .syscall = "running\n",
                 .wchan = "0\n"});
  EXPECT_THAT(Lines(kKernel), ElementsAre(Not(HasSubstr("notes="))));
}

TEST_F(HostProcsTest, WithoutARootAgeTheAgeAndShareAreUnknown) {
  Make(kKernel, {.stat = StatLine(kKernel, "x", "S", "1", "1", "5000"),
                 .syscall = "running\n",
                 .wchan = "0\n"});
  EXPECT_THAT(Lines(kKernel, std::nullopt),
              ElementsAre(HasSubstr("age_s=? share=?")));
}

// A child's age is the root's less the distance of their start times: 20 s
// later (7000 ticks against 5000) is 80 s old, and 40 s of CPU is a half.
TEST_F(HostProcsTest, AChildsAgeIsTheRootsLessItsLaterStart) {
  Make(kKernel, {.stat = StatLine(kKernel, "linux", "S", "1", "1", "5000"),
                 .task_children = {absl::StrCat(kFirst, " ")}});
  Make(kFirst, {.stat = StatLine(kFirst, "stub", "R", "4000", "0", "7000"),
                .syscall = "running\n",
                .wchan = "0\n"});
  std::vector<std::string> lines = Lines(kKernel);
  ASSERT_THAT(lines, SizeIs(2));
  EXPECT_THAT(lines[1],
              AllOf(HasSubstr("age_s=80.00"), HasSubstr("share=0.50")));
}

// A child that started before the root has the age the root has and more; one
// whose start is past the root's age (the readings are not of one moment) has
// no age: the share is unknown, not negative.
TEST_F(HostProcsTest, ANonPositiveAgeHasNoShare) {
  Make(kKernel, {.stat = StatLine(kKernel, "linux", "S", "1", "1", "5000"),
                 .task_children = {absl::StrCat(kFirst, " ")}});
  Make(kFirst, {.stat = StatLine(kFirst, "stub", "S", "1", "1", "99999"),
                .syscall = "running\n",
                .wchan = "0\n"});
  std::vector<std::string> lines = Lines(kKernel);
  ASSERT_THAT(lines, SizeIs(2));
  EXPECT_THAT(lines[1], HasSubstr("share=?"));
}

TEST_F(HostProcsTest, ARootThatIsNotThereGivesALineWithItsNotes) {
  std::vector<std::string> lines = Lines(kAbsent);
  ASSERT_THAT(lines, SizeIs(1));
  EXPECT_THAT(lines[0], AllOf(HasSubstr("pid=77"), HasSubstr("stat: NOT_FOUND"),
                              HasSubstr("task: NOT_FOUND")));
}

// The children files of the tasks that cannot be read are said on the parent.
TEST_F(HostProcsTest, AnUnreadableChildrenFileIsNotedOnTheParent) {
  Make(kKernel, {.stat = StatLine(kKernel, "linux", "S", "1", "1", "5000")});
  RemoveAll(absl::StrCat(proc_, "/", kKernel, "/task/", kKernel, "/children"));
  std::vector<std::string> lines = Lines(kKernel);
  ASSERT_THAT(lines, SizeIs(1));
  EXPECT_THAT(lines[0], HasSubstr("children: NOT_FOUND"));
}

TEST_F(HostProcsTest, MoreProcessesThanTheBoundAreCutAndSaidSo) {
  std::string list;
  for (std::size_t i = 0; i < kMaxHostProcs + kBeyondTheBound; ++i) {
    absl::StrAppend(&list, kStranger + i, " ");
  }
  Make(kKernel, {.stat = StatLine(kKernel, "linux", "S", "0", "0"),
                 .task_children = {list}});
  HostProcSnapshot snapshot = TakeHostProcSnapshot(proc_, kKernel, kRootAge);
  EXPECT_TRUE(snapshot.truncated);
  EXPECT_THAT(snapshot.procs, SizeIs(kMaxHostProcs));
  EXPECT_THAT(HostProcLines(snapshot).back(),
              HasSubstr(absl::StrCat("truncated at ", kMaxHostProcs)));
}

// The line of the runner's header that names the host's CPU, so that a red
// run says which kind of host it ran on.
TEST(HostCpuLineTest, NamesTheModelAndTheSaveArea) {
  EXPECT_EQ(HostCpuLine("processor\t: 0\nmodel name\t: AMD EPYC 7763\n"
                        "processor\t: 1\nmodel name\t: other\n",
                        832),
            "uml_runner: host CPU: AMD EPYC 7763, XSAVE area 832 bytes\n");
}

TEST(HostCpuLineTest, WithoutASaveAreaSaysNothingOfIt) {
  EXPECT_EQ(HostCpuLine("model name\t: Intel(R) Xeon(R)\n", std::nullopt),
            "uml_runner: host CPU: Intel(R) Xeon(R)\n");
}

// arm64's /proc/cpuinfo has no "model name": say what there is, never fail.
TEST(HostCpuLineTest, WithoutAModelNameSaysSo) {
  EXPECT_EQ(HostCpuLine("processor : 0\nCPU part : 0xd0c\n", std::nullopt),
            "uml_runner: host CPU: unknown\n");
  EXPECT_EQ(HostCpuLine("", 2696),
            "uml_runner: host CPU: unknown, XSAVE area 2696 bytes\n");
}

}  // namespace
}  // namespace dcfs
