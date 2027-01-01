// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Unit tests of what the commit-msg hook asks of weakens_tool and grows_tool
// (tools/commit_subjects_hook.h) over a scripted runner: no git is run, and
// the installed tools and sources are files of a scratch directory.
#include "tools/commit_subjects_hook.h"

#include <cstddef>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/container/flat_hash_map.h"
#include "absl/status/status.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/case_name.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/git_hook.h"
#include "tools/script_test.h"
#include "weakens/command_runner.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::Not;
using ::testing::SizeIs;

constexpr char kMessage[] = "25.1: s\n\nBody.\n\nCo-Authored-By: N/A\n";
constexpr char kTree[] = "tttttttttttttttttttttttttttttttttttttttt";
constexpr char kOnHead[] = "1111111111111111111111111111111111111111";
constexpr char kOnParent[] = "2222222222222222222222222222222222222222";

// The exit code of a tool that refuses a commit, and of one that fails.
constexpr int kRefused = 3;
constexpr int kBroken = 7;
// What `git rev-parse --verify --quiet` exits for a revision that is not there.
constexpr int kAbsent = 1;
// The tools the hook runs.
constexpr int kBothTools = 2;
// Columns of a subject that is too long (docs/style.md 7).
constexpr int kTooLong = 80;
// Example git blob hashes for scripted git hash-object answers.
constexpr char kOldBlob[] = "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa";
constexpr char kNewBlob[] = "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb";
// Modification times (seconds): a newer source and an older tool.
constexpr int kNewerTime = 200;
constexpr int kOldTime = 50;

CommandResult Exit(int exit_code, std::string output = "") {
  return {.exit_code = exit_code, .output = std::move(output)};
}

// Answers the scripted command lines: the first whose key starts the line
// (the argv joined with spaces); any other command is an internal error, so
// one the hook should not run fails the test.
class ScriptedRunner : public CommandRunner {
 public:
  absl::StatusOr<CommandResult> Run(
      std::span<const std::string> argv) override {
    std::string line = absl::StrJoin(argv, " ");
    lines.push_back(line);
    for (auto &[key, answer] : answers) {
      if (!absl::StartsWith(line, key)) continue;
      if (skip[key] > 0) {
        --skip[key];
        continue;
      }
      return answer;
    }
    return absl::InternalError("unscripted command: " + line);
  }

  // A run that cannot start the program.
  void Fail(std::string key) {
    answers.emplace(answers.begin(), std::move(key),
                    absl::UnavailableError("cannot run it"));
  }
  // A later answer is asked before the earlier ones.
  void Say(std::string key, CommandResult answer) {
    answers.emplace(answers.begin(), std::move(key), std::move(answer));
  }
  bool Ran(std::string_view part) const {
    return absl::c_any_of(lines, [&](const std::string &line) {
      return absl::StrContains(line, part);
    });
  }

  std::vector<std::pair<std::string, absl::StatusOr<CommandResult>>> answers;
  // How many times a key's first answer is passed over before it answers.
  absl::flat_hash_map<std::string, int> skip;
  std::vector<std::string> lines;
};

class CommitSubjectsHookTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(work_, ScriptNewDirectory("work"));
    tools_ = absl::StrCat(work_, "/dcfs-hooks");
    for (std::string_view name : {"weakens_tool", "grows_tool"}) {
      ASSERT_THAT(ScriptWriteFile(absl::StrCat(tools_, "/", name), "binary"),
                  IsOk());
      WriteManifest(name, "");
    }
    input_ = {
        .message = kMessage, .tools_directory = tools_, .workspace = work_};
    // A repository with a parent, no merge, and source manifests matching the
    // installed tools.
    runner_.Say("git ls-files", Exit(0, ""));
    runner_.Say("git rev-parse --verify --quiet MERGE_HEAD", Exit(kAbsent));
    runner_.Say("git rev-parse --verify --quiet HEAD^{commit}", Exit(0, "h\n"));
    runner_.Say("git rev-parse --verify --quiet HEAD~1", Exit(0, "p\n"));
    // A lane: a local origin whose main is known, and a commit that is the
    // first of its branch (an empty range), so a refusal stands.
    runner_.Say("git remote get-url origin", Exit(0, "/main/checkout\n"));
    runner_.Say("git fetch --quiet --no-tags --no-write-fetch-head origin main",
                Exit(0));
    runner_.Say("git rev-parse --verify --quiet origin/main", Exit(0, "m\n"));
    runner_.Say("git merge-base origin/main", Exit(0, "b\n"));
    runner_.Say("git rev-list --reverse", Exit(0));
    runner_.Say("git write-tree", Exit(0, absl::StrCat(kTree, "\n")));
    runner_.Say(absl::StrCat("git commit-tree ", kTree, " -p HEAD -m "),
                Exit(0, absl::StrCat(kOnHead, "\n")));
    runner_.Say(absl::StrCat("git commit-tree ", kTree, " -p HEAD~1 -m "),
                Exit(0, absl::StrCat(kOnParent, "\n")));
  }

  void WriteManifest(std::string_view tool, std::string_view content) {
    ASSERT_THAT(ScriptWriteFile(
                    HookManifestPath(absl::StrCat(tools_, "/", tool)), content),
                IsOk());
  }

  void SetTime(std::string_view tool, int seconds) {
    ASSERT_THAT(
        ScriptSetModificationTime(absl::StrCat(tools_, "/", tool), seconds),
        IsOk());
  }

  // What the tool prints for the commit `on`.
  void Tool(std::string_view name, std::string_view on, CommandResult answer,
            std::string_view workspace = "", std::string_view first = "") {
    runner_.Say(
        absl::StrCat(tools_, "/", name,
                     " --workspace=", workspace.empty() ? work_ : workspace,
                     " --first=", first.empty() ? on : first, " --last=", on),
        std::move(answer));
  }

  // weakens_tool refuses the commit on HEAD and on HEAD~1.
  void RefusedBothWays() {
    Tool("weakens_tool", kOnHead, Exit(kRefused, "report\n"));
    Tool("weakens_tool", kOnParent, Exit(kRefused, "report\n"));
    Tool("grows_tool", kOnHead, Exit(0));
  }

  // Both tools accept every commit.
  void BothAccept(std::string_view workspace = "") {
    for (std::string_view name : {"weakens_tool", "grows_tool"}) {
      for (std::string_view on : {kOnHead, kOnParent}) {
        Tool(name, on, Exit(0), workspace);
      }
    }
  }

  std::string work_;
  std::string tools_;
  CommitToolsInput input_;
  ScriptedRunner runner_;
};

TEST_F(CommitSubjectsHookTest, ACommitBothToolsAcceptIsAccepted) {
  BothAccept();
  CommitToolsVerdict verdict = CheckCommitTools(runner_, input_);
  EXPECT_THAT(verdict.refusals, IsEmpty());
  EXPECT_THAT(verdict.warnings, IsEmpty());
  EXPECT_FALSE(runner_.Ran("-p HEAD~1"));
}

TEST_F(CommitSubjectsHookTest,
       TheCommitIsBuiltFromTheMessageAndRefsAreUntouched) {
  BothAccept();
  CheckCommitTools(runner_, input_);
  EXPECT_TRUE(runner_.Ran(absl::StrCat("-p HEAD -m ", kMessage)));
  EXPECT_FALSE(runner_.Ran("update-ref"));
}

TEST_F(CommitSubjectsHookTest, ARefusalOnHeadAndOnItsParentIsARefusal) {
  Tool("weakens_tool", kOnHead, Exit(kRefused, "deleted test_two\n"));
  Tool("weakens_tool", kOnParent, Exit(kRefused, "deleted test_two\n"));
  Tool("grows_tool", kOnHead, Exit(0));
  CommitToolsVerdict verdict = CheckCommitTools(runner_, input_);
  ASSERT_THAT(verdict.refusals, SizeIs(1));
  EXPECT_THAT(verdict.refusals.front().text(),
              HasSubstr("weakens_tool refuses this commit"));
  EXPECT_THAT(verdict.refusals.front().text(), HasSubstr("; fix: "));
  EXPECT_THAT(verdict.refusals.front().text(),
              HasSubstr("; see docs/rules/process/test-weakening.md"));
  EXPECT_EQ(verdict.reports, "deleted test_two\n");
  // grows_tool accepted on HEAD, so it is not asked again.
  EXPECT_FALSE(runner_.Ran(
      absl::StrCat("grows_tool --workspace=", work_, " --first=", kOnParent)));
}

TEST_F(CommitSubjectsHookTest, ARefusalOnlyOnHeadIsAnAmendTheGateAccepts) {
  Tool("grows_tool", kOnHead, Exit(kRefused, "stale Grows:\n"));
  Tool("grows_tool", kOnParent, Exit(0));
  Tool("weakens_tool", kOnHead, Exit(0));
  CommitToolsVerdict verdict = CheckCommitTools(runner_, input_);
  EXPECT_THAT(verdict.refusals, IsEmpty());
  EXPECT_THAT(verdict.reports, IsEmpty());
}

TEST_F(CommitSubjectsHookTest, BothToolsCanRefuseTheSameCommit) {
  for (std::string_view name : {"weakens_tool", "grows_tool"}) {
    Tool(name, kOnHead, Exit(kRefused, absl::StrCat(name, " report\n")));
    Tool(name, kOnParent, Exit(kRefused));
  }
  CommitToolsVerdict verdict = CheckCommitTools(runner_, input_);
  EXPECT_THAT(verdict.refusals, SizeIs(kBothTools));
  EXPECT_THAT(verdict.refusals.back().text(),
              HasSubstr("grows_tool refuses this commit"));
  EXPECT_THAT(verdict.reports, HasSubstr("grows_tool report"));
}

TEST_F(CommitSubjectsHookTest, ARefusalWithNoParentToTryAgainStands) {
  runner_.Say("git rev-parse --verify --quiet HEAD~1", Exit(kAbsent));
  Tool("weakens_tool", kOnHead, Exit(kRefused, "report\n"));
  Tool("grows_tool", kOnHead, Exit(0));
  CommitToolsVerdict verdict = CheckCommitTools(runner_, input_);
  EXPECT_THAT(verdict.refusals, SizeIs(1));
  EXPECT_FALSE(runner_.Ran("-p HEAD~1"));
}

struct MergeHeadAnswer {
  std::string_view name;
  int exit;
  std::string output;
};

class CommitSubjectsHookMergeHeadTest
    : public CommitSubjectsHookTest,
      public testing::WithParamInterface<MergeHeadAnswer> {};

// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_P(CommitSubjectsHookMergeHeadTest, TheCommitIsNotJudged) {
  runner_.answers.insert(runner_.answers.begin(),
                         {"git rev-parse --verify --quiet MERGE_HEAD",
                          Exit(GetParam().exit, GetParam().output)});
  CommitToolsVerdict verdict = CheckCommitTools(runner_, input_);
  EXPECT_THAT(verdict.refusals, IsEmpty());
  EXPECT_FALSE(runner_.Ran("write-tree"));
}

// NOLINTNEXTLINE(modernize-type-traits): gtest macro expansion.
INSTANTIATE_TEST_SUITE_P(
    Cases, CommitSubjectsHookMergeHeadTest,
    testing::Values(MergeHeadAnswer{"AMergeCommitIsNotJudged", 0, "m\n"},
                    MergeHeadAnswer{"AGitThatCannotAnswerLetsTheCommitThrough",
                                    kGitFatal, "fatal\n"}),
    bedrock::CaseName());

TEST_F(CommitSubjectsHookTest, AFirstCommitIsNotJudged) {
  runner_.answers.insert(
      runner_.answers.begin(),
      {"git rev-parse --verify --quiet HEAD^{commit}", Exit(kAbsent)});
  CommitToolsVerdict verdict = CheckCommitTools(runner_, input_);
  EXPECT_THAT(verdict.refusals, IsEmpty());
  EXPECT_THAT(verdict.warnings, IsEmpty());
  EXPECT_FALSE(runner_.Ran("write-tree"));
}

TEST_F(CommitSubjectsHookTest, AMissingToolIsOneWarningAndTheOtherStillRuns) {
  CommitToolsInput input = input_;
  input.tools_directory = absl::StrCat(work_, "/only-weakens");
  std::string weakens = absl::StrCat(input.tools_directory, "/weakens_tool");
  ASSERT_THAT(ScriptWriteFile(weakens, "binary"), IsOk());
  ASSERT_THAT(ScriptWriteFile(HookManifestPath(weakens), ""), IsOk());
  runner_.Say(weakens, Exit(0));
  CommitToolsVerdict verdict = CheckCommitTools(runner_, input);
  ASSERT_THAT(verdict.warnings, SizeIs(1));
  EXPECT_THAT(verdict.warnings.front(), HasSubstr("grows_tool"));
  EXPECT_THAT(verdict.warnings.front(),
              HasSubstr("bazel run //tools:install_hooks"));
  EXPECT_FALSE(runner_.Ran("/grows_tool --workspace"));
  EXPECT_TRUE(runner_.Ran("/weakens_tool --workspace"));
}

TEST_F(CommitSubjectsHookTest, NoToolInstalledMeansNoGitIsAsked) {
  CommitToolsInput input = input_;
  input.tools_directory = absl::StrCat(work_, "/nowhere");
  CommitToolsVerdict verdict = CheckCommitTools(runner_, input);
  ASSERT_THAT(verdict.warnings, SizeIs(1));
  EXPECT_THAT(verdict.warnings.front(), HasSubstr("weakens_tool, grows_tool"));
  EXPECT_FALSE(runner_.Ran("write-tree"));
}

// No proof: none was tried, because FitOf reads manifest files and calls stat
// on a real directory in TEST_TMPDIR, which crux-llvm cannot execute.
TEST_F(CommitSubjectsHookTest, AToolWhoseSourceContentChangedIsStale) {
  ASSERT_THAT(ScriptWriteFile(absl::StrCat(work_, "/tools/weakens_a.cc"), "."),
              IsOk());
  ASSERT_THAT(ScriptSetModificationTime(
                  absl::StrCat(work_, "/tools/weakens_a.cc"), kOldTime),
              IsOk());
  SetTime("weakens_tool", kNewerTime);
  WriteManifest("weakens_tool",
                absl::StrCat(kOldBlob, " tools/weakens_a.cc\n"));
  runner_.Say(
      "git ls-files --cached --others --exclude-standard -- tools/weakens_* "
      "MODULE.bazel",
      Exit(0, "tools/weakens_a.cc\n"));
  runner_.Say("git hash-object", Exit(0, absl::StrCat(kNewBlob, "\n")));
  BothAccept();
  CommitToolsVerdict verdict = CheckCommitTools(runner_, input_);
  ASSERT_THAT(verdict.warnings, SizeIs(1));
  EXPECT_THAT(verdict.warnings.front(), HasSubstr("weakens_tool"));
  EXPECT_THAT(verdict.warnings.front(), Not(HasSubstr("grows_tool")));
  EXPECT_FALSE(runner_.Ran("/weakens_tool --workspace"));
}

// MODULE.bazel pins bedrock, which grows_tool and most of weakens_tool are made
// from.
// No proof: none was tried, because FitOf reads manifest files and calls stat
// on a real directory in TEST_TMPDIR, which crux-llvm cannot execute.
TEST_F(CommitSubjectsHookTest, AToolWhosePinChangedIsStale) {
  std::string pin = absl::StrCat(work_, "/MODULE.bazel");
  ASSERT_THAT(ScriptWriteFile(pin, "."), IsOk());
  for (std::string_view tool : {"weakens_tool", "grows_tool"}) {
    WriteManifest(tool, absl::StrCat(kOldBlob, " MODULE.bazel\n"));
  }
  runner_.Say(
      "git ls-files --cached --others --exclude-standard -- tools/weakens_* "
      "MODULE.bazel",
      Exit(0, "MODULE.bazel\n"));
  constexpr char kPinAlone[] =
      "git ls-files --cached --others --exclude-standard -- MODULE.bazel";
  runner_.Say(kPinAlone, Exit(0, "MODULE.bazel\n"));
  runner_.Say("git hash-object", Exit(0, absl::StrCat(kNewBlob, "\n")));
  BothAccept();
  CommitToolsVerdict verdict = CheckCommitTools(runner_, input_);
  ASSERT_THAT(verdict.warnings, SizeIs(1));
  EXPECT_THAT(verdict.warnings.front(), HasSubstr("weakens_tool, grows_tool"));
  EXPECT_TRUE(runner_.Ran(kPinAlone));
  EXPECT_FALSE(runner_.Ran("_tool --workspace"));
}

// Unchanged sources with newer mtimes are ready; a missing manifest is stale.
// No proof: none was tried, because FitOf reads manifest files and calls stat
// on a real directory in TEST_TMPDIR, which crux-llvm cannot execute.
TEST_F(CommitSubjectsHookTest,
       UnchangedSourcesAreReadyAndMissingRecordIsStale) {
  std::string source = absl::StrCat(work_, "/tools/weakens_a.cc");
  ASSERT_THAT(ScriptWriteFile(source, "."), IsOk());
  ASSERT_THAT(ScriptSetModificationTime(source, kNewerTime), IsOk());
  SetTime("weakens_tool", kOldTime);
  WriteManifest("weakens_tool",
                absl::StrCat(kOldBlob, " tools/weakens_a.cc\n"));
  runner_.Say(
      "git ls-files --cached --others --exclude-standard -- tools/weakens_* "
      "MODULE.bazel",
      Exit(0, "tools/weakens_a.cc\n"));
  runner_.Say("git hash-object", Exit(0, absl::StrCat(kOldBlob, "\n")));
  BothAccept();
  EXPECT_THAT(CheckCommitTools(runner_, input_).warnings, IsEmpty());
  // Without a recorded manifest, the tool is stale.
  CommitToolsInput input = input_;
  input.tools_directory = absl::StrCat(work_, "/no-manifest");
  ASSERT_THAT(
      ScriptWriteFile(absl::StrCat(input.tools_directory, "/weakens_tool"),
                      "binary"),
      IsOk());
  ASSERT_THAT(ScriptWriteFile(
                  absl::StrCat(input.tools_directory, "/grows_tool"), "binary"),
              IsOk());
  ASSERT_THAT(ScriptWriteFile(HookManifestPath(absl::StrCat(
                                  input.tools_directory, "/grows_tool")),
                              ""),
              IsOk());
  runner_.Say(absl::StrCat(input.tools_directory, "/grows_tool"), Exit(0));
  CommitToolsVerdict verdict = CheckCommitTools(runner_, input);
  ASSERT_THAT(verdict.warnings, SizeIs(1));
  EXPECT_THAT(verdict.warnings.front(), HasSubstr("weakens_tool"));
  EXPECT_THAT(verdict.warnings.front(), Not(HasSubstr("grows_tool")));
}

// Failures computing hashes or statting a non-missing path leave the tool ready
// in CheckCommitTools and report an error directly from HookSourceManifest.
// No proof: none was tried, because HookSourceManifest calls stat on real
// paths in TEST_TMPDIR, which crux-llvm cannot execute.
TEST_F(CommitSubjectsHookTest, HashObjectAndStatErrorsSurfaceFromManifest) {
  std::string file = absl::StrCat(work_, "/tools/weakens_a.cc");
  ASSERT_THAT(ScriptWriteFile(file, "."), IsOk());
  runner_.Say("git ls-files", Exit(0, "tools/weakens_a.cc\n"));
  runner_.Fail("git hash-object");
  EXPECT_THAT(HookSourceManifest(runner_, work_, kWeakensToolSources),
              Not(IsOk()));
  runner_.Say("git hash-object", Exit(kGitFatal, "fatal\n"));
  EXPECT_THAT(HookSourceManifest(runner_, work_, kWeakensToolSources),
              Not(IsOk()));
  runner_.Say("git hash-object", Exit(0, ""));
  EXPECT_THAT(HookSourceManifest(runner_, work_, kWeakensToolSources),
              Not(IsOk()));
  // A path under a regular file fails stat with ENOTDIR, not ENOENT.
  runner_.Say("git ls-files", Exit(0, "tools/weakens_a.cc/child\n"));
  EXPECT_THAT(HookSourceManifest(runner_, work_, kWeakensToolSources),
              Not(IsOk()));
}

TEST_F(CommitSubjectsHookTest, ASourceListGitCannotGiveIsNoStaleness) {
  runner_.answers.insert(runner_.answers.begin(),
                         {"git ls-files", Exit(kGitFatal, "fatal\n")});
  BothAccept();
  EXPECT_THAT(CheckCommitTools(runner_, input_).warnings, IsEmpty());
}

TEST_F(CommitSubjectsHookTest, ASourceListGitCannotRunIsNoStaleness) {
  runner_.answers.insert(runner_.answers.begin(),
                         {"git ls-files", absl::UnavailableError("no git")});
  BothAccept();
  EXPECT_THAT(CheckCommitTools(runner_, input_).warnings, IsEmpty());
}

TEST_F(CommitSubjectsHookTest, AGitThatCannotRunMeansNoCommitIsBuilt) {
  runner_.answers.insert(runner_.answers.begin(),
                         {"git rev-parse --verify --quiet MERGE_HEAD",
                          absl::UnavailableError("no git")});
  EXPECT_THAT(CheckCommitTools(runner_, input_).refusals, IsEmpty());
  EXPECT_FALSE(runner_.Ran("write-tree"));
}

TEST_F(CommitSubjectsHookTest, AToolThatCannotJudgeIsAWarningNotARefusal) {
  Tool("weakens_tool", kOnHead, Exit(kBroken, "internal error\nmore\n"));
  runner_.Fail(absl::StrCat(tools_, "/grows_tool"));
  CommitToolsVerdict verdict = CheckCommitTools(runner_, input_);
  EXPECT_THAT(verdict.refusals, IsEmpty());
  ASSERT_THAT(verdict.warnings, SizeIs(kBothTools));
  EXPECT_THAT(verdict.warnings.front(), HasSubstr("exit 7: internal error"));
  EXPECT_THAT(verdict.warnings.front(), Not(HasSubstr("more")));
  EXPECT_THAT(verdict.warnings.back(), HasSubstr("cannot run it"));
}

TEST_F(CommitSubjectsHookTest, ACommitGitCannotBuildIsAWarning) {
  runner_.answers.insert(runner_.answers.begin(),
                         {"git write-tree", Exit(kGitFatal, "unmerged\n")});
  CommitToolsVerdict verdict = CheckCommitTools(runner_, input_);
  ASSERT_THAT(verdict.warnings, SizeIs(1));
  EXPECT_THAT(verdict.warnings.front(), HasSubstr("write-tree"));
  runner_.answers.insert(runner_.answers.begin(),
                         {"git write-tree", Exit(0, kTree)});
  runner_.answers.insert(runner_.answers.begin(),
                         {"git commit-tree", Exit(kGitFatal, "no identity\n")});
  verdict = CheckCommitTools(runner_, input_);
  ASSERT_THAT(verdict.warnings, SizeIs(1));
  EXPECT_THAT(verdict.warnings.front(), HasSubstr("no identity"));
  runner_.answers.insert(runner_.answers.begin(),
                         {"git commit-tree", absl::InternalError("gone")});
  verdict = CheckCommitTools(runner_, input_);
  EXPECT_THAT(verdict.warnings, SizeIs(1));
  runner_.answers.insert(runner_.answers.begin(),
                         {"git write-tree", absl::InternalError("gone")});
  EXPECT_THAT(CheckCommitTools(runner_, input_).warnings, SizeIs(1));
}

TEST_F(CommitSubjectsHookTest, TheParentCommitMayFailToBuildToo) {
  Tool("weakens_tool", kOnHead, Exit(kRefused, "report\n"));
  Tool("grows_tool", kOnHead, Exit(0));
  runner_.answers.insert(
      runner_.answers.begin(),
      {absl::StrCat("git commit-tree ", kTree, " -p HEAD~1"), Exit(kGitFatal)});
  CommitToolsVerdict verdict = CheckCommitTools(runner_, input_);
  EXPECT_THAT(verdict.refusals, IsEmpty());
  EXPECT_THAT(verdict.warnings, SizeIs(1));
}

// What the gate accepts and the commit alone does not: the branch judged as
// one range (BranchAccepts in commit_subjects_hook.cc).
TEST_F(CommitSubjectsHookTest, ABranchTheGateAcceptsIsNoRefusal) {
  RefusedBothWays();
  runner_.Say("git merge-base origin/main HEAD", Exit(0, "b\n"));
  runner_.Say("git rev-list --reverse b..HEAD", Exit(0, "o1\no2\n"));
  Tool("weakens_tool", kOnHead, Exit(0), "", "o1");
  CommitToolsVerdict verdict = CheckCommitTools(runner_, input_);
  EXPECT_THAT(verdict.refusals, IsEmpty());
  EXPECT_THAT(verdict.reports, IsEmpty());
  EXPECT_THAT(verdict.warnings, IsEmpty());
}

TEST_F(CommitSubjectsHookTest, ABranchOnTopOfTheParentIsTriedToo) {
  // The commit may amend HEAD: its branch is the one ending at HEAD~1.
  RefusedBothWays();
  runner_.Say("git merge-base origin/main HEAD~1", Exit(0, "b2\n"));
  runner_.Say("git rev-list --reverse b2..HEAD~1", Exit(0, "p1\n"));
  Tool("weakens_tool", kOnParent, Exit(0), "", "p1");
  EXPECT_THAT(CheckCommitTools(runner_, input_).refusals, IsEmpty());
}

TEST_F(CommitSubjectsHookTest, ABranchThatAlsoRefusesLeavesTheRefusal) {
  RefusedBothWays();
  runner_.Say("git rev-list --reverse", Exit(0, "o1\n"));
  Tool("weakens_tool", kOnHead, Exit(kRefused, "report\n"), "", "o1");
  Tool("weakens_tool", kOnParent, Exit(kRefused, "report\n"), "", "o1");
  CommitToolsVerdict verdict = CheckCommitTools(runner_, input_);
  ASSERT_THAT(verdict.refusals, SizeIs(1));
  EXPECT_EQ(verdict.reports, "report\n");
}

TEST_F(CommitSubjectsHookTest, ACommitFirstOnItsBranchIsJudgedAlone) {
  // An empty range, with main known and fresh: the gate's own judgement of
  // one commit is the refusal.
  RefusedBothWays();
  CommitToolsVerdict verdict = CheckCommitTools(runner_, input_);
  EXPECT_THAT(verdict.refusals, SizeIs(1));
  EXPECT_THAT(verdict.warnings, IsEmpty());
}

// When the hook cannot learn what main is, a refusal that rests on it does
// not stand: a warning that says which, and the commit goes through.
TEST_F(CommitSubjectsHookTest, AnOriginThatIsNoLocalPathIsNeverFetched) {
  RefusedBothWays();
  runner_.Say("git remote get-url origin",
              Exit(0, "git@github.com:example/dcfs.git\n"));
  CommitToolsVerdict verdict = CheckCommitTools(runner_, input_);
  EXPECT_THAT(verdict.refusals, IsEmpty());
  ASSERT_THAT(verdict.warnings, SizeIs(1));
  EXPECT_THAT(verdict.warnings.front(), HasSubstr("is not a local path"));
  EXPECT_FALSE(runner_.Ran("git fetch"));
}

TEST_F(CommitSubjectsHookTest, NoRemoteOriginIsMainUnknown) {
  RefusedBothWays();
  runner_.Say("git remote get-url origin", Exit(kGitFatal, "no such remote\n"));
  CommitToolsVerdict verdict = CheckCommitTools(runner_, input_);
  EXPECT_THAT(verdict.refusals, IsEmpty());
  ASSERT_THAT(verdict.warnings, SizeIs(1));
  EXPECT_THAT(verdict.warnings.front(), HasSubstr("there is no remote origin"));
  EXPECT_FALSE(runner_.Ran("git fetch"));
  runner_.Fail("git remote get-url origin");
  EXPECT_THAT(CheckCommitTools(runner_, input_).refusals, IsEmpty());
}

TEST_F(CommitSubjectsHookTest, AFetchThatFailsIsMainUnknown) {
  RefusedBothWays();
  runner_.Say("git fetch", Exit(kGitFatal, "unreachable\n"));
  CommitToolsVerdict verdict = CheckCommitTools(runner_, input_);
  EXPECT_THAT(verdict.refusals, IsEmpty());
  ASSERT_THAT(verdict.warnings, SizeIs(1));
  EXPECT_THAT(verdict.warnings.front(),
              HasSubstr("git fetch origin main failed"));
  runner_.Fail("git fetch");
  EXPECT_THAT(CheckCommitTools(runner_, input_).refusals, IsEmpty());
}

TEST_F(CommitSubjectsHookTest, NoMainRefAfterTheFetchIsMainUnknown) {
  RefusedBothWays();
  runner_.Say("git rev-parse --verify --quiet origin/main", Exit(kAbsent));
  CommitToolsVerdict verdict = CheckCommitTools(runner_, input_);
  EXPECT_THAT(verdict.refusals, IsEmpty());
  ASSERT_THAT(verdict.warnings, SizeIs(1));
  EXPECT_THAT(verdict.warnings.front(), HasSubstr("there is no origin/main"));
}

TEST_F(CommitSubjectsHookTest, NoMergeBaseIsMainUnknown) {
  RefusedBothWays();
  runner_.Say("git merge-base", Exit(kAbsent));
  CommitToolsVerdict verdict = CheckCommitTools(runner_, input_);
  EXPECT_THAT(verdict.refusals, IsEmpty());
  ASSERT_THAT(verdict.warnings, SizeIs(1));
  EXPECT_THAT(verdict.warnings.front(), HasSubstr("no merge base"));
  runner_.Fail("git merge-base");
  EXPECT_THAT(CheckCommitTools(runner_, input_).refusals, IsEmpty());
}

TEST_F(CommitSubjectsHookTest, ABranchGitCannotListIsMainUnknown) {
  RefusedBothWays();
  runner_.Say("git rev-list --reverse", Exit(kGitFatal, "bad\n"));
  CommitToolsVerdict verdict = CheckCommitTools(runner_, input_);
  EXPECT_THAT(verdict.refusals, IsEmpty());
  ASSERT_THAT(verdict.warnings, SizeIs(1));
  EXPECT_THAT(verdict.warnings.front(), HasSubstr("cannot list the branch"));
  runner_.Fail("git rev-list --reverse");
  EXPECT_THAT(CheckCommitTools(runner_, input_).refusals, IsEmpty());
}

TEST_F(CommitSubjectsHookTest,
       AParentCommitGitCannotBuildLetsTheCommitThrough) {
  RefusedBothWays();
  runner_.Say("git rev-list --reverse", Exit(0, "o1\n"));
  // The third build, the branch's own, fails.
  std::string key = absl::StrCat("git commit-tree ", kTree, " -p HEAD -m");
  runner_.skip[key] = 1;
  runner_.Say(key, Exit(kGitFatal, "no identity\n"));
  CommitToolsVerdict verdict = CheckCommitTools(runner_, input_);
  EXPECT_THAT(verdict.refusals, IsEmpty());
  ASSERT_THAT(verdict.warnings, SizeIs(1));
  EXPECT_THAT(verdict.warnings.front(), HasSubstr("no identity"));
}

// A stale main ref makes the range too long, so it is fetched once, and only
// from an origin that is a local path.
TEST_F(CommitSubjectsHookTest, ALocalOriginIsFetchedOnceBeforeTheBranchRound) {
  RefusedBothWays();
  runner_.Say("git rev-list --reverse", Exit(0, "o1\n"));
  Tool("weakens_tool", kOnHead, Exit(kRefused, "report\n"), "", "o1");
  Tool("weakens_tool", kOnParent, Exit(kRefused, "report\n"), "", "o1");
  EXPECT_THAT(CheckCommitTools(runner_, input_).refusals, SizeIs(1));
  size_t fetches = 0;
  size_t merge_bases_before_the_fetch = 0;
  for (const std::string &line : runner_.lines) {
    if (absl::StrContains(line, "git fetch")) ++fetches;
    if (absl::StrContains(line, "git merge-base") && fetches == 0) {
      ++merge_bases_before_the_fetch;
    }
  }
  EXPECT_EQ(fetches, 1);
  EXPECT_EQ(merge_bases_before_the_fetch, 0);
}

TEST_F(CommitSubjectsHookTest, TheHookToolsDirectoryIsInTheGitCommonDirectory) {
  ScriptedRunner runner;
  runner.Say("git rev-parse --path-format=absolute --git-common-dir",
             Exit(0, "/repo/.git\n"));
  EXPECT_EQ(HookToolsDirectory(runner), "/repo/.git/dcfs-hooks");
  ScriptedRunner failing;
  failing.Say("git rev-parse", Exit(kGitFatal));
  EXPECT_EQ(HookToolsDirectory(failing), "");
  ScriptedRunner none;
  EXPECT_EQ(HookToolsDirectory(none), "");
}

// `commit-msg<TAB>MESSAGE<NUL>`, as the hook pipes it.
std::string Piped(std::string_view message) {
  return absl::StrCat("commit-msg\t", message, std::string(1, '\0'));
}

TEST_F(CommitSubjectsHookTest, ABadSubjectRefusesBeforeAnyToolRuns) {
  runner_.Say("git interpret-trailers", Exit(0, "Co-Authored-By: N/A\n"));
  CommitHookResult result = RunCommitMessageHook(
      runner_, Piped(absl::StrCat(std::string(kTooLong, 'x'), "\n")));
  EXPECT_EQ(result.exit_code, 1);
  EXPECT_THAT(result.error_output, HasSubstr("subject"));
  EXPECT_FALSE(runner_.Ran("write-tree"));
}

TEST_F(CommitSubjectsHookTest, AGoodMessageGoesToTheToolsWithoutItsFraming) {
  runner_.Say("git interpret-trailers", Exit(0, "Co-Authored-By: N/A\n"));
  runner_.Say("git rev-parse --path-format=absolute --git-common-dir",
              Exit(0, absl::StrCat(work_, "\n")));
  // The scratch directory is the common directory: its dcfs-hooks holds the
  // tools of SetUp.
  BothAccept(".");
  CommitHookResult result = RunCommitMessageHook(runner_, Piped(kMessage));
  EXPECT_EQ(result.exit_code, 0) << result.error_output;
  EXPECT_TRUE(runner_.Ran(absl::StrCat("-p HEAD -m ", kMessage)));
  EXPECT_FALSE(runner_.Ran("commit-msg\t"));
}

TEST_F(CommitSubjectsHookTest, ARefusedCommitFailsTheHookWithTheReport) {
  runner_.Say("git interpret-trailers", Exit(0, "Co-Authored-By: N/A\n"));
  runner_.Say("git rev-parse --path-format=absolute --git-common-dir",
              Exit(0, absl::StrCat(work_, "\n")));
  Tool("weakens_tool", kOnHead, Exit(kRefused, "REPORT\n"), ".");
  Tool("weakens_tool", kOnParent, Exit(kRefused, "REPORT\n"), ".");
  Tool("grows_tool", kOnHead, Exit(0), ".");
  CommitHookResult result = RunCommitMessageHook(runner_, Piped(kMessage));
  EXPECT_EQ(result.exit_code, 1);
  EXPECT_THAT(result.error_output, HasSubstr("REPORT\nweakens_tool refuses"));
}

TEST_F(CommitSubjectsHookTest, AWarningIsPrintedAndTheHookPasses) {
  runner_.Say("git interpret-trailers", Exit(0, "Co-Authored-By: N/A\n"));
  runner_.Say("git rev-parse --path-format=absolute --git-common-dir",
              Exit(0, "/nowhere\n"));
  CommitHookResult result = RunCommitMessageHook(runner_, Piped(kMessage));
  EXPECT_EQ(result.exit_code, 0);
  EXPECT_THAT(result.error_output, HasSubstr("install_hooks"));
}

}  // namespace
}  // namespace dcfs
