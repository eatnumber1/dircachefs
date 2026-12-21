// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Host test of the runner's reading of a guest's console (uml_console.h): the
// limit is checked before the console is read, so a console that never ends
// still reaches it; a console that ends by itself is not killed.
#include "test/qemu/uml_console.h"

#include <fcntl.h>

#include <string>

#include "absl/status/status_matchers.h"
#include "absl/strings/str_cat.h"
#include "absl/time/time.h"
#include "dcfs/fd.h"
#include "dcfs/syscalls.h"
#include "dcfs/testonly/assert_ok_and_assign.h"
#include "dcfs/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "test/qemu/sysrq_dump.h"
#include "test/qemu/uml_verdict.h"

namespace dcfs {
namespace {

using ::testing::AllOf;
using ::testing::ContainsRegex;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::Not;

// What the loop calls to kill the guest.
struct Killer {
  int count = 0;
  void operator()() { ++count; }
};

// /dev/zero is always readable and never ends: a loop that reads before it
// looks at the limit never returns, and the test is stopped by its timeout.
// With the limit already past, the loop must ask for the dump (which cannot be
// sent here, there is no guest), say why, and kill the guest, having read
// nothing.
TEST(UmlConsoleTest, ALimitPastIsCheckedBeforeAConsoleThatNeverEndsIsRead) {
  ASSERT_OK_AND_ASSIGN(FileDescriptor zero,
                       syscalls::open("/dev/zero", O_RDONLY));
  UmlVerdict verdict;
  UmlLimitWatch watch = {
      .directory = absl::StrCat(::testing::TempDir(), "/no_guest"),
      .limit_at = absl::ZeroDuration()};
  Killer killer;
  StreamUmlConsole(zero, &verdict, &watch, killer);
  EXPECT_TRUE(watch.expired);
  EXPECT_THAT(watch.send_error, HasSubstr("no dump"));
  EXPECT_EQ(killer.count, 1);
}

// The host's view of the guest is said at the limit whether or not the dump
// could be asked for (the guest here is this process).
TEST(UmlConsoleTest, HostProcessesAreSaidEvenWhenTheDumpCouldNotBeAsked) {
  ASSERT_OK_AND_ASSIGN(FileDescriptor zero,
                       syscalls::open("/dev/zero", O_RDONLY));
  UmlVerdict verdict;
  UmlLimitWatch watch = {
      .directory = absl::StrCat(::testing::TempDir(), "/no_guest"),
      .limit_at = absl::ZeroDuration(),
      .kernel_pid = syscalls::getpid()};
  Killer killer;
  testing::internal::CaptureStdout();
  StreamUmlConsole(zero, &verdict, &watch, killer);
  std::string output = testing::internal::GetCapturedStdout();
  EXPECT_THAT(watch.send_error, HasSubstr("no dump"));
  EXPECT_THAT(
      output,
      AllOf(HasSubstr(absl::StrCat("UML-HOST-PROC pid=", syscalls::getpid())),
            // The root's age is from the runner's own clock.
            ContainsRegex("age_s=[0-9]+\\.[0-9]{2} share=[0-9]")));
}

// A console that ends by itself ends the loop: its lines are the verdict's,
// the half line at its end too, and no one is killed.
TEST(UmlConsoleTest, AConsoleThatEndsIsNotKilledAndItsLinesAreTheVerdicts) {
  std::string path = absl::StrCat(::testing::TempDir(), "/console");
  ASSERT_THAT(WriteStringToFile(path, "[ RUN      ] A.B\nMEM total=1"),
              absl_testing::IsOk());
  ASSERT_OK_AND_ASSIGN(FileDescriptor console, syscalls::open(path, O_RDONLY));
  UmlVerdict verdict;
  UmlLimitWatch watch;
  Killer killer;
  StreamUmlConsole(console, &verdict, &watch, killer);
  EXPECT_FALSE(watch.expired);
  EXPECT_EQ(killer.count, 0);
  EXPECT_THAT(verdict.HangFailureReason(/*require_run=*/true), IsEmpty());
  EXPECT_THAT(verdict.FailureReason(0), Not(HasSubstr("no MEM line")));
}

// A guest past its limit is read for the margin of Bazel's limit less a few
// seconds (a short class's 15 s give 10; the least is 1).
TEST(UmlConsoleTest, TheDumpIsReadForTheMarginLessItsSlack) {
  EXPECT_EQ(DumpReadSeconds("60"), 10);
  EXPECT_EQ(DumpReadSeconds("300"), 55);
  EXPECT_EQ(DumpReadSeconds("3600"), 55);
  EXPECT_EQ(DumpReadSeconds(""), 55);
  EXPECT_EQ(DumpReadSeconds("5"), 1);
}

}  // namespace
}  // namespace dcfs
