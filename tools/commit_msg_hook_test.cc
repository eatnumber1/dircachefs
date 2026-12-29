// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The commit-msg hook (tools/githooks/commit-msg, tools/commit_msg_hook.cc) and
// what it runs, with real git and commits.

#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status_matchers.h"
#include "absl/strings/str_cat.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/hooked_repo.h"
#include "tools/script_test.h"
#include "weakens/process_runner.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::testing::AllOf;
using ::testing::HasSubstr;
using ::testing::Not;

constexpr std::string_view kBad = "25.1: bad\n\nBody.\n";
constexpr std::string_view kWaived = "Weakens: it is covered\n";
constexpr std::string_view kTest = "tools/a_test.py";
constexpr std::string_view kInstall =
    "build --config=remote --remote_download_outputs=toplevel "
    "//tools:install_hooks\n";
constexpr std::string_view kSee = "; see docs/rules/process/test-weakening.md";

void Accepts(const ScriptOutcome &run) {
  EXPECT_EQ(run.exit_code, 0) << run.output;
}

// With nothing to say.
void AcceptsQuietly(const ScriptOutcome &run) {
  Accepts(run);
  EXPECT_EQ(run.output, "");
}

void Refuses(const ScriptOutcome &run, std::string_view why) {
  EXPECT_NE(run.exit_code, 0);
  EXPECT_THAT(run.output, HasSubstr(why));
}

// A file with a test case of each name.
std::string Cases(std::initializer_list<std::string_view> names) {
  std::string text = "class T:\n";
  for (std::string_view name : names) {
    absl::StrAppend(&text, "    def test_", name,
                    "(self):\n        self.assertEqual(1, 1)\n");
  }
  return text;
}

ScriptOutcome CommitTest(const HookedRepo &repo, const std::string &text,
                         std::string_view trailers = "") {
  return repo.CommitFiles({{std::string(kTest), text}}, "change", trailers);
}

ScriptOutcome CommitList(const HookedRepo &repo, std::string_view rows,
                         std::string_view trailers = "") {
  return repo.CommitFiles(
      {{"tools/x_list.txt", absl::StrCat("# shrink-only: lines\n", rows)}},
      "list", trailers);
}

ScriptOutcome Amend(const HookedRepo &repo, std::string_view trailers = "") {
  return repo.TryGit({"commit", "-q", "--amend", "-F", "-"},
                     {.input = GoodMessage("amended", trailers)});
}

class CommitMsgHookTest : public ::testing::Test {
 protected:
  // HEAD has a file with two test cases.
  void HaveTests() const { Accepts(CommitTest(repo_, Cases({"one", "two"}))); }

  HookedRepo repo_{"hooks test"};
};

TEST_F(CommitMsgHookTest, AcceptsAGoodMessageWithoutBazel) {
  repo_.PutBazel();
  AcceptsQuietly(repo_.CommitMessage(GoodMessage("good")));
  EXPECT_EQ(repo_.BazelLog(), "");
}

// docs/style.md, Commit body: every commit names its co-author.
TEST_F(CommitMsgHookTest, RefusesAMessageWithoutACoAuthor) {
  Refuses(repo_.CommitMessage(kBad), "missing Co-Authored-By trailer");
}

// git-stripspace(1): the template's comments, longer than a line may be, are no
// part of the message. The file stays as it is.
TEST_F(CommitMsgHookTest, AcceptsAnEditorsMessageWithItsTemplate) {
  constexpr size_t kLongPath = 80;
  std::string comment =
      absl::StrCat("# modified: ", std::string(kLongPath, 'p'));
  std::string message =
      absl::StrCat(comment, "\n", GoodMessage("editor message"), comment, "\n");
  repo_.Write("editor message", message);
  Accepts(
      repo_.Run(repo_.Path("tools/githooks/commit-msg"), {"editor message"}));
  EXPECT_THAT(ScriptReadFile(repo_.Path("editor message")),
              IsOkAndHolds(message));
}

// docs/style.md, Docs and commits: a subject and prose have at most 72 columns.
TEST_F(CommitMsgHookTest, JudgesTheWidths) {
  constexpr size_t kMaxColumns = 72;
  std::string widest(kMaxColumns, 'x');
  Refuses(repo_.CommitMessage(absl::StrCat(widest, "x\n")),
          "subject is 73 columns (max 72)");
  Refuses(repo_.CommitMessage(absl::StrCat("25.1: short\n\n", widest,
                                           "x\n\nCo-Authored-By: N/A\n")),
          "body line 2 is 73 columns (max 72)");
  // Without a last newline.
  Accepts(repo_.CommitMessage(
      absl::StrCat(widest, "\n\n", widest, "\n\nCo-Authored-By: N/A")));
}

TEST_F(CommitMsgHookTest, FailsWhenTheMessageFileIsMissing) {
  Refuses(
      repo_.Run(repo_.Path("tools/githooks/commit-msg"), {"missing message"}),
      "missing message");
}

// With no program yet, Bazel builds it, and it installs itself: the next commit
// does without Bazel.
TEST_F(CommitMsgHookTest, AMissingProgramIsBuiltAndInstalled) {
  repo_.PutBazel();
  repo_.Run("rm", {repo_.InstalledHook()});
  ScriptOutcome run = repo_.CommitMessage(GoodMessage("good"));
  Accepts(run);
  EXPECT_THAT(run.output, HasSubstr("commit_msg_hook is missing; building "
                                    "//tools:commit_msg_hook"));
  std::string log = repo_.BazelLog();
  EXPECT_THAT(log, AllOf(HasSubstr("--remote_download_outputs=toplevel "
                                   "--noshow_progress --ui_event_filters=-info "
                                   "//tools:commit_msg_hook\n"),
                         HasSubstr(kInstall)));
  Refuses(repo_.CommitMessage(kBad), "missing Co-Authored-By trailer");
  EXPECT_EQ(repo_.BazelLog(), log);
}

TEST_F(CommitMsgHookTest, AMissingProgramStillRefuses) {
  repo_.PutBazel();
  repo_.Run("rm", {repo_.InstalledHook()});
  Refuses(repo_.CommitMessage(kBad), "missing Co-Authored-By trailer");
}

// A lane may name the work tree's hooks by an absolute path too.
TEST_F(CommitMsgHookTest, AMissingProgramIsBuiltWithAnAbsoluteHooksPath) {
  repo_.PutBazel();
  repo_.Git({"config", "core.hooksPath", repo_.Path("tools/githooks")});
  repo_.Run("rm", {"-r", ".git/dcfs-hooks"});
  Refuses(repo_.CommitMessage(kBad), "missing Co-Authored-By trailer");
  Accepts(repo_.CommitMessage(GoodMessage("good")));
}

// A copy older than its sources is replaced first. Bazel's output is kept out
// of the commit's: only the hook's note is shown.
TEST_F(CommitMsgHookTest, AStaleProgramIsInstalledAgainQuietly) {
  for (std::string_view source :
       {"tools/commit_subjects.cc", "tools/commit_msg_hook.cc",
        "tools/git_hook.h"}) {
    HookedRepo repo("stale");
    repo.PutBazel();
    repo.Write(source, "// newer than the installed copy\n");
    ASSERT_THAT(ScriptSetModificationTime(repo.InstalledHook(), 1), IsOk());
    ScriptOutcome run = repo.CommitMessage(GoodMessage("good"));
    Accepts(run);
    EXPECT_THAT(run.output, AllOf(HasSubstr("commit_msg_hook is stale"),
                                  Not(HasSubstr("Streaming"))));
    EXPECT_EQ(repo.BazelLog(), kInstall);
    // The new copy is as good as its sources.
    Refuses(repo.CommitMessage(kBad), "missing Co-Authored-By trailer");
    EXPECT_EQ(repo.BazelLog(), kInstall);
  }
}

// A source dated in the future leaves every copy stale: the hook installs once
// for the commit and judges it.
TEST_F(CommitMsgHookTest, ASourceFromTheFutureIsNoLoop) {
  constexpr int64_t kIn2100 = 4'102'444'800;
  repo_.PutBazel();
  repo_.Write("tools/git_hook.cc", "// later\n");
  ASSERT_THAT(
      ScriptSetModificationTime(repo_.Path("tools/git_hook.cc"), kIn2100),
      IsOk());
  Refuses(repo_.CommitMessage(kBad), "missing Co-Authored-By trailer");
  EXPECT_EQ(repo_.BazelLog(), kInstall);
}

// A fresh worktree writes every file with a newer modification time than the
// installed copy, without changing any source: the hook must not build.
// No proof: none was tried, because the hook's staleness check runs real git
// and filesystem subprocesses that crux-llvm cannot execute.
TEST_F(CommitMsgHookTest, UnchangedSourcesWithNewerTimesDoNotBuild) {
  repo_.Write("tools/commit_msg_hook.cc", "// version 1\n");
  repo_.Write("tools/git_hook.cc", "// version 1\n");
  repo_.InstallHooks();
  repo_.PutBazel();
  ASSERT_THAT(ScriptSetModificationTime(repo_.InstalledHook(), 1), IsOk());
  AcceptsQuietly(repo_.CommitMessage(GoodMessage("worktree commit")));
  EXPECT_EQ(repo_.BazelLog(), "");
}

// A changed source whose modification time is older than the installed copy
// must still be noticed and trigger a rebuild.
// No proof: none was tried, because the hook's staleness check runs real git
// and filesystem subprocesses that crux-llvm cannot execute.
TEST_F(CommitMsgHookTest, AChangedSourceWithAnOlderTimeIsStale) {
  repo_.Write("tools/commit_msg_hook.cc", "// version 1\n");
  repo_.InstallHooks();
  repo_.PutBazel();
  repo_.Write("tools/commit_msg_hook.cc", "// version 2\n");
  ASSERT_THAT(
      ScriptSetModificationTime(repo_.Path("tools/commit_msg_hook.cc"), 1),
      IsOk());
  ScriptOutcome run = repo_.CommitMessage(GoodMessage("edited"));
  Accepts(run);
  EXPECT_THAT(run.output, HasSubstr("commit_msg_hook is stale"));
  EXPECT_EQ(repo_.BazelLog(), kInstall);
}

// A missing source manifest is treated as stale so an older install is
// refreshed safely.
// No proof: none was tried, because the hook's staleness check runs real git
// and filesystem subprocesses that crux-llvm cannot execute.
TEST_F(CommitMsgHookTest, AMissingSourceRecordIsStale) {
  repo_.PutBazel();
  repo_.Run("rm", {".git/dcfs-hooks/commit_msg_hook.sources"});
  ScriptOutcome run = repo_.CommitMessage(GoodMessage("missing record"));
  Accepts(run);
  EXPECT_THAT(run.output, HasSubstr("commit_msg_hook is stale"));
  EXPECT_EQ(repo_.BazelLog(), kInstall);
  AcceptsQuietly(repo_.CommitMessage(GoodMessage("fresh again")));
  EXPECT_EQ(repo_.BazelLog(), kInstall);
}

// An install would point the guarded checkout's hooks back at the tree, away
// from the guard's copies: there it is only built and run.
TEST_F(CommitMsgHookTest, TheGuardedCheckoutInstallsNothing) {
  repo_.InstallHooks({"--guard-main"});
  repo_.PutBazel();
  std::string hooks = repo_.Git({"config", "core.hooksPath"});
  repo_.Git({"checkout", "-q", "-b", "work"});
  repo_.Write("tools/git_hook.cc", "// newer\n");
  ASSERT_THAT(ScriptSetModificationTime(repo_.InstalledHook(), 1), IsOk());
  Accepts(repo_.CommitMessage(GoodMessage("stale")));
  Refuses(repo_.CommitMessage(kBad), "missing Co-Authored-By trailer");
  repo_.Run("rm", {repo_.InstalledHook()});
  Accepts(repo_.CommitMessage(GoodMessage("missing")));
  EXPECT_THAT(repo_.BazelLog(), AllOf(HasSubstr("//tools:commit_msg_hook"),
                                      Not(HasSubstr("//tools:install_hooks"))));
  EXPECT_EQ(repo_.Git({"config", "core.hooksPath"}), hooks);
}

// What cannot be built judges nothing, so there is no commit.
TEST_F(CommitMsgHookTest, AFailedBuildShowsBazelAndRefuses) {
  repo_.PutBazel(/*fails=*/true);
  repo_.Write("tools/git_hook.cc", "// newer\n");
  ASSERT_THAT(ScriptSetModificationTime(repo_.InstalledHook(), 1), IsOk());
  Refuses(repo_.CommitMessage(GoodMessage("stale")), "ERROR: the build broke");
  repo_.Run("rm", {repo_.InstalledHook()});
  Refuses(repo_.CommitMessage(GoodMessage("missing")),
          "ERROR: the build broke");
}

// git cannot write its configuration while the lock is there.
TEST_F(CommitMsgHookTest, AFailedInstallRefuses) {
  repo_.PutBazel();
  repo_.Run("rm", {repo_.InstalledHook()});
  repo_.Write(".git/config.lock", "");
  Refuses(repo_.CommitMessage(GoodMessage("good")),
          "bazel-bin/tools/install_hooks failed");
}

// An installer that Bazel says it built and that is not there.
TEST_F(CommitMsgHookTest, AnInstallerThatIsNotThereRefuses) {
  repo_.PutBazel();
  repo_.Run("ln", {"-s", "nowhere", "bazel-bin"});
  repo_.Write("tools/git_hook.cc", "// newer\n");
  ASSERT_THAT(ScriptSetModificationTime(repo_.InstalledHook(), 1), IsOk());
  Refuses(repo_.CommitMessage(GoodMessage("good")),
          "bazel-bin/tools/install_hooks failed");
}

TEST_F(CommitMsgHookTest, AStaleProgramWithNoBazelRefuses) {
  repo_.Write("tools/git_hook.cc", "// newer\n");
  ASSERT_THAT(ScriptSetModificationTime(repo_.InstalledHook(), 1), IsOk());
  Refuses(repo_.CommitMessage(GoodMessage("good")),
          "//tools:install_hooks could not be built");
}

TEST_F(CommitMsgHookTest, AFailedBuildInTheGuardedCheckoutRefuses) {
  repo_.InstallHooks({"--guard-main"});
  repo_.PutBazel(/*fails=*/true);
  repo_.Git({"checkout", "-q", "-b", "work"});
  repo_.Write("tools/git_hook.cc", "// newer\n");
  ASSERT_THAT(ScriptSetModificationTime(repo_.InstalledHook(), 1), IsOk());
  Refuses(repo_.CommitMessage(GoodMessage("good")), "ERROR: the build broke");
}

// A tracked source that the checkout has deleted makes the installed copy
// stale, without failing on the missing file.
// No proof: none was tried, because the hook's staleness check runs real git
// and filesystem subprocesses that crux-llvm cannot execute.
TEST_F(CommitMsgHookTest, ADeletedSourceIsStale) {
  repo_.PutBazel();
  Accepts(repo_.CommitFiles({{"tools/git_hook.cc", "// old\n"}}, "source"));
  std::string after_add = repo_.BazelLog();
  EXPECT_EQ(after_add, kInstall);
  repo_.Run("rm", {"tools/git_hook.cc"});
  ScriptOutcome run = repo_.CommitMessage(GoodMessage("after delete"));
  Accepts(run);
  EXPECT_THAT(run.output, HasSubstr("commit_msg_hook is stale"));
  EXPECT_EQ(repo_.BazelLog(), absl::StrCat(after_add, kInstall));
  AcceptsQuietly(repo_.CommitMessage(GoodMessage("steady")));
  EXPECT_EQ(repo_.BazelLog(), absl::StrCat(after_add, kInstall));
}

// Whichever of the hook's own questions git fails to answer, there is no
// commit. (The checks it then runs leave what git does not tell them to the
// history gate, commit_subjects_hook.cc.)
TEST_F(CommitMsgHookTest, AGitThatFailsRefuses) {
  repo_.Write("message", GoodMessage("good"));
  constexpr size_t kOwnCalls = 4;
  Accepts(repo_.RunWithEachGitFailing(repo_.InstalledHook(), {"message"}, 2,
                                      kOwnCalls));
  // Started from elsewhere, with no copy installed.
  repo_.Run("mv", {repo_.InstalledHook(), ".git/elsewhere"});
  Refuses(repo_.Run(repo_.Path(".git/elsewhere"), {"message"}),
          "commit_msg_hook");
}

TEST_F(CommitMsgHookTest, AWrongUseIsAnError) {
  for (const std::vector<std::string> &args :
       {std::vector<std::string>{}, {"a", "b"}, {"--unknown", "a"}}) {
    ScriptOutcome run = repo_.Run(repo_.InstalledHook(), args);
    EXPECT_EQ(run.exit_code, 2);
    EXPECT_THAT(run.output, HasSubstr("usage: commit_msg_hook"));
  }
}

// The hook also runs the history gate's Weakens: and Grows: checks over the
// commit as it will be (commit_subjects_hook.h).

TEST_F(CommitMsgHookTest, ADeletedTestWithoutWeakensIsRefused) {
  HaveTests();
  std::string before = repo_.Rev("HEAD");
  ScriptOutcome run = CommitTest(repo_, Cases({"one"}));
  Refuses(run, "weakens_tool refuses this commit");
  EXPECT_THAT(run.output, AllOf(HasSubstr("test_two"), HasSubstr("; fix: "),
                                HasSubstr(kSee)));
  EXPECT_EQ(repo_.Rev("HEAD"), before);
}

TEST_F(CommitMsgHookTest, ADeletedTestWithWeakensIsAccepted) {
  HaveTests();
  Accepts(CommitTest(repo_, Cases({"one"}), kWaived));
}

// russ, 2026-12-18: "Fix the weakens trailer so it's only needed on weakening
// tests".
TEST_F(CommitMsgHookTest, AFileNoTestReadsNeedsNoWeakens) {
  HaveTests();
  AcceptsQuietly(repo_.CommitFiles({{"tools/a_tool.py", "x = 1\n"}}, "tool"));
}

// git-commit(1): -a and a path commit with a temporary index, which
// GIT_INDEX_FILE names for the hook.
TEST_F(CommitMsgHookTest, CommitAReadsTheWorkTreeThroughItsOwnIndex) {
  HaveTests();
  repo_.Write(kTest, Cases({"one"}));
  Refuses(repo_.TryGit({"commit", "-q", "-a", "-F", "-"},
                       {.input = GoodMessage("drop")}),
          "weakens_tool refuses");
}

TEST_F(CommitMsgHookTest, APathCommitLeavesOutTheOtherStagedWeakening) {
  HaveTests();
  repo_.Write(kTest, Cases({"one"}));
  repo_.Write("tools/b.py", "y = 1\n");
  repo_.Git({"add", std::string(kTest), "tools/b.py"});
  Accepts(repo_.TryGit({"commit", "-q", "-F", "-", "tools/b.py"},
                       {.input = GoodMessage("other")}));
}

// The hook cannot see an amend: it judges the commit against HEAD, where the
// test is a deleted one, and again against HEAD~1, where the commit adds the
// file (what the history gate will see).
TEST_F(CommitMsgHookTest, AnAmendThatDropsATestTheCommitAddedIsAccepted) {
  Accepts(CommitTest(repo_, "x = 1\n"));
  Accepts(
      repo_.CommitFiles({{"tools/b_test.py", Cases({"one", "two"})}}, "add b"));
  repo_.Write("tools/b_test.py", Cases({"one"}));
  repo_.Git({"add", "tools/b_test.py"});
  Accepts(repo_.TryGit({"commit", "-q", "--amend", "--no-edit"}));
}

TEST_F(CommitMsgHookTest, AnAmendOfAnOrdinaryWeakeningIsStillRefused) {
  HaveTests();
  Accepts(CommitTest(repo_, absl::StrCat(Cases({"one", "two"}), "\n")));
  Accepts(CommitTest(repo_, Cases({"one"}), kWaived));
  std::string before = repo_.Rev("HEAD");
  repo_.Write(kTest, "x = 1\n");
  repo_.Git({"add", std::string(kTest)});
  Refuses(Amend(repo_), "weakens_tool refuses");
  EXPECT_EQ(repo_.Rev("HEAD"), before);
}

TEST_F(CommitMsgHookTest, AnAmendOfOnlyAWeakensMessageIsAccepted) {
  HaveTests();
  Accepts(CommitTest(repo_, Cases({"one"}), kWaived));
  Accepts(Amend(repo_, kWaived));
}

TEST_F(CommitMsgHookTest, AGrownListWithoutGrowsIsRefused) {
  Accepts(CommitList(repo_, "a\n"));
  ScriptOutcome run = CommitList(repo_, "a\nb\n");
  Refuses(run, "grows_tool refuses this commit");
  EXPECT_THAT(run.output, HasSubstr(kSee));
}

// Against HEAD the list did not grow, so the trailer is stale; the gate judges
// it against HEAD~1, where it grew.
TEST_F(CommitMsgHookTest, AnAmendOfOnlyAGrowsMessageIsAccepted) {
  constexpr std::string_view kGrows = "Grows: tools/x_list.txt a reason\n";
  Accepts(CommitList(repo_, "a\n"));
  Accepts(CommitList(repo_, "a\nb\n", kGrows));
  Accepts(Amend(repo_, kGrows));
}

TEST_F(CommitMsgHookTest, AMergeCommitIsLetThrough) {
  HaveTests();
  repo_.Git({"switch", "-q", "-c", "side"});
  Accepts(CommitTest(repo_, Cases({"one"}), kWaived));
  repo_.Git({"switch", "-q", "main"});
  Accepts(repo_.CommitFiles({{"tools/c.py", "z = 1\n"}}, "other"));
  AcceptsQuietly(repo_.TryGit(
      {"merge", "--no-ff", "-q", "-m", GoodMessage("merge side"), "side"}));
}

TEST_F(CommitMsgHookTest, AFirstCommitIsLetThrough) {
  AcceptsQuietly(CommitTest(repo_, Cases({"one", "two"})));
}

void WarnsToInstall(const ScriptOutcome &run) {
  Accepts(run);
  EXPECT_EQ(run.output.find('\n'), run.output.size() - 1) << run.output;
  EXPECT_THAT(run.output, AllOf(HasSubstr("weakens_tool"),
                                HasSubstr("bazel run //tools:install_hooks")));
}

TEST_F(CommitMsgHookTest, AMissingToolWarns) {
  HaveTests();
  repo_.Run("rm", {".git/dcfs-hooks/weakens_tool"});
  WarnsToInstall(CommitTest(repo_, Cases({"one"})));
}

TEST_F(CommitMsgHookTest, AStaleToolWarns) {
  HaveTests();
  Accepts(repo_.CommitFiles({{"tools/weakens_extra.cc", "// newer\n"}}, "src"));
  ASSERT_THAT(
      ScriptSetModificationTime(repo_.Path(".git/dcfs-hooks/weakens_tool"), 1),
      IsOk());
  WarnsToInstall(CommitTest(repo_, Cases({"one"})));
}

// Unchanged tool sources with newer modification times (as in a new worktree)
// do not make weakens_tool stale: it still runs and refuses the commit.
// No proof: none was tried, because the hook runs real git and weakens_tool
// subprocesses that crux-llvm cannot execute.
TEST_F(CommitMsgHookTest, AnUnchangedToolWithNewerSourcesStillRefuses) {
  HaveTests();
  Accepts(repo_.CommitFiles({{"tools/weakens_extra.cc", "// v1\n"}}, "src"));
  repo_.InstallHooks();
  ASSERT_THAT(
      ScriptSetModificationTime(repo_.Path(".git/dcfs-hooks/weakens_tool"), 1),
      IsOk());
  Refuses(CommitTest(repo_, Cases({"one"})),
          "weakens_tool refuses this commit");
}

// A changed tool source with an older modification time still marks the tool
// stale and warns to reinstall it.
// No proof: none was tried, because the hook runs real git and weakens_tool
// subprocesses that crux-llvm cannot execute.
TEST_F(CommitMsgHookTest, AChangedToolSourceWithAnOlderTimeWarns) {
  HaveTests();
  Accepts(repo_.CommitFiles({{"tools/weakens_extra.cc", "// v1\n"}}, "src"));
  repo_.InstallHooks();
  repo_.Write("tools/weakens_extra.cc", "// v2\n");
  ASSERT_THAT(
      ScriptSetModificationTime(repo_.Path("tools/weakens_extra.cc"), 1),
      IsOk());
  WarnsToInstall(CommitTest(repo_, Cases({"one"})));
}

// false(1) exits 1 for any arguments: neither a verdict nor 0.
TEST_F(CommitMsgHookTest, AToolThatCannotJudgeWarns) {
  HaveTests();
  ASSERT_OK_AND_ASSIGN(std::string no_judge,
                       ResolveProgram("false", ScriptEnv("PATH")));
  repo_.Run("cp", {"-L", "--remove-destination", no_judge,
                   ".git/dcfs-hooks/weakens_tool"});
  ScriptOutcome run = CommitTest(repo_, Cases({"one"}));
  Accepts(run);
  EXPECT_THAT(run.output,
              AllOf(HasSubstr("weakens_tool"), HasSubstr("exit 1")));
}

// The gate judges the branch as one range: a test case the branch added is no
// finding when a later commit drops it, as it is when the commit is judged
// alone against its parent.
TEST_F(CommitMsgHookTest, ACaseTheBranchAddedMayGo) {
  Accepts(repo_.CommitFiles({{"tools/base.py", "x = 1\n"}}, "base"));
  repo_.Git({"switch", "-q", "-c", "work"});
  HaveTests();
  Accepts(repo_.CommitFiles({{"tools/other.py", "y = 1\n"}}, "touch"));
  Accepts(CommitTest(repo_, Cases({"one"})));
}

TEST_F(CommitMsgHookTest, AWeakensLineOfAnEarlierCommitOfTheBranchWaives) {
  Accepts(CommitTest(repo_, Cases({"one", "two", "three"})));
  repo_.Git({"switch", "-q", "-c", "work"});
  Accepts(CommitTest(repo_, Cases({"two", "three"}),
                     "Weakens: test_one and test_two are covered elsewhere\n"));
  Accepts(CommitTest(repo_, Cases({"three"})));
}

TEST_F(CommitMsgHookTest, AnOrdinaryWeakeningOnABranchIsStillRefused) {
  HaveTests();
  repo_.Git({"switch", "-q", "-c", "work"});
  Accepts(repo_.CommitFiles({{"tools/other.py", "y = 1\n"}}, "unrelated"));
  std::string before = repo_.Rev("HEAD");
  Refuses(CommitTest(repo_, Cases({"one"})),
          "weakens_tool refuses this commit");
  EXPECT_EQ(repo_.Rev("HEAD"), before);
}

// The hook cannot tell what the branch is, and a false refusal is worse than a
// miss.
TEST_F(CommitMsgHookTest, ABranchWhoseMainIsUnknownIsLetThroughWithAWarning) {
  HaveTests();
  Accepts(repo_.CommitFiles({{"tools/other.py", "y = 1\n"}}, "touch"));
  repo_.Git({"remote", "set-url", "origin", "git@example.com:x/y.git"});
  ScriptOutcome remote = CommitTest(repo_, Cases({"one"}));
  Accepts(remote);
  EXPECT_THAT(remote.output, AllOf(HasSubstr("cannot tell what main is"),
                                   HasSubstr("is not a local path")));
  repo_.Git({"remote", "remove", "origin"});
  ScriptOutcome none = CommitTest(repo_, "x = 1\n");
  Accepts(none);
  EXPECT_THAT(none.output, HasSubstr("there is no remote origin"));
}

// Lanes fetch from each other and seldom from origin, so origin/main is far
// behind: a Weakens: line of any commit since would waive the whole range. The
// hook fetches it once, from a local origin only.
TEST_F(CommitMsgHookTest, AStaleMainIsRefreshedFromALocalOrigin) {
  HookedRepo origin("origin");
  std::string old_main;
  Accepts(CommitTest(origin, Cases({"one", "two"})));
  Accepts(
      origin.CommitFiles({{"tools/z_test.py", Cases({"one", "two"})}}, "m0"));
  old_main = origin.Rev("HEAD");
  Accepts(origin.CommitFiles({{"tools/z_test.py", Cases({"one"})}}, "m1",
                             "Weakens: unrelated\n"));
  std::string waived = origin.Rev("HEAD");
  Accepts(origin.CommitFiles({{"tools/m2.py", "m = 2\n"}}, "m2"));
  repo_.Git({"remote", "set-url", "origin", origin.root()});
  repo_.Git({"fetch", "-q", "--no-write-fetch-head", "origin"});
  // The lane's branch has the waived commit; its origin/main has not: it was
  // last fetched before it.
  repo_.Git({"update-ref", "refs/remotes/origin/main", old_main});
  repo_.Git({"checkout", "-q", "-f", "-b", "work", waived});
  Accepts(repo_.CommitFiles({{"tools/b.py", "b = 1\n"}}, "unrelated"));
  std::string before = repo_.Rev("HEAD");
  Refuses(CommitTest(repo_, Cases({"one"})),
          "weakens_tool refuses this commit");
  EXPECT_EQ(repo_.Rev("HEAD"), before);
  EXPECT_NE(repo_.Run("ls", {".git/FETCH_HEAD"}).exit_code, 0);
}

}  // namespace
}  // namespace dcfs
