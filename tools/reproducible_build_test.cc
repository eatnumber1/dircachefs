// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The reproducible-build check over a host that runs tar, cp, chmod and rm
// for real and writes a bundle where Bazel is asked for one; and
// its command, which has no program to run.
#include "tools/reproducible_build.h"

#include <sys/types.h>

#include <cstddef>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/ci_system_host.h"
#include "tools/ci_test_driver.h"
#include "tools/directories.h"
#include "tools/script_test.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::testing::AllOf;
using ::testing::ElementsAre;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::Not;
using ::testing::SizeIs;
using ::testing::StartsWith;

// Where the parts of the command that starts Bazel are:
// env --chdir=COPY WORKSPACE/tools/bazel --output_base=BASE COMMAND...
constexpr size_t kCopyIndex = 1;
constexpr size_t kBaseIndex = 3;
constexpr size_t kCommandIndex = 4;

constexpr int kFails = 7;

// What ends each name that git lists.
constexpr std::string_view kNul("\0", 1);

// What follows the first `=` of `option`.
std::string ValueOf(std::string_view option) {
  return std::string(option.substr(option.find('=') + 1));
}

// The real host, less git, whose answer is canned, and Bazel, which writes
// the files `notices` and `binary` of its build.
class FakeHost : public CiSystemHost {
 public:
  FakeHost() : CiSystemHost("/usr/bin:/bin", "/tmp") {}

  absl::StatusOr<CiProcessResult> Run(std::span<const std::string> argv,
                                      bool capture_stdout) override {
    std::string call = absl::StrJoin(argv, " ");
    if (!failing.empty() && absl::StrContains(call, failing)) {
      return CiProcessResult{.exit_code = kFails};
    }
    if (argv.front() == "git") {
      git = call;
      return CiProcessResult{.output = listed};
    }
    if (argv.front() != "env") {
      return CiSystemHost::Run(argv, capture_stdout);
    }
    bazel.push_back(absl::StrJoin(argv.subspan(kCommandIndex), " "));
    if (argv[kCommandIndex] == "build") {
      Build(ValueOf(argv[kCopyIndex]), ValueOf(argv[kBaseIndex]));
    }
    return CiProcessResult{};
  }
  void Out(std::string_view text) override { out += text; }
  void Err(std::string_view text) override { err += text; }

  // The names that git lists, each with its NUL.
  std::string listed = absl::StrCat("a file", kNul, "dir/b", kNul);
  // What each build makes of the file `binary`.
  std::string first = "same";
  std::string second = "same";
  // A command that holds this fails.
  std::string failing;
  // A file that only one build writes, and which build.
  std::string extra;
  size_t extra_build = 2;
  // The bundle is a file, or it is a directory with nothing in it.
  bool bundle_is_file = false;
  bool bundle_is_empty = false;

  std::string git;
  std::vector<std::string> bazel;
  std::vector<std::string> copies;
  // The files of each copy, and what `dir/b` and user.bazelrc held.
  std::vector<std::string> contents;
  std::string out;
  std::string err;

 private:
  void Build(const std::string &copy, const std::string &base) {
    copies.push_back(copy);
    for (std::string_view file : {"/a file", "/dir/b", "/user.bazelrc"}) {
      absl::StatusOr<std::string> held = ReadFile(absl::StrCat(copy, file));
      contents.push_back(held.ok() ? *held : "none");
    }
    std::string bin =
        absl::StrCat(base, "/execroot/_main/bazel-out/k8-opt/bin");
    EXPECT_THAT(syscalls::symlink(bin, copy + "/bazel-bin"), IsOk());
    // Bazel keeps files of its own beside the configurations.
    EXPECT_THAT(ScriptWriteFile(
                    base + "/execroot/_main/bazel-out/stable-status.txt", ""),
                IsOk());
    if (bundle_is_file) {
      EXPECT_THAT(ScriptWriteFile(bin + "/tools/release/bundle", ""), IsOk());
      return;
    }
    std::string bundle = bin + "/tools/release/bundle/";
    if (bundle_is_empty) {
      EXPECT_THAT(MakeDirectoryPath(bundle), IsOk());
      return;
    }
    bool is_first = copies.size() == 1;
    EXPECT_THAT(ScriptWriteFile(bundle + "notices", "notices"), IsOk());
    EXPECT_THAT(ScriptWriteFile(bundle + "binary", is_first ? first : second),
                IsOk());
    if (copies.size() == extra_build && !extra.empty()) {
      EXPECT_THAT(ScriptWriteFile(bundle + extra, "x"), IsOk());
    }
    constexpr mode_t kReadOnly = 0555;
    EXPECT_THAT(syscalls::chmod(bundle, kReadOnly), IsOk());
  }
};

class ReproducibleBuildTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(build_.workspace, ScriptNewDirectory("checkout"));
    ASSERT_OK_AND_ASSIGN(build_.temporary, ScriptNewDirectory("temporary"));
    ASSERT_THAT(ScriptWriteFile(build_.workspace + "/a file", "A"), IsOk());
    ASSERT_THAT(ScriptWriteFile(build_.workspace + "/dir/b", "B"), IsOk());
    ASSERT_THAT(ScriptWriteFile(build_.workspace + "/ignored", "I"), IsOk());
  }

  int Check() { return BuildReproducibly(build_, host_); }

  ReproducibleBuild build_;
  FakeHost host_;
};

TEST_F(ReproducibleBuildTest, TwoEqualBuildsPassAndLeaveNothing) {
  EXPECT_EQ(Check(), 0);
  EXPECT_EQ(host_.err, "");
  EXPECT_EQ(host_.out, kReproducible);
  EXPECT_EQ(host_.git, absl::StrCat("git -C ", build_.workspace,
                                    " ls-files -co --exclude-standard -z"));
  ASSERT_THAT(host_.copies, SizeIs(2));
  EXPECT_NE(host_.copies[0], host_.copies[1]);
  std::string directory = host_.copies[0].substr(0, host_.copies[0].rfind('/'));
  EXPECT_THAT(directory, StartsWith(build_.temporary + "/dcfs-repro."));
  EXPECT_THAT(
      host_.bazel,
      ElementsAre("build --config=local --disk_cache= //tools/release:bundle",
                  absl::StrCat("build --config=local --disk_cache= "
                               "--repo_contents_cache=",
                               directory, "/contents_b //tools/release:bundle"),
                  "shutdown --config=local", "shutdown --config=local"));
  EXPECT_THAT(host_.contents, ElementsAre("A", "B", "none", "A", "B", "none"));
  EXPECT_THAT(ListTree(build_.temporary), IsOkAndHolds(IsEmpty()));
}

TEST_F(ReproducibleBuildTest, TheCopiesHaveTheCheckoutsOwnSettings) {
  ASSERT_THAT(ScriptWriteFile(build_.workspace + "/user.bazelrc", "R"), IsOk());
  EXPECT_EQ(Check(), 0) << host_.err;
  EXPECT_THAT(host_.contents, ElementsAre("A", "B", "R", "A", "B", "R"));
}

TEST_F(ReproducibleBuildTest, FlagsAndAProfileForEachBuildReachBazel) {
  build_.flags = {"--jobs=3"};
  build_.profile = build_.workspace + "/ci-profile/r.json.gz";
  EXPECT_EQ(Check(), 0) << host_.err;
  EXPECT_THAT(host_.bazel[0],
              HasSubstr(absl::StrCat(" --profile=", build_.workspace,
                                     "/ci-profile/r-a.json.gz --jobs=3 //")));
  EXPECT_THAT(host_.bazel[1], HasSubstr("/ci-profile/r-b.json.gz --jobs=3 //"));
  EXPECT_THAT(ListDirectory(build_.workspace + "/ci-profile"), IsOk());
}

TEST_F(ReproducibleBuildTest, ADifferenceIsShownAndFails) {
  host_.first = "built in /tmp/one";
  host_.second = "built in /tmp/two";
  EXPECT_EQ(Check(), 1);
  EXPECT_THAT(host_.err, AllOf(HasSubstr("NOT REPRODUCIBLE"),
                               HasSubstr("first: built in /tmp/one\n"),
                               HasSubstr("second: built in /tmp/two\n"),
                               Not(HasSubstr("notices"))));
  EXPECT_EQ(host_.out, "");
  EXPECT_THAT(ListTree(build_.temporary), IsOkAndHolds(IsEmpty()));
}

TEST_F(ReproducibleBuildTest, AFileOfOneBuildAloneFails) {
  host_.extra = "stray";
  EXPECT_EQ(Check(), 1);
  EXPECT_THAT(host_.err, HasSubstr("NOT_FOUND"));
  EXPECT_THAT(host_.err, HasSubstr("/out_a/stray"));

  host_.copies.clear();
  host_.extra_build = 1;
  EXPECT_EQ(Check(), 1);
  EXPECT_THAT(host_.err, HasSubstr("/out_b/stray"));
}

TEST_F(ReproducibleBuildTest, ABundleWithoutFilesFails) {
  host_.bundle_is_empty = true;
  EXPECT_EQ(Check(), 1);
  EXPECT_THAT(host_.err, HasSubstr("the bundle has no file"));

  host_.bundle_is_empty = false;
  host_.bundle_is_file = true;
  EXPECT_EQ(Check(), 1);
  EXPECT_THAT(host_.err, HasSubstr("ENOTDIR"));
  EXPECT_EQ(host_.out, "");
}

TEST_F(ReproducibleBuildTest, AKeptDirectoryThatCannotBeReadIsSaid) {
  ASSERT_OK_AND_ASSIGN(build_.kept, ScriptNewDirectory("unreadable"));
  for (std::string_view name : {"/out_a", "/ob_b"}) {
    ASSERT_THAT(ScriptWriteFile(absl::StrCat(build_.kept, name), ""), IsOk());
  }
  EXPECT_EQ(Check(), 1);
  EXPECT_THAT(host_.err, HasSubstr("/out_a"));
  EXPECT_THAT(host_.err, HasSubstr("/ob_b"));
  EXPECT_THAT(host_.bazel, IsEmpty());
}

TEST_F(ReproducibleBuildTest, AKeptDirectoryStaysAndItsOutputsAreUsedAgain) {
  ASSERT_OK_AND_ASSIGN(build_.kept, ScriptNewDirectory("kept"));
  EXPECT_EQ(Check(), 0) << host_.err;
  EXPECT_THAT(ScriptReadFile(build_.kept + "/out_b/binary"),
              IsOkAndHolds("same"));
  host_.bazel.clear();
  EXPECT_EQ(Check(), 0) << host_.err;
  EXPECT_THAT(host_.bazel,
              ElementsAre(StartsWith("shutdown"), StartsWith("shutdown")));
  ASSERT_THAT(ScriptWriteFile(build_.kept + "/out_b/binary", "other"), IsOk());
  EXPECT_EQ(Check(), 1);
}

// Each step that can fail, the text of its command, and what is then said.
TEST_F(ReproducibleBuildTest, AStepThatFailsFailsTheCheckAndLeavesNothing) {
  for (std::string_view step :
       {"git ", "tar ", " -xf ", "/tools/bazel ", "cp -r"}) {
    host_.failing = std::string(step);
    host_.err.clear();
    EXPECT_EQ(Check(), 1) << step;
    EXPECT_THAT(host_.err, HasSubstr("ended with 7")) << step;
    EXPECT_THAT(host_.err, HasSubstr("reproducible_build: ")) << step;
    EXPECT_THAT(ListTree(build_.temporary), IsOkAndHolds(IsEmpty())) << step;
  }
  EXPECT_EQ(host_.out, "");
}

// What git lists but is not there: a tracked file that was deleted.
TEST_F(ReproducibleBuildTest, AFileThatCannotBeCopiedFails) {
  absl::StrAppend(&host_.listed, "gone", kNul);
  EXPECT_EQ(Check(), 1);
  EXPECT_THAT(host_.err, HasSubstr("tar -C "));
  EXPECT_THAT(host_.bazel, IsEmpty());
}

TEST_F(ReproducibleBuildTest, AFailedCleanupIsSaidAndChangesNoVerdict) {
  host_.failing = "rm -rf";
  EXPECT_EQ(Check(), 0);
  EXPECT_THAT(host_.err, HasSubstr("rm -rf"));
  EXPECT_EQ(host_.out, kReproducible);
}

TEST_F(ReproducibleBuildTest, WithNoPlaceForTheCopiesNothingRuns) {
  build_.temporary += "/absent";
  EXPECT_EQ(Check(), 1);
  EXPECT_THAT(host_.err, HasSubstr("NOT_FOUND"));
  EXPECT_EQ(host_.git, "");
}

// The command with `environment` more, in `workspace`, with no git to run.
ScriptOutcome Command(
    std::vector<std::pair<std::string, std::string>> environment) {
  environment.emplace_back("PATH", "/nonexistent-ci-path");
  absl::StatusOr<ScriptOutcome> run =
      RunScript(ScriptPathFromEnv("REPRODUCIBLE_BUILD"), {"--jobs=3"},
                {.environment = environment});
  EXPECT_THAT(run, IsOk());
  return run.ok() ? *run : ScriptOutcome{.exit_code = -1};
}

TEST_F(ReproducibleBuildTest, TheCommandWorksWhereItsVariablesSay) {
  ScriptOutcome outcome =
      Command({{"BUILD_WORKSPACE_DIRECTORY", build_.workspace},
               {"TMPDIR", build_.temporary}});
  EXPECT_EQ(outcome.exit_code, 1);
  EXPECT_THAT(outcome.output, HasSubstr("reproducible_build: "));
  // With no rm, the copy it began is still there.
  EXPECT_THAT(ListDirectory(build_.temporary),
              IsOkAndHolds(ElementsAre(StartsWith("dcfs-repro."))));

  ASSERT_OK_AND_ASSIGN(std::string kept, ScriptNewDirectory("empty"));
  outcome = Command({{"BUILD_WORKSPACE_DIRECTORY", build_.workspace},
                     {"TMPDIR", ""},
                     {"REPRO_TMP", kept}});
  EXPECT_EQ(outcome.exit_code, 1);
  EXPECT_THAT(ListDirectory(kept), IsOkAndHolds(ElementsAre("src_a")));
}

TEST_F(ReproducibleBuildTest, TheCommandOutsideBazelRunSaysHowToRunIt) {
  ScriptOutcome outcome = Command({{"BUILD_WORKSPACE_DIRECTORY", ""}});
  EXPECT_EQ(outcome.exit_code, 2);
  EXPECT_THAT(outcome.output,
              HasSubstr("bazel run //tools:reproducible_build"));
}

}  // namespace
}  // namespace dcfs
