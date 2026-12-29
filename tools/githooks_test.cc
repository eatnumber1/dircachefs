// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The guard of main (tools/main_guard.cc) and the installer of the hooks
// (tools/install_hooks.cc), with real git. commit_msg_hook_test.cc has the
// commit-msg hook.

#include <cstddef>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/base/no_destructor.h"
#include "absl/functional/function_ref.h"
#include "absl/status/status_matchers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_replace.h"
#include "absl/strings/str_split.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/case_name.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "re2/re2.h"
#include "tools/git_hook.h"
#include "tools/hooked_repo.h"
#include "tools/script_test.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::Not;
using ::testing::SizeIs;

constexpr std::string_view kOriginMain = "refs/remotes/origin/main";

TEST(HookedRepoTest, RunsNoBackgroundGitWork) {
  HookedRepo repo("quiet");
  EXPECT_EQ(repo.Git({"config", "--get", "maintenance.auto"}), "false");
  EXPECT_EQ(repo.Git({"config", "--get", "gc.auto"}), "0");
}

// A guarded checkout on main, whose branch `feature` adds a file.
class GuardedRepo : public HookedRepo {
 public:
  explicit GuardedRepo(std::string_view name) : HookedRepo(name) {
    // The copied hooks are the scratch repository's own, not dirt.
    Write(".git/info/exclude", "/tools/\n");
    EXPECT_EQ(CommitFiles({{"base.txt", "base\n"}}, "base").exit_code, 0);
    Git({"switch", "-q", "-c", "feature"});
    EXPECT_EQ(CommitFiles({{"feature.txt", "feature\n"}}, "c").exit_code, 0);
    Git({"switch", "-q", "main"});
    old_ = Rev("main");
    new_ = Rev("feature");
    InstallHooks({"--guard-main"});
  }

  // Records that the history gate passed the branch.
  void Record() const {
    Write(absl::StrCat(".git/dcfs-history-gate/passed/", old_, "..", new_), "");
  }

  // Makes `feature` main in another repository, which is origin: the merge
  // queue lands on GitHub, so no gate here records its pass.
  void LandOnOrigin() {
    std::string origin = Path(".git/github");
    Git({"init", "-q", "--bare", origin});
    Git({"push", "-q", origin, "feature:main"});
    Git({"remote", "set-url", "origin", origin});
  }

  ScriptOutcome Merge(std::string_view target) const {
    return TryGit({"merge", "--ff-only", std::string(target)});
  }

  void MovesTo(std::string_view target) const {
    ScriptOutcome run = Merge(target);
    EXPECT_EQ(run.exit_code, 0) << run.output;
    EXPECT_EQ(Rev("main"), new_);
  }

  // What the refusal of `run` says; main has not moved.
  std::string Refused(const ScriptOutcome &run) const {
    EXPECT_NE(run.exit_code, 0);
    EXPECT_THAT(run.output, HasSubstr("refused to move main: "));
    EXPECT_EQ(Rev("main"), old_);
    return run.output;
  }

  void RefusesUnjudged(std::string_view target) const {
    EXPECT_THAT(Refused(Merge(target)),
                AllOf(HasSubstr("the history gate has not passed"),
                      HasSubstr("nor did a fetch find it on origin/main")));
  }

 private:
  std::string old_;
  std::string new_;
};

TEST(MainGuardTest, ACleanCheckoutFastForwards) {
  GuardedRepo repo("clean");
  repo.Record();
  repo.MovesTo("feature");
}

TEST(MainGuardTest, MainFollowsWhatAFetchFoundOnOrigin) {
  int count = 0;
  for (const std::vector<std::string> &fetch :
       {std::vector<std::string>{"fetch", "-q", "origin"},
        {"fetch", "-q", "origin", "main"},
        {"fetch"},
        {"fetch", "--prune", "origin"}}) {
    GuardedRepo repo(absl::StrCat("fetched ", count++));
    repo.LandOnOrigin();
    repo.Git(fetch);
    repo.MovesTo("origin/main");
  }
}

TEST(MainGuardTest, ALocalCommitOnTopOfOriginNeedsTheGate) {
  GuardedRepo repo("on top");
  repo.LandOnOrigin();
  repo.Git({"fetch", "-q", "origin"});
  repo.Git({"switch", "-q", "feature"});
  EXPECT_EQ(repo.CommitMessage(GoodMessage("d")).exit_code, 0);
  repo.Git({"switch", "-q", "main"});
  repo.RefusesUnjudged("feature");
}

TEST(MainGuardTest, AnOriginMainThatNoFetchMovedCountsForNothing) {
  GuardedRepo repo("by hand");
  repo.LandOnOrigin();
  repo.Git(
      {"update-ref", "-m", "by hand", std::string(kOriginMain), "feature"});
  repo.RefusesUnjudged("origin/main");
}

TEST(MainGuardTest, AFetchOfAnotherBranchAsOriginMainCountsForNothing) {
  for (const auto &[place, branch] :
       {std::pair<std::string, std::string>("origin", "other"),
        std::pair<std::string, std::string>(".", "feature")}) {
    GuardedRepo repo(absl::StrCat("another ", branch));
    repo.LandOnOrigin();
    repo.Git({"push", "-q", "origin", "feature:other"});
    repo.Git({"fetch", place, absl::StrCat("+", branch, ":", kOriginMain)});
    repo.RefusesUnjudged("origin/main");
  }
}

// A fetch that finds origin/main where the push put it writes nothing.
TEST(MainGuardTest, AfterAPushTheRefusalSaysHowToFetchAgain) {
  GuardedRepo repo("pushed");
  repo.LandOnOrigin();
  repo.Git({"push", "-q", "origin", "feature:main"});
  repo.Git({"fetch", "origin"});
  EXPECT_EQ(repo.Git({"log", "-g", "-1", "--format=%gs", "origin/main"}),
            "update by push");
  std::string refusal = repo.Refused(repo.Merge("origin/main"));
  std::string advice;
  ASSERT_TRUE(
      RE2::PartialMatch(refusal, "if it landed on GitHub, `([^`]*)`", &advice))
      << refusal;
  repo.Git({"stash"});
  ScriptOutcome followed = repo.Run("sh", {"-c", advice});
  EXPECT_EQ(followed.exit_code, 0) << followed.output;
  repo.MovesTo("origin/main");
}

// rule-main-checkout-never-dirty: nothing else is written in the main checkout
// when main moves.
void RefusesOverDirt(std::string_view name,
                     absl::FunctionRef<void(GuardedRepo &)> make_dirty) {
  GuardedRepo repo(name);
  repo.Record();
  make_dirty(repo);
  EXPECT_THAT(
      repo.Refused(repo.Merge("feature")),
      AllOf(HasSubstr("not clean"), HasSubstr("git stash"),
            HasSubstr("see docs/rules/process/main-checkout-never-dirty.md"),
            Not(HasSubstr("reset"))));
}

struct Dirt {
  std::string_view name;
  std::string_view kind;
  std::string path;
  std::string_view contents;
};

class MainGuardDirtTest : public testing::TestWithParam<Dirt> {};

// NOLINTNEXTLINE(misc-override-with-different-visibility): gtest macro code
TEST_P(MainGuardDirtTest, MainDoesNotMoveOverIt) {
  RefusesOverDirt(GetParam().kind, [](GuardedRepo &repo) {
    repo.Write(GetParam().path, GetParam().contents);
  });
}

// NOLINTNEXTLINE(modernize-type-traits): gtest macro expansion.
INSTANTIATE_TEST_SUITE_P(
    Cases, MainGuardDirtTest,
    testing::Values(Dirt{"MainDoesNotMoveOverAnEditedFile", "edited",
                         "base.txt", "edited\n"},
                    Dirt{"MainDoesNotMoveOverAnUntrackedFile", "untracked",
                         "stray.txt", "stray\n"}),
    bedrock::CaseName());

// Only the index differs from the new commit: the work tree has base.txt's
// content again.
TEST(MainGuardTest, MainDoesNotMoveOverAStagedChange) {
  RefusesOverDirt("staged", [](GuardedRepo &repo) {
    repo.Write("base.txt", "staged\n");
    repo.Git({"add", "base.txt"});
    repo.Write("base.txt", "base\n");
  });
}

// The missing record is what refuses; the advice must not throw the dirt away
// either (docs/rules/process/landing.md: `git stash`, check, drop).
TEST(MainGuardTest, ADirtyCheckoutWithoutARecordIsToldToStash) {
  GuardedRepo repo("dirty unjudged");
  repo.Write("stray.txt", "stray\n");
  EXPECT_THAT(repo.Refused(repo.Merge("feature")),
              AllOf(HasSubstr("stash"), Not(HasSubstr("reset"))));
}

TEST(MainGuardTest, MainIsNeverDeleted) {
  GuardedRepo repo("deleted");
  EXPECT_THAT(
      repo.Refused(repo.TryGit({"update-ref", "-d", "refs/heads/main"})),
      HasSubstr("main is never deleted; fix: do not delete main"));
}

TEST(MainGuardTest, MainOnlyFastForwards) {
  GuardedRepo repo("unrelated");
  std::string unrelated =
      repo.Git({"commit-tree", repo.Git({"mktree"}), "-m", "unrelated"});
  EXPECT_THAT(
      repo.Refused(repo.TryGit({"update-ref", "refs/heads/main", unrelated})),
      HasSubstr("(main only fast-forwards); fix: rebase the lane on main, "
                "then gate again"));
}

// pack-refs, which `git gc` runs, prunes main's loose ref in a transaction the
// hook cannot tell from `git branch -D main`, so the guarded checkout packs no
// refs (gc.packRefs false).
TEST(MainGuardTest, GitGcDoesNotTripTheGuard) {
  GuardedRepo repo("gc");
  repo.Record();
  repo.MovesTo("feature");
  EXPECT_THAT(repo.Git({"gc", "--quiet"}), Not(HasSubstr("refused")));
  EXPECT_EQ(repo.Rev("main"), repo.Rev("feature"));
}

// A guard that is not there lets main move nowhere, and is in the way of no
// other ref, nor of a reset or a stash on main.
TEST(MainGuardTest, WithNoProgramOnlyMainDoesNotMove) {
  GuardedRepo repo("no guard");
  repo.LandOnOrigin();
  repo.Run("rm", {".git/hooks/main_guard"});
  repo.Git({"fetch", "-q", "origin"});
  EXPECT_THAT(repo.Refused(repo.Merge("origin/main")),
              HasSubstr("main_guard is missing; fix: run `tools/bazel run "
                        "//tools:install_hooks -- --guard-main` here"));
  repo.Git({"stash"});
  repo.Git({"stash", "drop"});
  repo.Git({"reset", "-q", "--hard"});
  // What a release does.
  repo.Git({"tag", "-a", "-m", "a release", "v1", "feature"});
  repo.Git({"push", "-q", "origin", "v1", "feature:release"});
  repo.Git({"fetch", "-q", "--tags", "origin", "release:release"});
  repo.Git({"update-ref", "-d", "refs/heads/release"});
  EXPECT_THAT(
      repo.Refused(repo.TryGit({"update-ref", "-d", "refs/heads/main"})),
      HasSubstr("main_guard is missing"));
  repo.InstallHooks({"--guard-main"});
  repo.MovesTo("origin/main");
}

// A checkout that asked for the guard before it was a program, and whose git
// runs the hooks of the work tree: the merge that brings the scripts writes
// them before main moves, so they refuse it, and leave what installs the guard.
TEST(MainGuardTest, AMoveThatBringsTheGuardWaitsForItsInstall) {
  for (bool absolute : {false, true}) {
    HookedRepo repo(absolute ? "brings absolute" : "brings relative");
    std::string scripts = repo.Path("tools/githooks");
    repo.Run("mv", {"tools/githooks", ".git/new"});
    // An old hook that lets main move. With none, git looks once, before the
    // merge writes the scripts, and runs nothing.
    repo.Run("mkdir", {"tools/githooks"});
    repo.Run("cp", {"/bin/true", "tools/githooks/reference-transaction"});
    repo.Git({"add", "tools"});
    repo.Git({"commit", "-q", "-m", "old hooks"});
    repo.Git({"switch", "-q", "-c", "feature"});
    repo.Run("rm", {"-r", "tools/githooks"});
    repo.Run("mv", {".git/new", "tools/githooks"});
    repo.Git({"add", "tools"});
    EXPECT_EQ(repo.CommitMessage(GoodMessage("new hooks")).exit_code, 0);
    repo.Git({"switch", "-q", "main"});
    repo.Git({"config", "dcfs.guardMain", "true"});
    repo.Git(
        {"config", "core.hooksPath", absolute ? scripts : "tools/githooks"});
    std::string old_main = repo.Rev("main");
    std::string new_main = repo.Rev("feature");
    repo.Write(absl::StrCat(".git/dcfs-history-gate/passed/", old_main, "..",
                            new_main),
               "");
    ScriptOutcome refused = repo.TryGit({"merge", "--ff-only", "feature"});
    EXPECT_NE(refused.exit_code, 0);
    // Said once, though git also tells the hook that the move is off.
    std::vector<std::string_view> said =
        absl::StrSplit(refused.output, "main_guard is missing");
    EXPECT_THAT(said, SizeIs(2)) << refused.output;
    EXPECT_EQ(repo.Rev("main"), old_main);
    // As the refusal says.
    repo.InstallHooks({"--guard-main"});
    repo.Git({"stash"});
    repo.Git({"stash", "drop"});
    repo.Git({"merge", "--ff-only", "feature"});
    EXPECT_EQ(repo.Rev("main"), new_main);
    EXPECT_NE(
        repo.TryGit({"update-ref", "refs/heads/main", old_main}).exit_code, 0);
  }
}

// The guard as git starts it for `state`, with `updates`: a file, since git's
// own pipe can be opened again and a test's socket cannot.
std::vector<std::string> GuardCommand(const HookedRepo &repo,
                                      std::string_view state,
                                      std::string_view updates) {
  repo.Write(".git/updates", updates);
  return {"-c",
          absl::StrCat("exec .git/hooks/main_guard ", state, " <.git/updates")};
}

std::string UpdateOfMain(std::string_view from, std::string_view to) {
  return absl::StrCat(from, " ", to, " refs/heads/main\n");
}

const std::string &NoCommit() {
  constexpr size_t kIdDigits = 40;
  static const absl::NoDestructor<std::string> kId(kIdDigits, '0');
  return *kId;
}

// What the guard cannot read or ask git is a refusal.
TEST(MainGuardTest, WhatItCannotTellIsAnError) {
  GuardedRepo repo("cannot tell");
  std::string guard = repo.Path(".git/hooks/main_guard");
  auto judge = [&](std::string_view updates, const HookVariables &variables) {
    ScriptOutcome run = repo.Run("sh", GuardCommand(repo, "prepared", updates),
                                 {.environment = variables});
    EXPECT_EQ(run.exit_code, 2);
    return run.output;
  };
  EXPECT_THAT(judge("junk\n", {}), HasSubstr("not an update of a ref: junk"));
  EXPECT_THAT(judge("", {{"GIT_DIR", "/nowhere"}}),
              HasSubstr("git rev-parse --path-format=absolute "
                        "--git-common-dir failed"));
  EXPECT_THAT(judge(UpdateOfMain(repo.Rev("main"),
                                 absl::StrReplaceAll(NoCommit(), {{"0", "1"}})),
                    {}),
              HasSubstr("git merge-base --is-ancestor "));
  // The gate's records are no directory.
  repo.Run("rm", {"-rf", ".git/dcfs-history-gate"});
  repo.Run("mkdir", {".git/dcfs-history-gate"});
  repo.Write(".git/dcfs-history-gate/passed", "");
  EXPECT_THAT(judge(UpdateOfMain(repo.Rev("main"), repo.Rev("feature")), {}),
              HasSubstr("/passed/"));
  ScriptOutcome unread =
      repo.Run("sh", {"-c", "exec .git/hooks/main_guard prepared <.git"});
  EXPECT_EQ(unread.exit_code, 2);
  EXPECT_THAT(unread.output, HasSubstr("Is a directory"));
  ScriptOutcome usage = repo.Run(guard, {});
  EXPECT_EQ(usage.exit_code, 2);
  EXPECT_THAT(usage.output, HasSubstr("usage: main_guard STATE"));
}

// Whichever of its questions git fails to answer, main does not move.
TEST(MainGuardTest, AGitThatFailsIsARefusal) {
  GuardedRepo repo("git fails");
  std::string from = repo.Rev("main");
  std::string to = repo.Rev("feature");
  auto run = [&](std::string_view state, std::string_view updates,
                 size_t calls) {
    ScriptOutcome outcome = repo.RunWithEachGitFailing(
        "sh", GuardCommand(repo, state, updates), 2, calls);
    EXPECT_THAT(ScriptReadFile(repo.Path(".git/git-calls")),
                IsOkAndHolds(SizeIs(calls)));
    return outcome;
  };
  // A forced update, over a range that nothing judged.
  constexpr size_t kUnjudged = 6;
  ScriptOutcome unjudged =
      run("prepared", UpdateOfMain(NoCommit(), to), kUnjudged);
  EXPECT_EQ(unjudged.exit_code, 1);
  EXPECT_THAT(unjudged.output, HasSubstr("the history gate has not passed"));
  // The checkout is not at the commit: nothing merged it.
  repo.LandOnOrigin();
  repo.Git({"fetch", "-q", "origin"});
  constexpr size_t kFetched = 8;
  ScriptOutcome dirty = run("prepared", UpdateOfMain(from, to), kFetched);
  EXPECT_EQ(dirty.exit_code, 1);
  EXPECT_THAT(dirty.output, HasSubstr("the main checkout is not clean"));
  repo.Git({"switch", "-q", "feature"});
  repo.Git({"add", "-f", "tools/githooks"});
  EXPECT_EQ(repo.CommitMessage(GoodMessage("scripts")).exit_code, 0);
  constexpr size_t kMoved = 5;
  ScriptOutcome moved =
      run("committed", UpdateOfMain(from, repo.Rev("feature")), kMoved);
  EXPECT_EQ(moved.exit_code, 0) << moved.output;
}

TEST(MainGuardTest, WhatMovesNothingPasses) {
  GuardedRepo repo("no move");
  std::string main = repo.Rev("main");
  std::string feature = repo.Rev("feature");
  for (const auto &[state, updates] :
       {std::pair<std::string, std::string>(
            "prepared", absl::StrCat(main, " ", feature, " refs/heads/x\n")),
        {"prepared", UpdateOfMain(main, main)},
        {"committed", UpdateOfMain(main, NoCommit())}}) {
    ScriptOutcome run = repo.Run("sh", GuardCommand(repo, state, updates));
    EXPECT_EQ(run.exit_code, 0) << run.output;
  }
}

TEST(MainGuardTest, MainCanBeMade) {
  HookedRepo repo("made");
  repo.InstallHooks({"--guard-main"});
  EXPECT_EQ(repo.CommitMessage(GoodMessage("first")).exit_code, 0);
  EXPECT_THAT(repo.Rev("main"), Not(IsEmpty()));
}

// The scripts are refreshed when main moves, the program is not.
TEST(MainGuardTest, AMoveThatChangesTheGuardSaysToInstallIt) {
  GuardedRepo repo("changed guard");
  repo.LandOnOrigin();
  repo.Git({"fetch", "-q"});
  ScriptOutcome same = repo.Merge("origin/main");
  EXPECT_EQ(same.exit_code, 0) << same.output;
  EXPECT_THAT(same.output, Not(HasSubstr("the guard of main has changed")));
  repo.Git({"switch", "-q", "feature"});
  repo.Write("tools/main_guard.cc", "// changed\n");
  repo.Git({"add", "-f", "tools/main_guard.cc"});
  EXPECT_EQ(repo.CommitMessage(GoodMessage("guard")).exit_code, 0);
  repo.Git({"fetch", "-q", repo.root(), "feature:main"},
           {.directory = repo.Path(".git/github")});
  repo.Git({"switch", "-q", "main"});
  repo.Git({"fetch", "-q"});
  ScriptOutcome changed = repo.Merge("origin/main");
  EXPECT_EQ(changed.exit_code, 0) << changed.output;
  EXPECT_THAT(changed.output,
              HasSubstr("the guard of main has changed; run `tools/bazel run "
                        "//tools:install_hooks -- --guard-main`"));
}

// GitSays, with a shell for git.
TEST(GitHookTest, OnlyAnExitStatusOfOneIsNo) {
  ASSERT_OK_AND_ASSIGN(std::string path, ScriptNewDirectory("a shell"));
  ASSERT_OK_AND_ASSIGN(
      ScriptOutcome linked,
      RunScript("/bin/ln", {"-s", "/bin/sh", absl::StrCat(path, "/git")}));
  ASSERT_EQ(linked.exit_code, 0) << linked.output;
  EXPECT_THAT(GitSays(path, {"-c", "exit 0"}), IsOkAndHolds(true));
  EXPECT_THAT(GitSays(path, {"-c", "exit 1"}), IsOkAndHolds(false));
  EXPECT_THAT(GitSays(path, {"-c", "exit 2"}), Not(IsOk()));
  EXPECT_THAT(GitSays(path, {"-c", "kill -9 $$"}), Not(IsOk()));
  EXPECT_THAT(GitSays("/nowhere", {"-c", "exit 0"}), Not(IsOk()));
}

TEST(InstallHooksTest, UsesTheInvokingCheckoutTwiceAlike) {
  HookedRepo repo("invoking");
  repo.Git({"config", "core.hooksPath", "old-hooks"});
  std::string other = repo.Path("other");
  repo.Git({"init", "-q", other});
  repo.InstallHooks({}, {.directory = other});
  repo.InstallHooks({}, {.directory = other});
  EXPECT_EQ(repo.Git({"config", "--local", "--get-all", "core.hooksPath"},
                     {.directory = other}),
            "tools/githooks");
  EXPECT_EQ(repo.Git({"config", "--local", "core.hooksPath"}), "old-hooks");
}

TEST(InstallHooksTest, UsesBazelsWorkspaceNotTheRunfiles) {
  HookedRepo repo("workspace");
  repo.Git({"config", "core.hooksPath", "old-hooks"});
  repo.InstallHooks(
      {}, {.directory = "/",
           .environment = {{"BUILD_WORKSPACE_DIRECTORY", repo.root()}}});
  EXPECT_EQ(repo.Git({"config", "--local", "core.hooksPath"}),
            "tools/githooks");
}

// The shell gate is gone from the tree: a copy left in the hooks would run for
// whoever still types its path.
TEST(InstallHooksTest, AGuardedInstallRemovesTheOldShellGate) {
  HookedRepo repo("old gate");
  repo.Write(".git/hooks/history_gate.sh", "");
  repo.InstallHooks({"--guard-main"});
  EXPECT_NE(repo.Run("ls", {".git/hooks/history_gate.sh"}).exit_code, 0);
  // Again, with nothing to remove.
  repo.InstallHooks({"--guard-main"});
}

// git does not search above GIT_CEILING_DIRECTORIES (git(1)), so a repository
// above the directory, as a lane is above a worker's TMPDIR, is not found.
TEST(InstallHooksTest, FailsWithGitsMessageOutsideACheckout) {
  HookedRepo repo("outside");
  std::string outside = repo.Path("outside");
  repo.Run("mkdir", {outside});
  ScriptOutcome run =
      repo.Run(ScriptPathFromEnv("INSTALL_HOOKS"), {},
               {.directory = outside,
                .environment = {{"BUILD_WORKSPACE_DIRECTORY", outside},
                                {"GIT_CEILING_DIRECTORIES", repo.root()}}});
  EXPECT_NE(run.exit_code, 0);
  EXPECT_THAT(run.output,
              HasSubstr("--local can only be used inside a git repository"));
}

// install_hooks fails when git cannot list a hook's sources for its manifest.
// No proof: none was tried, because install_hooks runs real git and cp
// subprocesses that crux-llvm cannot execute.
TEST(InstallHooksTest, FailsWhenGitCannotListSourcesForTheManifest) {
  HookedRepo repo("manifest fails");
  // Calls 1..2 are `git config` and `git rev-parse --git-common-dir`; call 3
  // is `git ls-files` for commit_msg_hook's manifest.
  constexpr size_t kCalls = 3;
  ScriptOutcome ok = repo.RunWithEachGitFailing(
      ScriptPathFromEnv("INSTALL_HOOKS"), {}, 1, kCalls);
  EXPECT_EQ(ok.exit_code, 0) << ok.output;
}

}  // namespace
}  // namespace dcfs
