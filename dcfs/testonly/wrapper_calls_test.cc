// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "bedrock/testonly/wrapper_calls.h"

#include <cstdint>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "bedrock/subprocess.h"
#include "bedrock/syscalls.h"
#include "bedrock/syscalls_process.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"

// getpid and getppid are wrapped (BUILD.bazel): each wrapper counts and passes
// through. getppid's is a suite counter that no test of this binary reaches;
// the InnerRun tests below run this binary again, as a target that declares
// the suite, to see it fail.
extern "C" int __real_getpid();
extern "C" decltype(__real_getpid) __wrap_getpid;  // its prototype
// NOLINTNEXTLINE(readability-identifier-naming): the linker's name
extern "C" int __wrap_getpid() {
  [[gnu::section("dcfs_wrappers"),
    gnu::used]] static constinit dcfs::WrapperCalls
      calls asm("__dcfs_wrapper_calls_getpid"){dcfs::WrapperScope::kScenario,
                                               ""};
  calls.Fired();
  return __real_getpid();
}

extern "C" int __real_getppid();
extern "C" decltype(__real_getppid) __wrap_getppid;  // its prototype
// NOLINTNEXTLINE(readability-identifier-naming): the linker's name
extern "C" int __wrap_getppid() {
  [[gnu::section("dcfs_wrappers"),
    gnu::used]] static constinit dcfs::WrapperCalls
      calls asm("__dcfs_wrapper_calls_getppid"){dcfs::WrapperScope::kSuite, ""};
  calls.Fired();
  return __real_getppid();
}

namespace dcfs {
namespace {

using ::testing::AllOf;
using ::testing::ElementsAre;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::Not;

TEST(WrapperCallsTest, ALinkedWrapperCountsItsFirings) {
  std::span<const WrapperCalls> linked = LinkedWrapperCalls();
  ASSERT_EQ(linked.size(), 2u);
  uint64_t before = linked[0].Total();
  syscalls::getpid();
  EXPECT_EQ(linked[0].Total(), before + 1);
}

TEST(WrapperCallsTest, AFiringInAForkedChildCounts) {
  uint64_t before = LinkedWrapperCalls()[0].Total();
  auto child = syscalls::fork();
  ASSERT_TRUE(child.ok());
  if (*child == 0) {
    syscalls::getpid();
    syscalls::_exit(0);
  }
  int status = 0;
  ASSERT_TRUE(syscalls::waitpid(*child, &status, 0).ok());
  EXPECT_EQ(LinkedWrapperCalls()[0].Total(), before + 1);
}

// A run of the declared kind, whole and unpartial, as the target ran it.
WrapperRun Declared(std::string_view declared) {
  return {.declared = declared};
}

TEST(WrapperCallsTest, AScenarioCounterIsRequiredOfAScenarioOrASuite) {
  WrapperCalls silent(WrapperScope::kScenario, "");
  WrapperCalls busy(WrapperScope::kScenario, "");
  busy.Fired();
  for (std::string_view declared : {"scenario", "suite"}) {
    EXPECT_THAT(UnfiredWrappers({&silent, 1}, Declared(declared)),
                ElementsAre(HasSubstr("wrapper_calls_test.cc")));
    EXPECT_THAT(UnfiredWrappers({&silent, 1}, Declared(declared)),
                ElementsAre(HasSubstr("never fired")));
    EXPECT_THAT(UnfiredWrappers({&busy, 1}, Declared(declared)), IsEmpty());
  }
}

TEST(WrapperCallsTest, ASuiteCounterIsRequiredOnlyOfASuite) {
  WrapperCalls silent(WrapperScope::kSuite, "");
  EXPECT_THAT(UnfiredWrappers({&silent, 1}, Declared("scenario")), IsEmpty());
  EXPECT_THAT(UnfiredWrappers({&silent, 1}, Declared("suite")),
              ElementsAre(HasSubstr("never fired")));
}

TEST(WrapperCallsTest, AnOptionalCounterIsNeverRequired) {
  WrapperCalls silent(WrapperScope::kOptional, "reached on a timeout");
  EXPECT_THAT(UnfiredWrappers({&silent, 1}, Declared("suite")), IsEmpty());
}

TEST(WrapperCallsTest, ATargetThatDeclaredNothingChecksNothing) {
  WrapperCalls silent(WrapperScope::kScenario, "");
  for (std::string_view declared : {"", "off", "all"}) {
    EXPECT_THAT(UnfiredWrappers({&silent, 1}, Declared(declared)), IsEmpty());
  }
}

// Each way a run can be partial turns the check off, one at a time.
TEST(WrapperCallsTest, APartialRunChecksNothing) {
  WrapperCalls silent(WrapperScope::kScenario, "");
  std::span<const WrapperCalls> counters(&silent, 1);
  ASSERT_THAT(UnfiredWrappers(counters, Declared("suite")), Not(IsEmpty()));
  WrapperRun run = Declared("suite");
  run.filter_overridden = true;
  EXPECT_THAT(UnfiredWrappers(counters, run), IsEmpty());
  run = Declared("suite");
  run.total_shards = 2;
  EXPECT_THAT(UnfiredWrappers(counters, run), IsEmpty());
  run = Declared("suite");
  run.repeat = 2;
  EXPECT_THAT(UnfiredWrappers(counters, run), IsEmpty());
  run = Declared("suite");
  run.also_run_disabled = true;
  EXPECT_THAT(UnfiredWrappers(counters, run), IsEmpty());
  run = Declared("suite");
  run.failed = true;
  EXPECT_THAT(UnfiredWrappers(counters, run), IsEmpty());
  run = Declared("suite");
  run.skipped = 1;
  EXPECT_THAT(UnfiredWrappers(counters, run), IsEmpty());
}

// A command line as /proc/self/cmdline has it: each argument ends in a NUL.
std::string Cmdline(const std::vector<std::string> &args) {
  return absl::StrCat(absl::StrJoin(args, std::string(1, '\0')),
                      std::string(1, '\0'));
}

TEST(WrapperCallsTest, ReadsTheTargetsDeclarationAndFilter) {
  WrapperFlags flags = ReadWrapperFlags(
      Cmdline({"/test/run", "--dcfs_wrappers=suite", "--gtest_filter=-A.*:B"}));
  EXPECT_EQ(flags.declared, "suite");
  EXPECT_EQ(flags.gtest_filter, "-A.*:B");
  EXPECT_FALSE(flags.filter_repeated);
  flags = ReadWrapperFlags(Cmdline({"--gtest_filter=A", "--gtest_filter=B"}));
  EXPECT_TRUE(flags.filter_repeated);
  flags = ReadWrapperFlags(Cmdline({"/test/run"}));
  EXPECT_EQ(flags.declared, "");
  EXPECT_FALSE(flags.gtest_filter.has_value());
  EXPECT_EQ(flags.cover_list, "");
  flags = ReadWrapperFlags(
      Cmdline({"/test/run", "--dcfs_wrapper_cover=SOME_COVER"}));
  EXPECT_EQ(flags.cover_list, "SOME_COVER");
}

// A suite that runs a list of tests (not every test) says which list to add
// the test that fires a wrapper to.
TEST(WrapperCallsTest, ACoverSuiteNamesItsListWhenACounterNeverFired) {
  WrapperCalls silent(WrapperScope::kSuite, "");
  WrapperRun run = Declared("suite");
  run.cover_list = "SOME_COVER";
  EXPECT_THAT(UnfiredWrappers({&silent, 1}, run),
              ElementsAre(AllOf(HasSubstr("never fired"),
                                HasSubstr("tests of SOME_COVER"),
                                HasSubstr("add a test that fires it to that "
                                          "list"))));
  run.cover_list = "";
  EXPECT_THAT(UnfiredWrappers({&silent, 1}, run),
              ElementsAre(Not(HasSubstr("SOME_COVER"))));
}

// The tests the cases below run, in a second run of this binary: they are
// excluded from this one's filter.
TEST(InnerRun, Passes) { syscalls::getpid(); }
TEST(InnerRun, Fails) { ADD_FAILURE() << "the inner run's own failure"; }
TEST(InnerRun, DISABLED_Disabled) {}
TEST(InnerRun, Skips) { GTEST_SKIP() << "the inner run's skip"; }

struct Child {
  bool ok = false;
  std::string output;
};

// This binary again, with `flags`, and `environment` added to its own.
Child RunSelf(
    std::vector<std::string> flags,
    std::vector<std::pair<std::string, std::string>> environment = {}) {
  std::vector<std::string> argv = {"wrapper_calls_test"};
  argv.insert(argv.end(), flags.begin(), flags.end());
  absl::StatusOr<ProgramRun> run = RunProgram(
      "/proc/self/exe", argv, Capture::kOutput, {.environment = environment});
  if (!run.ok()) {
    Child failed = {.output = run.status().ToString()};
    ADD_FAILURE() << "cannot run this binary again: " << failed.output;
    return failed;
  }
  return {.ok = run->wait_status == 0, .output = run->output};
}

// The environment really is registered, and really fails the run.
TEST(WrapperCallsRun, ASuiteWhoseCounterNeverFiredFailsItsRun) {
  Child run =
      RunSelf({"--dcfs_wrappers=suite", "--gtest_filter=InnerRun.Passes"});
  EXPECT_FALSE(run.ok);
  EXPECT_THAT(run.output, HasSubstr("never fired"));
  EXPECT_THAT(run.output, HasSubstr("wrapper_calls_test.cc"));
}

TEST(WrapperCallsRun, AScenarioDoesNotNeedASuiteCounter) {
  EXPECT_TRUE(
      RunSelf({"--dcfs_wrappers=scenario", "--gtest_filter=InnerRun.Passes"})
          .ok);
}

TEST(WrapperCallsRun, ATargetThatDeclaredNothingChecksNothing) {
  EXPECT_TRUE(RunSelf({"--gtest_filter=InnerRun.Passes"}).ok);
}

TEST(WrapperCallsRun, AFailedRunSaysItsOwnStory) {
  Child run =
      RunSelf({"--dcfs_wrappers=suite", "--gtest_filter=InnerRun.Fails"});
  EXPECT_FALSE(run.ok);
  EXPECT_THAT(run.output, Not(HasSubstr("never fired")));
}

TEST(WrapperCallsRun, ASkippedTestTurnsTheCheckOff) {
  EXPECT_TRUE(
      RunSelf({"--dcfs_wrappers=suite", "--gtest_filter=InnerRun.Skips"}).ok);
}

TEST(WrapperCallsRun, AFilterFromTheEnvironmentTurnsTheCheckOff) {
  EXPECT_TRUE(
      RunSelf({"--dcfs_wrappers=suite"}, {{"GTEST_FILTER", "InnerRun.Passes"}})
          .ok);
}

// A filter added to the target's own arguments, as a developer's run would.
TEST(WrapperCallsRun, AnotherFilterOnTheCommandLineTurnsTheCheckOff) {
  EXPECT_TRUE(RunSelf({"--dcfs_wrappers=suite", "--gtest_filter=InnerRun.Skips",
                       "--gtest_filter=InnerRun.Passes"})
                  .ok);
}

TEST(WrapperCallsRun, DisabledTestsTurnTheCheckOff) {
  EXPECT_TRUE(
      RunSelf({"--dcfs_wrappers=suite", "--gtest_also_run_disabled_tests",
               "--gtest_filter=InnerRun.DISABLED_Disabled"})
          .ok);
}

// gtest does not set up the environments when no test runs.
TEST(WrapperCallsRun, ARunOfNoTestChecksNothing) {
  EXPECT_TRUE(
      RunSelf({"--dcfs_wrappers=suite", "--gtest_filter=Nothing.Matches"}).ok);
}

TEST(WrapperCallsRun, AShardTurnsTheCheckOff) {
  EXPECT_TRUE(
      RunSelf({"--dcfs_wrappers=suite", "--gtest_filter=InnerRun.Passes"},
              {{"GTEST_TOTAL_SHARDS", "2"}, {"GTEST_SHARD_INDEX", "0"}})
          .ok);
}

TEST(WrapperCallsRun, ARepeatTurnsTheCheckOff) {
  EXPECT_TRUE(RunSelf({"--dcfs_wrappers=suite",
                       "--gtest_filter=InnerRun.Passes", "--gtest_repeat=2"})
                  .ok);
}

}  // namespace
}  // namespace dcfs
