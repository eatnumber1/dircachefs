// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Unit tests of what the test-weakening check (weakens/weakens.h of
// groundrules) knows of dcfs: the expectation files, the skip lists and
// tools/weakens.conf. The runner is scripted: no git is run.
#include "weakens/weakens.h"

#include <algorithm>
#include <cstddef>
#include <initializer_list>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/algorithm/container.h"
#include "absl/base/no_destructor.h"
#include "absl/container/flat_hash_map.h"
#include "absl/container/flat_hash_set.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "absl/strings/str_replace.h"
#include "absl/strings/str_split.h"
#include "absl/strings/strip.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "bedrock/testonly/files.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/test_environment.h"
#include "tools/test_needs_vocabulary.h"
#include "tools/weakens_lists.h"
#include "tools/weakens_skips.h"
#include "weakens/command_runner.h"
#include "weakens/weakens_config.h"

namespace dcfs {
namespace {

using ::testing::AllOf;
using ::testing::Contains;
using ::testing::ElementsAre;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::Not;
using ::testing::Pair;
using ::testing::SizeIs;
using ::testing::UnorderedElementsAre;

// The two commits of the scripted slice: the first (kFirst) is the slice's
// base commit, the last (kLast) the one under test.
constexpr char kFirst[] = "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa";
constexpr char kLast[] = "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb";

CommandResult Exit(int exit_code, std::string output = "") {
  return {.exit_code = exit_code, .output = std::move(output)};
}

// A runner that answers the scripted command lines (the argv joined with
// spaces) and makes every other command an internal error, so a command the
// check did not expect is a test failure and not a silent pass.
class ScriptedRunner : public CommandRunner {
 public:
  absl::StatusOr<CommandResult> Run(
      std::span<const std::string> argv) override {
    std::string line = absl::StrJoin(argv, " ");
    // A command asked again may answer otherwise (`again`).
    bool repeated = !asked_before.insert(line).second;
    if (auto second = again.find(line); repeated && second != again.end()) {
      return second->second;
    }
    if (std::optional<CommandResult> base = AtBase(line)) {
      return *base;
    }
    if (auto at = answers.find(line); at != answers.end()) return at->second;
    return absl::InternalError("unscripted command: " + line);
  }

  absl::flat_hash_map<std::string, CommandResult> answers;
  // What a command answers the second time it is asked, and the commands
  // asked so far.
  absl::flat_hash_map<std::string, CommandResult> again;
  absl::flat_hash_set<std::string> asked_before;
  // The lines each file's diff removes, by path: what the slice's base has of
  // a file when no test scripts it.
  absl::flat_hash_map<std::string, std::string> removed;

 private:
  // The answer to `git show kFirst^:PATH`, the file at the slice's base, when
  // `line` is that command and no test scripts it: the file at kLast's
  // parent when a test scripts that (the slice's first commit then changes
  // nothing), else the lines the last commit's diff removes.
  std::optional<CommandResult> AtBase(std::string_view line) const {
    std::string prefix = absl::StrCat("git show ", kFirst, "^:");
    if (!absl::ConsumePrefix(&line, prefix) ||
        answers.contains(absl::StrCat(prefix, line))) {
      return std::nullopt;
    }
    if (auto at = answers.find(absl::StrCat("git show ", kLast, "^:", line));
        at != answers.end() && at->second.exit_code == 0) {
      return at->second;
    }
    if (auto at = removed.find(line); at != removed.end()) {
      return Exit(0, at->second);
    }
    return std::nullopt;
  }
};

constexpr char kConf[] = "tools/weakens.conf";

// The text of tools/weakens.conf.
std::string Config() {
  absl::StatusOr<std::string> text =
      ReadFileToString(RequiredVariable("WEAKENS_CONF"));
  if (!text.ok()) {
    ADD_FAILURE() << text.status();
    return "";
  }
  return *std::move(text);
}

// The options of a check of kFirst..kLast.
WeakensOptions MakeOptions() {
  static const absl::NoDestructor<ListJudge> kLists;
  static const absl::NoDestructor<SkipJudge> kSkips;
  return {.first = kFirst,
          .last = kLast,
          .config_path = kConf,
          .judges = {kLists.get(), kSkips.get()}};
}

// git's exit code for a fatal error, a path not in the revision it shows
// among them.
constexpr int kFatal = 128;

// The `git show` of a file the slice reads: its text at kLast's parent (`old`)
// or at kLast.
std::string ShowFile(bool old, std::string_view path) {
  return absl::StrCat("git show ", kLast, old ? "^:" : ":", path);
}

// git's answer to ShowFile for a path not in the revision (git 2.43).
CommandResult NoSuchPath(bool old, std::string_view path) {
  return Exit(kFatal,
              absl::StrCat("fatal: path '", path, "' does not exist in '",
                           kLast, old ? "^" : "", "'\n"));
}

// The scripted answers for a slice whose first commit changes nothing and
// whose last commit is `diff` with the message `message`.
ScriptedRunner TwoCommits(std::string diff, std::string message) {
  ScriptedRunner r;
  r.answers[absl::StrCat("git show ", kFirst, "^:", kConf)] = Exit(0, Config());
  // Each file the diff changes, read whole to see what its hunks start
  // inside: absent at both commits unless a test says.
  if (absl::StatusOr<std::vector<FileDiff>> files = ParseWeakensDiff(diff);
      files.ok()) {
    for (const FileDiff &file : *files) {
      r.answers[ShowFile(true, file.path)] = NoSuchPath(true, file.path);
      r.answers[ShowFile(false, file.path)] = NoSuchPath(false, file.path);
      // The base has what the diff removes, as the slice's first commit
      // changes nothing.
      std::string &removed = r.removed[file.path];
      for (const DiffHunk &hunk : file.hunks) {
        for (const DiffHunkLine &line : hunk.lines) {
          if (line.marker == '-') absl::StrAppend(&removed, line.text, "\n");
        }
      }
    }
  }
  r.answers[absl::StrCat("git ls-tree -r --name-only ", kLast)] = Exit(0, "");
  r.answers["git rev-parse --verify " + std::string(kFirst) + "^{commit}"] =
      Exit(0, kFirst);
  r.answers["git rev-parse --verify " + std::string(kLast) + "^{commit}"] =
      Exit(0, kLast);
  r.answers["git rev-list --reverse " + std::string(kFirst) + ".." + kLast] =
      Exit(0, std::string(kLast) + "\n");
  r.answers[std::string("git diff-tree -p -U0 --no-commit-id --no-renames "
                        "--root ") +
            kFirst] = Exit(0, "");
  r.answers[std::string("git diff-tree -p -U0 --no-commit-id --no-renames "
                        "--root ") +
            kLast] = Exit(0, std::move(diff));
  r.answers[std::string("git log -1 --format=%B ") + kLast] =
      Exit(0, std::move(message));
  r.answers[std::string("git log -1 --format=%B ") + kFirst] =
      Exit(0, "1.0: the base\n");
  r.answers[absl::StrCat("git log -1 --format=%as ", kLast)] =
      Exit(0, "2026-12-24\n");
  r.answers[absl::StrCat("git log -1 --format=%as ", kFirst)] =
      Exit(0, "2026-12-24\n");
  return r;
}

// The findings of a commit whose diff is `diff`: none when it is accepted.
// The file it changes reads `old_file` before the commit and `new_file`
// after it, when they are given.
std::vector<WeakensFinding> FindingsOf(
    const std::string &diff, const std::optional<std::string> &old_file = {},
    const std::optional<std::string> &new_file = {}) {
  ScriptedRunner runner = TwoCommits(diff, "1.1: reformat\n");
  absl::StatusOr<std::vector<FileDiff>> files = ParseWeakensDiff(diff);
  EXPECT_TRUE(files.ok() && files->size() == 1);
  if (files.ok() && files->size() == 1) {
    std::string_view path = (*files)[0].path;
    if (old_file) runner.answers[ShowFile(true, path)] = Exit(0, *old_file);
    if (new_file) runner.answers[ShowFile(false, path)] = Exit(0, *new_file);
  }
  absl::StatusOr<WeakensReport> report = CheckWeakens(runner, MakeOptions());
  EXPECT_TRUE(report.ok()) << report.status();
  if (!report.ok() || report->commits.empty()) return {};
  return report->commits[0].findings;
}

// One file of a scripted commit: its text before and after.
struct FileEdit {
  std::string path;
  std::string before;
  std::string after;
};

FileEdit Edit(std::string path, std::string before, std::string after) {
  return {.path = std::move(path),
          .before = std::move(before),
          .after = std::move(after)};
}

// The slice's last commit changes each of `edits` (the diff of each is one
// line: the check reads the two whole files) and has the message `message`.
ScriptedRunner EditCommit(const std::vector<FileEdit> &edits,
                          std::string message = "1.1: change\n") {
  std::string diff;
  for (const FileEdit &edit : edits) {
    absl::StrAppend(&diff, "diff --git a/", edit.path, " b/", edit.path,
                    "\n--- a/", edit.path, "\n+++ b/", edit.path,
                    "\n@@ -1 +1 @@\n-x\n+y\n");
  }
  ScriptedRunner runner = TwoCommits(diff, std::move(message));
  for (const FileEdit &edit : edits) {
    runner.answers[ShowFile(true, edit.path)] = Exit(0, edit.before);
    runner.answers[ShowFile(false, edit.path)] = Exit(0, edit.after);
  }
  return runner;
}

// The findings of the commit that changes the file `path` from `before` to
// `after`.
std::vector<WeakensFinding> FindingsOfEdits(
    const std::vector<FileEdit> &edits) {
  ScriptedRunner runner = EditCommit(edits);
  absl::StatusOr<WeakensReport> report = CheckWeakens(runner, MakeOptions());
  EXPECT_TRUE(report.ok()) << report.status();
  if (!report.ok() || report->commits.empty()) return {};
  return report->commits[0].findings;
}

// The entries the commit loosens, in the order reported.
std::vector<std::string> Loosened(const std::string &path,
                                  const std::string &before,
                                  const std::string &after) {
  std::vector<std::string> names;
  for (const WeakensFinding &finding :
       FindingsOfEdits({Edit(path, before, after)})) {
    EXPECT_EQ(finding.kind, WeakensFindingKind::kLoosened);
    EXPECT_EQ(finding.file, path);
    EXPECT_THAT(finding.rule, Not(IsEmpty()));
    names.push_back(finding.name);
  }
  return names;
}

// ---- The expectation files (weakens_lists.h) ------------------------------

constexpr char kNeeds[] = "test/qemu/test_needs.txt";
constexpr char kIoBudgets[] = "test/qemu/guest/io_budgets.txt";
constexpr char kSyscallBudgets[] = "test/qemu/guest/syscall_budgets.txt";
constexpr char kExt4Failures[] =
    "test/qemu/guest/xfstests.ext4.expected_failures";
constexpr char kExt4Notrun[] = "test/qemu/guest/xfstests.ext4.notrun";

TEST(WeakensLists, ARaisedBudgetIsAFinding) {
  std::vector<WeakensFinding> findings = FindingsOfEdits(
      {Edit(kIoBudgets,
            "# header\n//t:a reads 43   # observed 42..43\n//t:a writes 7\n",
            "# header\n//t:a reads 44   # observed 42..44\n//t:a writes 7\n")});

  ASSERT_EQ(findings.size(), 1);
  EXPECT_EQ(findings[0].kind, WeakensFindingKind::kLoosened);
  EXPECT_EQ(findings[0].name, "//t:a reads");
  EXPECT_EQ(findings[0].file, kIoBudgets);
  EXPECT_EQ(findings[0].line, 2);
  EXPECT_EQ(findings[0].old_text, "//t:a reads 43   # observed 42..43");
  EXPECT_EQ(findings[0].new_text, "//t:a reads 44   # observed 42..44");
  EXPECT_THAT(findings[0].rule, HasSubstr("budget"));
}

TEST(WeakensLists, ALoweredOrAddedBudgetIsNoFinding) {
  EXPECT_THAT(Loosened(kIoBudgets, "//t:a reads 43\n", "//t:a reads 40\n"),
              IsEmpty());
  EXPECT_THAT(Loosened(kIoBudgets, "//t:a reads 43\n",
                       "//t:a reads 43\n//t:a writes 3\n"),
              IsEmpty());
}

TEST(WeakensLists, ARemovedBudgetLineIsAFinding) {
  EXPECT_THAT(
      Loosened(kSyscallBudgets, "a backing 3\na sync 0\n", "a backing 3\n"),
      ElementsAre("a sync"));
}

TEST(WeakensLists, ACommitThatTightensAndLoosensReportsTheLoosening) {
  EXPECT_THAT(Loosened(kSyscallBudgets, "a backing 3\nb backing 9\n",
                       "a backing 2\nb backing 10\n"),
              ElementsAre("b backing"));
}

TEST(WeakensLists, AReorderedOrCommentedBudgetFileIsNoFinding) {
  EXPECT_THAT(Loosened(kSyscallBudgets, "a backing 3\nb backing 9\n",
                       "# why\nb backing 9\n\na backing 3   # seen 2..3\n"),
              IsEmpty());
}

TEST(WeakensLists, AnAddedExpectedFailureIsAFinding) {
  std::vector<WeakensFinding> findings = FindingsOfEdits(
      {Edit(kExt4Failures, "# header\ngeneric/001 a\n",
            "# header\ngeneric/001 a\ngeneric/002 now it fails\n")});

  ASSERT_EQ(findings.size(), 1);
  EXPECT_EQ(findings[0].name, "generic/002");
  EXPECT_EQ(findings[0].line, 3);
  EXPECT_EQ(findings[0].old_text, "");
  EXPECT_EQ(findings[0].new_text, "generic/002 now it fails");
  EXPECT_THAT(findings[0].rule, HasSubstr("list"));
}

TEST(WeakensLists, ARemovedExpectedFailureIsNoFinding) {
  EXPECT_THAT(Loosened(kExt4Failures, "generic/001 a\ngeneric/002 b\n",
                       "generic/001 a\n"),
              IsEmpty());
}

TEST(WeakensLists, EveryListKindReadsAnAddedEntry) {
  for (std::string_view file :
       {"pjdfstest.ext4.backing_failures", "pjdfstest.xfs.expected_failures",
        "sibylfs.btrfs.backing_divergences",
        "sibylfs.ext4.expected_divergences", "xfstests.excluded",
        "xfstests.xfs.excluded", "xfstests.slow", "xfstests.btrfs.slow",
        "xfstests.xfs.notrun", "xfstests.slow.ext4.notrun",
        "xfstests.skipped_reasons"}) {
    std::string path = absl::StrCat("test/qemu/guest/", file);
    EXPECT_THAT(Loosened(path, "# c\nold\n", "# c\nold\nnew\n"),
                ElementsAre("new"))
        << path;
  }
}

TEST(WeakensLists, AnEntryIsTheFirstWordExceptWhereTheLineIsTheEntry) {
  // A skipped-reasons line is one regex.
  EXPECT_THAT(Loosened("test/qemu/guest/xfstests.skipped_reasons",
                       "needs a block device\n",
                       "needs a block device\nno such [a-z]+ here\n"),
              ElementsAre("no such [a-z]+ here"));
}

TEST(WeakensLists, ARewordedReasonIsNoFindingWhereTheRunnerDoesNotCheckIt) {
  EXPECT_THAT(Loosened(kExt4Failures, "generic/001 a\n", "generic/001 b\n"),
              IsEmpty());
  EXPECT_THAT(Loosened("test/qemu/guest/xfstests.excluded", "generic/001 a\n",
                       "generic/001 b\n"),
              IsEmpty());
  EXPECT_THAT(Loosened("test/qemu/guest/xfstests.slow", "generic/001 17.3: a\n",
                       "generic/001 17.3: b\n"),
              IsEmpty());
}

TEST(WeakensLists, AChangedNotRunReasonIsAFinding) {
  std::vector<WeakensFinding> findings = FindingsOfEdits(
      {Edit(kExt4Notrun, "generic/009 fiemap failed\ngeneric/010 not built\n",
            "generic/009 a reason that skips more\ngeneric/010 not built\n")});

  ASSERT_EQ(findings.size(), 1);
  EXPECT_EQ(findings[0].name, "generic/009");
  EXPECT_EQ(findings[0].old_text, "generic/009 fiemap failed");
  EXPECT_EQ(findings[0].new_text, "generic/009 a reason that skips more");
  EXPECT_THAT(findings[0].rule, HasSubstr("reason"));
}

TEST(WeakensLists, AnEntryMovedBetweenListsIsAnAdditionInTheSecond) {
  std::vector<WeakensFinding> findings = FindingsOfEdits(
      {Edit(kExt4Failures, "generic/001 a\ngeneric/002 b\n", "generic/001 a\n"),
       Edit("test/qemu/guest/xfstests.xfs.expected_failures", "generic/001 a\n",
            "generic/001 a\ngeneric/002 b\n")});

  ASSERT_EQ(findings.size(), 1);
  EXPECT_EQ(findings[0].file, "test/qemu/guest/xfstests.xfs.expected_failures");
  EXPECT_EQ(findings[0].name, "generic/002");
}

TEST(WeakensLists, AReorderedOrCommentedListIsNoFinding) {
  EXPECT_THAT(Loosened(kExt4Failures, "generic/001 a\ngeneric/002 b\n",
                       "# new header\ngeneric/002 b\n\ngeneric/001 a\n"),
              IsEmpty());
}

TEST(WeakensLists, ALoweredOrRemovedCountIsAFinding) {
  constexpr char kChecks[] = "test/qemu/guest/pjdfstest.checks";
  EXPECT_THAT(Loosened(kChecks, "# c\nrename 2386\nchown 1497\n",
                       "# c\nrename 2385\nchown 1497\n"),
              ElementsAre("rename"));
  EXPECT_THAT(Loosened(kChecks, "rename 2386\nchown 1497\n", "chown 1497\n"),
              ElementsAre("rename"));
}

TEST(WeakensLists, ARaisedOrAddedCountIsNoFinding) {
  constexpr char kChecks[] = "test/qemu/guest/pjdfstest.checks";
  EXPECT_THAT(Loosened(kChecks, "rename 2386\n", "rename 2390\n"), IsEmpty());
  EXPECT_THAT(Loosened(kChecks, "rename 2386\n", "rename 2386\nrest 5\n"),
              IsEmpty());
}

TEST(WeakensLists, AnAddedNeedThatNarrowsWhereATestRunsIsAFinding) {
  EXPECT_THAT(Loosened(kNeeds, "//a:t | smp | two CPUs\n",
                       "//a:t | smp | two CPUs\n//a:t | real_time | races\n"
                       "//b:t | kvm | reads the accelerator\n"),
              ElementsAre("//a:t | real_time", "//b:t | kvm"));
}

constexpr char kQemuBuildFile[] = "test/qemu/BUILD.bazel";
constexpr char kOldBuild[] =
    "xfstests_test(\n    name = \"old_test\",\n    fstype = \"ext4\",\n)\n";
constexpr char kNewBuild[] =
    "xfstests_test(\n    name = \"old_test\",\n    fstype = \"ext4\",\n)\n"
    "xfstests_test(\n    name = \"added_test\",\n    fstype = \"ext4\",\n)\n";

// The names of the needs findings of a commit that changes the BUILD file
// from `old_build` to `new_build` and the needs file from `before` to
// `after`.
std::vector<std::string> LoosenedNeeds(const std::string &old_build,
                                       const std::string &new_build,
                                       const std::string &before,
                                       const std::string &after) {
  std::vector<std::string> names;
  for (const WeakensFinding &finding :
       FindingsOfEdits({Edit(kQemuBuildFile, old_build, new_build),
                        Edit(kNeeds, before, after)})) {
    if (finding.file == kNeeds) names.push_back(finding.name);
  }
  return names;
}

TEST(WeakensLists, ANeedRowOfATestTheCommitAddsIsNoFinding) {
  EXPECT_THAT(LoosenedNeeds(kOldBuild, kNewBuild, "//a:t | smp | x\n",
                            "//a:t | smp | x\n"
                            "//test/qemu:added_test | aio | libaio\n"
                            "//test/qemu:added_test | real_time | races\n"),
              IsEmpty());
}

TEST(WeakensLists, ANeedRowOfATestThatExistedIsAFindingEvenWithAnAddedTest) {
  EXPECT_THAT(LoosenedNeeds(kOldBuild, kNewBuild, "",
                            "//test/qemu:added_test | real_time | races\n"
                            "//test/qemu:old_test | real_time | races\n"),
              ElementsAre("//test/qemu:old_test | real_time"));
}

TEST(WeakensLists, ANeedRowOfALabelNoBuildFileHasIsAFinding) {
  // The commit adds `added_test`, not `other_test`; and a name in another
  // package is another label.
  EXPECT_THAT(LoosenedNeeds(kOldBuild, kNewBuild, "",
                            "//test/qemu:other_test | real_time | races\n"
                            "//tools:added_test | real_time | races\n"),
              ElementsAre("//test/qemu:other_test | real_time",
                          "//tools:added_test | real_time"));
}

TEST(WeakensLists, ANameBuiltWithAPercentIsNoLabelAndExemptsNoRow) {
  // A generated target's name is a pattern: its rows are judged as before.
  EXPECT_THAT(
      LoosenedNeeds(kOldBuild,
                    absl::StrCat(kOldBuild,
                                 "xfstests_test(\n    name = \"gen_%s_test\" % "
                                 "x,\n)\n"),
                    "", "//test/qemu:gen_%s_test | real_time | races\n"),
      ElementsAre("//test/qemu:gen_%s_test | real_time"));
}

TEST(WeakensLists, ANeedRowIsAFindingWhenTheBuildFileAddsNoTarget) {
  EXPECT_THAT(LoosenedNeeds(kNewBuild, kNewBuild, "",
                            "//test/qemu:added_test | real_time | races\n"),
              ElementsAre("//test/qemu:added_test | real_time"));
}

TEST(WeakensLists, ANeedRowOfATargetAddedByAnotherBuildFileIsNoFinding) {
  EXPECT_THAT(
      LoosenedNeeds("", "", "", "//tools:added_test | real_time | races\n"),
      ElementsAre("//tools:added_test | real_time"));
  std::vector<WeakensFinding> findings = FindingsOfEdits(
      {Edit(kNeeds, "", "//tools:added_test | real_time | races\n"),
       Edit("tools/BUILD.bazel", "",
            "cc_test(\n    name = \"added_test\",\n)\n")});
  EXPECT_THAT(findings, IsEmpty());
}

TEST(WeakensLists, ANeedTheCheckDerivesBothWaysIsNoFinding) {
  EXPECT_THAT(Loosened(kNeeds, "//a:t | smp | two CPUs\n",
                       "//a:t | smp | two CPUs\n//a:t | module_btrfs | b\n"
                       "//a:t | nfs_server | x\n//a:t | io_counters | y\n"
                       "//a:t | cpus_faster | z\n"),
              IsEmpty());
}

TEST(WeakensLists, ARemovedRowOfAnUnderivedNeedIsAFinding) {
  // A person's claim either way: without smp a race test runs without
  // parallelism; without kvm or real_time, emulated or under time travel.
  EXPECT_THAT(Loosened(kNeeds, "//a:t | smp | two CPUs\n//a:t | kvm | x\n",
                       "//a:t | kvm | x\n"),
              ElementsAre("//a:t | smp"));
  EXPECT_THAT(Loosened(kNeeds, "//a:t | kvm | x\n//a:t | real_time | y\n", ""),
              ElementsAre("//a:t | kvm", "//a:t | real_time"));
}

TEST(WeakensLists, AChangedNeedIsARemovalAndAnAddition) {
  EXPECT_THAT(Loosened(kNeeds, "//a:t | smp | two CPUs\n",
                       "//a:t | second_cpu | one CPU that exists\n"),
              ElementsAre("//a:t | smp"));
  EXPECT_THAT(Loosened(kNeeds, "//a:t | kvm | x\n", "//a:t | real_time | y\n"),
              ElementsAre("//a:t | kvm", "//a:t | real_time"));
}

TEST(WeakensLists, ARemovedOrRewordedRowOfADerivedNeedIsNoFinding) {
  EXPECT_THAT(
      Loosened(kNeeds, "//a:t | smp | two CPUs\n//a:t | module_xfs | x\n",
               "//a:t | smp | two CPUs, measured\n"),
      IsEmpty());
}

TEST(WeakensLists, ANeedOutsideTheVocabularyIsFlaggedBothWays) {
  EXPECT_THAT(Loosened(kNeeds, "", "//a:t | made_up | x\n"),
              ElementsAre("//a:t | made_up"));
  EXPECT_THAT(Loosened(kNeeds, "//a:t | made_up | x\n", ""),
              ElementsAre("//a:t | made_up"));
}

TEST(WeakensLists, EveryNeedOfTheVocabularyIsDerivedOrFlaggedBothWays) {
  for (const std::string &need : NeedVocabulary()) {
    std::string row = absl::StrCat("//a:t | ", need, " | x\n");
    bool held = IsDerivedBothWays(need) || need == "cpus_faster";
    SCOPED_TRACE(need);
    EXPECT_EQ(Loosened(kNeeds, "", row).empty(), held);
    EXPECT_EQ(Loosened(kNeeds, row, "").empty(), held);
  }
}

TEST(WeakensLists, AWhitespaceChangeOfASkippedReasonRegexIsAFinding) {
  // The runner takes the raw line as an awk regex: a trailing space matters.
  constexpr char kSkipped[] = "test/qemu/guest/xfstests.skipped_reasons";
  EXPECT_THAT(
      Loosened(kSkipped, "^fuse does not \n^b$\n", "^fuse does not\n^b$\n"),
      ElementsAre("^fuse does not"));
  EXPECT_THAT(Loosened(kSkipped, "^fuse does not\n", ""), IsEmpty());
}

TEST(WeakensLists, AnAddedUmlProvidedNeedIsAFinding) {
  constexpr char kUml[] = "test/qemu/uml_provides.txt";
  EXPECT_THAT(Loosened(kUml, "# c\nio_counters | why\n",
                       "# c\nio_counters | why\nreal_time | clock\n"),
              ElementsAre("real_time"));
  EXPECT_THAT(Loosened(kUml, "io_counters | why\nreal_time | clock\n",
                       "io_counters | other why\n"),
              IsEmpty());
}

TEST(WeakensLists, AnAddedUmlExtProvidedNeedIsAFinding) {
  constexpr char kExt[] = "test/qemu/uml_ext_provides.txt";
  EXPECT_THAT(Loosened(kExt, "# c\nvirtio_disk_names | why\n",
                       "# c\nvirtio_disk_names | why\nreal_time | clock\n"),
              ElementsAre("real_time"));
  EXPECT_THAT(Loosened(kExt, "virtio_disk_names | why\nreal_time | clock\n",
                       "virtio_disk_names | other why\n"),
              IsEmpty());
}

TEST(WeakensLists, ALooserKernelConfigRowIsAFinding) {
  constexpr char kConfig[] = "test/qemu/need_kernel_config.txt";
  std::string row = "aio | CONFIG_AIO=y CONFIG_X=y | src\n";
  EXPECT_THAT(Loosened(kConfig, row, "aio | CONFIG_AIO=y | src\n"),
              ElementsAre("aio"));
  EXPECT_THAT(Loosened(kConfig, row, "# aio is gone\n"), ElementsAre("aio"));
  EXPECT_THAT(Loosened(kConfig, row, "aio | not a kernel option: no | src\n"),
              ElementsAre("aio"));
  EXPECT_THAT(Loosened(kConfig, "aio | CONFIG_AIO=y | src\n",
                       "aio | CONFIG_AIO=y CONFIG_X=y | a new source\n"),
              IsEmpty());
  EXPECT_THAT(
      Loosened(kConfig, "aio | CONFIG_AIO=y | src\n",
               "aio | CONFIG_AIO=y | src\nquota | CONFIG_QUOTA=y | s\n"),
      IsEmpty());
}

TEST(WeakensLists, AnyChangeOfAGoldenLineIsAFinding) {
  constexpr char kGolden[] = "test/qemu/guest/sync_point.golden";
  std::string golden = "# c\nsyncfs\nunless P: fsync\nfstatfs\n";
  EXPECT_THAT(Loosened(kGolden, golden, "# c\nsyncfs\nunless P: fsync\n"),
              ElementsAre("fstatfs"));
  EXPECT_THAT(Loosened(kGolden, golden, golden + "extra\n"),
              ElementsAre("extra"));
  EXPECT_THAT(
      Loosened(kGolden, golden, "# c\nsyncfs\nunless P: fsync\nfsync\n"),
      ElementsAre("fstatfs", "fsync"));
  EXPECT_THAT(
      Loosened(kGolden, golden, "# other\nfstatfs\nunless P: fsync\nsyncfs\n"),
      IsEmpty());
}

TEST(WeakensLists, ABaselineEntryAddedOrWithItsMessageChangedIsAFinding) {
  constexpr char kBaseline[] = "third_party/pynfs/baseline.txt";
  std::string line = "LOCK1 40 FAILURE FAILURE msg one";
  EXPECT_THAT(Loosened(kBaseline, absl::StrCat("# c\n", line, " | why\n"),
                       absl::StrCat("# c\n", line,
                                    " | why\nLOCK2 41 PASS "
                                    "FAILURE other | why two\n")),
              ElementsAre("LOCK2 41 PASS FAILURE other"));
  EXPECT_THAT(Loosened(kBaseline, absl::StrCat(line, " | why\n"),
                       "LOCK1 40 FAILURE FAILURE a broader message | why\n"),
              ElementsAre("LOCK1 40 FAILURE FAILURE a broader message"));
}

TEST(WeakensLists, ABaselineWhyIsFreeText) {
  constexpr char kBaseline[] = "third_party/pynfs/baseline.txt";
  EXPECT_THAT(Loosened(kBaseline, "LOCK1 40 FAILURE FAILURE m | one\n",
                       "LOCK1 40 FAILURE FAILURE m | another\n"),
              IsEmpty());
}

TEST(WeakensLists, AFileOfTheSameNameElsewhereIsNotRead) {
  EXPECT_THAT(
      Loosened("tools/testdata/xfstests.excluded", "a 1\n", "a 1\nb 2\n"),
      IsEmpty());
  EXPECT_THAT(Loosened("docs/io_budgets.txt", "a b 1\n", "a b 9\n"), IsEmpty());
}

TEST(WeakensLists, ATrailerWaivesTheLoosening) {
  ScriptedRunner runner =
      EditCommit({Edit(kIoBudgets, "//t:a reads 43\n", "//t:a reads 44\n")},
                 "1.1: a new test\n\nWeakens: the test now also writes\n");

  ASSERT_OK_AND_ASSIGN(WeakensReport report,
                       CheckWeakens(runner, MakeOptions()));

  EXPECT_TRUE(report.Accepted());
  ASSERT_EQ(report.commits.size(), 1);
  EXPECT_EQ(report.commits[0].waiver, "the test now also writes");
}

TEST(WeakensLists, AReasonOfAnotherCommitWaivesAListOnlyByNamingItsFile) {
  ScriptedRunner unrelated =
      EditCommit({Edit(kIoBudgets, "//t:a reads 43\n", "//t:a reads 44\n")});
  unrelated.answers[std::string("git log -1 --format=%B ") + kFirst] =
      Exit(0, "1.0: base\n\nWeakens: an unrelated thing\n");
  ASSERT_OK_AND_ASSIGN(WeakensReport refused,
                       CheckWeakens(unrelated, MakeOptions()));
  EXPECT_FALSE(refused.Accepted());
  ScriptedRunner named =
      EditCommit({Edit(kIoBudgets, "//t:a reads 43\n", "//t:a reads 44\n")});
  named.answers[std::string("git log -1 --format=%B ") + kFirst] =
      Exit(0, absl::StrCat("1.0: base\n\nWeakens: ", kIoBudgets, " moves\n"));
  ASSERT_OK_AND_ASSIGN(WeakensReport accepted,
                       CheckWeakens(named, MakeOptions()));
  EXPECT_TRUE(accepted.Accepted());
}

TEST(WeakensLists, AFileOfManyLoosenedEntriesIsReportedInPart) {
  constexpr int kMany = 25;  // five more than the report shows of a file
  std::string after;
  for (int i = 0; i < kMany; ++i) absl::StrAppend(&after, "generic/", i, "\n");
  ScriptedRunner runner = EditCommit({Edit(kExt4Failures, "", after)});
  ASSERT_OK_AND_ASSIGN(WeakensReport report,
                       CheckWeakens(runner, MakeOptions()));

  std::string text = FormatWeakensReport(report);

  EXPECT_FALSE(report.Accepted());
  EXPECT_EQ(report.commits[0].findings.size(), kMany);
  EXPECT_THAT(text, HasSubstr("generic/19\n"));
  EXPECT_THAT(text, Not(HasSubstr("generic/20\n")));
  EXPECT_THAT(text,
              HasSubstr("... and 5 more in " + std::string(kExt4Failures)));
}

constexpr char kCounts[] = "dcfs/transaction_counts.txt";

TEST(WeakensLists, ARaisedTransactionOrCommitCountIsAFinding) {
  std::vector<WeakensFinding> findings = FindingsOfEdits(
      {Edit(kCounts, "# header\nunlink 4 4\ncreate 5 5   # why\n",
            "# header\nunlink 5 4\ncreate 5 6   # why\n")});

  ASSERT_EQ(findings.size(), 2);
  EXPECT_EQ(findings[0].kind, WeakensFindingKind::kLoosened);
  EXPECT_EQ(findings[0].name, "unlink");
  EXPECT_EQ(findings[0].line, 2);
  EXPECT_EQ(findings[0].old_text, "unlink 4 4");
  EXPECT_EQ(findings[0].new_text, "unlink 5 4");
  EXPECT_THAT(findings[0].rule, HasSubstr("raised"));
  EXPECT_EQ(findings[1].name, "create");
  EXPECT_EQ(findings[1].new_text, "create 5 6   # why");
}

TEST(WeakensLists, ALoweredOrAddedTransactionCountIsNoFinding) {
  EXPECT_THAT(Loosened(kCounts, "unlink 4 4\n", "unlink 3 4\n"), IsEmpty());
  EXPECT_THAT(Loosened(kCounts, "unlink 4 4\n", "unlink 4 2\n"), IsEmpty());
  EXPECT_THAT(Loosened(kCounts, "unlink 4 4\n", "unlink 4 4\ncreate 9 9\n"),
              IsEmpty());
  EXPECT_THAT(Loosened(kCounts, "unlink 4 4\ncreate 5 5\n",
                       "# why\ncreate 5 5\n\nunlink 4 4  # seen\n"),
              IsEmpty());
}

TEST(WeakensLists, ADroppedTransactionCaseIsAFinding) {
  EXPECT_THAT(Loosened(kCounts, "unlink 4 4\ncreate 5 5\n", "create 5 5\n"),
              ElementsAre("unlink"));
}

TEST(WeakensLists, ARemovalWithAnAdditionIsOneFindingAndARenameIsBoth) {
  EXPECT_THAT(
      Loosened(kCounts, "unlink 4 4\ncreate 5 5\n", "create 5 5\nmkdir 3 3\n"),
      ElementsAre("unlink"));
  EXPECT_THAT(Loosened(kCounts, "unlink 4 4\n", "remove 4 4\n"),
              ElementsAre("unlink"));
}

TEST(WeakensLists, ADeletedTransactionCountsFileReportsEveryCase) {
  constexpr int kCases = 25;  // five more than the report shows of a file
  std::string before = "# header\n";
  for (int i = 0; i < kCases; ++i) {
    absl::StrAppend(&before, "case", i, " 1 1\n");
  }
  ScriptedRunner runner = EditCommit({Edit(kCounts, before, "")});
  runner.answers[ShowFile(false, kCounts)] = NoSuchPath(false, kCounts);
  ASSERT_OK_AND_ASSIGN(WeakensReport report,
                       CheckWeakens(runner, MakeOptions()));

  std::string text = FormatWeakensReport(report);

  EXPECT_FALSE(report.Accepted());
  EXPECT_EQ(report.commits[0].findings.size(), kCases);
  EXPECT_THAT(text, HasSubstr("... and 5 more in " + std::string(kCounts)));
}

TEST(WeakensLists, AMalformedTransactionLineIsAFindingNamingTheRule) {
  for (std::string bad : {"unlink 4", "unlink four 4", "unlink 4 4 4", "4 4 4",
                          "unlink 4 -", "unlink"}) {
    std::vector<WeakensFinding> findings =
        FindingsOfEdits({Edit(kCounts, "unlink 4 4\n", "create 1 1\n" + bad)});
    ASSERT_THAT(findings, Not(IsEmpty())) << bad;
    EXPECT_THAT(findings.back().rule, HasSubstr("cannot be read as a count"))
        << bad;
    EXPECT_EQ(findings.back().new_text, bad);
    EXPECT_EQ(findings.back().line, 2);
  }
}

TEST(WeakensLists, ADuplicateTransactionCaseIsAFinding) {
  std::vector<WeakensFinding> findings = FindingsOfEdits(
      {Edit(kCounts, "unlink 4 4\n", "unlink 4 4\nunlink 1 1\n")});

  ASSERT_EQ(findings.size(), 1);
  EXPECT_EQ(findings[0].new_text, "unlink 1 1");
  EXPECT_THAT(findings[0].rule, HasSubstr("cannot be read as a count"));
}

TEST(WeakensLists, ACaseTurnedMalformedIsOneFindingNotTwo) {
  EXPECT_THAT(Loosened(kCounts, "unlink 4 4\n", "unlink 4\n"),
              ElementsAre("unlink"));
}

TEST(WeakensLists, AMalformedTransactionLineThatBecomesWellFormedIsFree) {
  EXPECT_THAT(Loosened(kCounts, "unlink 4\nbad bad bad\n", "unlink 4 4\n"),
              IsEmpty());
}

TEST(WeakensLists, ATransactionCountsFileAddedWholeIsNoFinding) {
  EXPECT_THAT(Loosened(kCounts, "", "unlink 4 4\ncreate 5 5\n"), IsEmpty());
}

TEST(WeakensLists, ATransactionCountsFileOfTheSameNameElsewhereIsNotRead) {
  EXPECT_THAT(Loosened("docs/transaction_counts.txt", "a 1 1\n", "a 9 9\n"),
              IsEmpty());
}

constexpr char kExpectedNumbers[] = "test/qemu/guest/cancel.expected";

TEST(WeakensLists, AGrownExpectedNumberIsAFindingNamingTheRow) {
  std::vector<WeakensFinding> findings =
      FindingsOfEdits({Edit(kExpectedNumbers,
                            "# header\nplain | ls-sigint-reads | count | 136\n"
                            "asan | ls-sigint-reads | count | 139\n",
                            "# header\nplain | ls-sigint-reads | count | 137\n"
                            "asan | ls-sigint-reads | count | 139\n")});

  ASSERT_EQ(findings.size(), 1);
  EXPECT_EQ(findings[0].kind, WeakensFindingKind::kLoosened);
  EXPECT_EQ(findings[0].name, "plain | ls-sigint-reads | count");
  EXPECT_EQ(findings[0].line, 2);
  EXPECT_EQ(findings[0].old_text, "plain | ls-sigint-reads | count | 136");
  EXPECT_EQ(findings[0].new_text, "plain | ls-sigint-reads | count | 137");
  EXPECT_THAT(findings[0].rule, HasSubstr("grown"));
}

TEST(WeakensLists, AShrunkOrUnchangedExpectedNumberIsNoFinding) {
  EXPECT_THAT(Loosened(kExpectedNumbers, "plain | a | ms | 100\n",
                       "plain | a | ms | 90\n"),
              IsEmpty());
  EXPECT_THAT(Loosened(kExpectedNumbers, "plain | a | ms | 100\n",
                       "# why\n\nplain | a | ms | 100\n"),
              IsEmpty());
}

TEST(WeakensLists, AnAddedExpectedRowForAStepOrABuildIsNoFinding) {
  EXPECT_THAT(Loosened(kExpectedNumbers, "plain | a | ms | 1\n",
                       "plain | a | ms | 1\nplain | b | ms | 9\n"
                       "asan | a | ms | 9\n"),
              IsEmpty());
  EXPECT_THAT(Loosened(kExpectedNumbers, "", "plain | a | ms | 1\n"),
              IsEmpty());
}

TEST(WeakensLists, ARemovedExpectedRowIsAFinding) {
  EXPECT_THAT(
      Loosened(kExpectedNumbers, "plain | a | ms | 1\nplain | b | ms | 2\n",
               "plain | a | ms | 1\n"),
      ElementsAre("plain | b | ms"));
}

TEST(WeakensLists, AChangedExpectedValueThatIsNoNumberIsAFinding) {
  EXPECT_THAT(Loosened(kExpectedNumbers, "plain | f | count | none\n",
                       "plain | f | count | 5\n"),
              ElementsAre("plain | f | count"));
  EXPECT_THAT(Loosened(kExpectedNumbers, "plain | f | count | 5\n",
                       "plain | f | count | none\n"),
              ElementsAre("plain | f | count"));
  EXPECT_THAT(Loosened(kExpectedNumbers, "plain | f | count | none\n",
                       "plain | f | count | gone\n"),
              ElementsAre("plain | f | count"));
  EXPECT_THAT(Loosened(kExpectedNumbers, "plain | f | count | none\n",
                       "plain | f | count | none\n"),
              IsEmpty());
}

TEST(WeakensLists, ALineOfAnExpectedNumbersFileThatIsNoRowIsNotRead) {
  EXPECT_THAT(Loosened(kExpectedNumbers, "plain | a | ms\nplain | b | ms | 1\n",
                       "plain | a | ms\nplain | b | ms | 1\n"),
              IsEmpty());
  EXPECT_THAT(Loosened(kExpectedNumbers, "plain | a | ms | 1 | 2\n", ""),
              IsEmpty());
}

TEST(WeakensLists, AnExpectedNumbersFileOfTheSameNameElsewhereIsNotRead) {
  EXPECT_THAT(Loosened("docs/cancel.expected", "plain | a | ms | 1\n",
                       "plain | a | ms | 9\n"),
              IsEmpty());
}

TEST(WeakensLists, TheReportNamesTheEntryAndTheRule) {
  ScriptedRunner runner =
      EditCommit({Edit(kIoBudgets, "//t:a reads 43\n", "//t:a reads 44\n")});
  ASSERT_OK_AND_ASSIGN(WeakensReport report,
                       CheckWeakens(runner, MakeOptions()));

  std::string text = FormatWeakensReport(report);

  EXPECT_THAT(text, HasSubstr("loosened expectation at " +
                              std::string(kIoBudgets) + ":1: //t:a reads"));
  EXPECT_THAT(text, HasSubstr("a raised budget"));
  EXPECT_THAT(text, HasSubstr("\n    - //t:a reads 43\n"));
  EXPECT_THAT(text, HasSubstr("\n    + //t:a reads 44\n"));
}

// ---- The skip lists of the guest tests (weakens_skips.h) -------------------

constexpr char kQemuBuild[] = "test/qemu/BUILD.bazel";

// A BUILD file with the target `name` whose `attribute` is the text `value`.
std::string Target(std::string_view name, std::string_view attribute,
                   std::string_view value) {
  return absl::StrCat("qemu_test(\n    name = '", name,
                      "',\n    guest_script = 'guest/", name, ".sh',\n    ",
                      attribute, " = ", value, ",\n    size = 'small',\n)\n");
}

// The names of the findings the change of one BUILD file makes.
std::vector<std::string> SkipLoosened(const std::string &before,
                                      const std::string &after,
                                      const std::string &path = kQemuBuild) {
  std::vector<std::string> names;
  for (const WeakensFinding &finding :
       FindingsOfEdits({Edit(path, before, after)})) {
    EXPECT_EQ(finding.kind, WeakensFindingKind::kLoosened);
    EXPECT_EQ(finding.file, path);
    EXPECT_THAT(finding.rule, Not(IsEmpty()));
    names.push_back(finding.name);
  }
  return names;
}

TEST(WeakensSkips, AnAddedKeyIsAFinding) {
  std::vector<WeakensFinding> findings = FindingsOfEdits(
      {Edit(kQemuBuild, Target("t", "expected_skips", "{'a': 'no disk'}"),
            Target("t", "expected_skips",
                   "{\n        'a': 'no disk',\n        'b': 'no "
                   "btrfs',\n    }"))});

  ASSERT_EQ(findings.size(), 1);
  EXPECT_EQ(findings[0].kind, WeakensFindingKind::kLoosened);
  EXPECT_EQ(findings[0].file, kQemuBuild);
  EXPECT_THAT(findings[0].name, HasSubstr("t"));
  EXPECT_THAT(findings[0].name, HasSubstr("expected_skips"));
  EXPECT_THAT(findings[0].name, HasSubstr("b"));
  EXPECT_THAT(findings[0].new_text, HasSubstr("no btrfs"));
  EXPECT_THAT(findings[0].rule, HasSubstr("skip"));
}

TEST(WeakensSkips, AKeyAddedToAnEmptyDictIsAFinding) {
  EXPECT_THAT(SkipLoosened(Target("t", "expected_skips", "{}"),
                           Target("t", "expected_skips", "{'a': 'why'}")),
              ElementsAre(HasSubstr("a")));
}

TEST(WeakensSkips, AKeyAddedToAnAttributeThatWasAbsentIsAFinding) {
  EXPECT_THAT(SkipLoosened(Target("t", "size", "'small'"),
                           Target("t", "expected_skips", "{'a': 'why'}")),
              ElementsAre(HasSubstr("a")));
}

TEST(WeakensSkips, AnAddedByFstypeKeyIsAFinding) {
  std::string before =
      Target("m", "expected_skips_by_fstype", "{'btrfs': {'a': 'why'}}");
  std::string after =
      Target("m", "expected_skips_by_fstype",
             "{'btrfs': {'a': 'why', 'b': 'more'}, 'xfs': {'c': "
             "'x'}}");
  std::vector<std::string> names = SkipLoosened(before, after);
  ASSERT_EQ(names.size(), 2);
  EXPECT_THAT(names, Contains(AllOf(HasSubstr("btrfs"), HasSubstr("b"))));
  EXPECT_THAT(names, Contains(AllOf(HasSubstr("xfs"), HasSubstr("c"))));
  for (const std::string &name : names) {
    EXPECT_THAT(name, HasSubstr("expected_skips_by_fstype"));
  }
}

TEST(WeakensSkips, AnAddedByKernelKeyIsAFinding) {
  std::string before =
      Target("k", "expected_skips_by_kernel", "{'6_12': {'a': 'why'}}");
  std::string after =
      Target("k", "expected_skips_by_kernel",
             "{'6_12': {'a': 'why', 'b': 'more'}, 'latest': {'c': 'x'}}");
  std::vector<std::string> names = SkipLoosened(before, after);
  ASSERT_EQ(names.size(), 2);
  EXPECT_THAT(names, Contains(AllOf(HasSubstr("6_12"), HasSubstr("b"))));
  EXPECT_THAT(names, Contains(AllOf(HasSubstr("latest"), HasSubstr("c"))));
  for (const std::string &name : names) {
    EXPECT_THAT(name, HasSubstr("expected_skips_by_kernel"));
  }
}

TEST(WeakensSkips, AnAddedAsanKeyIsAFinding) {
  std::vector<std::string> names =
      SkipLoosened(Target("m", "expected_skips_asan", "{'a': 'why'}"),
                   Target("m", "expected_skips_asan",
                          "{'a': 'why', 'b': 'ASan: allocator'}"));
  ASSERT_EQ(names.size(), 1);
  EXPECT_THAT(names[0], HasSubstr("expected_skips_asan"));
  EXPECT_THAT(names[0], HasSubstr("b"));
}

TEST(WeakensSkips, AStrictEntryMadeMayPassIsAFinding) {
  std::vector<WeakensFinding> findings = FindingsOfEdits({Edit(
      kQemuBuild, Target("t", "expected_skips", "{'a': 'no device I/O'}"),
      Target("t", "expected_skips", "{'a': 'may pass: no device I/O'}"))});

  ASSERT_EQ(findings.size(), 1);
  EXPECT_THAT(findings[0].name, HasSubstr("a"));
  EXPECT_THAT(findings[0].rule, HasSubstr("may pass"));
  EXPECT_EQ(findings[0].old_text, "no device I/O");
  EXPECT_EQ(findings[0].new_text, "may pass: no device I/O");
}

TEST(WeakensSkips, TheMayPassMarkIsReadThroughConcatenation) {
  EXPECT_THAT(
      SkipLoosened(Target("t", "expected_skips",
                          "{'a': ('no ' +\n            'device')}"),
                   Target("t", "expected_skips",
                          "{'a': ('may pass: ' +\n            'no device')}")),
      ElementsAre(HasSubstr("a")));
}

TEST(WeakensSkips, AnAddedMayPassKeyIsAFinding) {
  EXPECT_THAT(
      SkipLoosened(Target("t", "expected_skips", "{}"),
                   Target("t", "expected_skips", "{'a': 'may pass: x'}")),
      ElementsAre(HasSubstr("a")));
}

TEST(WeakensSkips, ARemovedKeyIsFree) {
  EXPECT_THAT(
      SkipLoosened(Target("t", "expected_skips", "{'a': 'x', 'b': 'y'}"),
                   Target("t", "expected_skips", "{'a': 'x'}")),
      IsEmpty());
  EXPECT_THAT(SkipLoosened(Target("t", "expected_skips", "{'a': 'x'}"),
                           Target("t", "size", "'small'")),
              IsEmpty());
}

TEST(WeakensSkips, ARemovedTargetIsFree) {
  EXPECT_THAT(SkipLoosened(Target("t", "expected_skips", "{'a': 'x'}"), ""),
              IsEmpty());
}

TEST(WeakensSkips, AChangedReasonAloneIsFree) {
  EXPECT_THAT(SkipLoosened(Target("t", "expected_skips", "{'a': 'old'}"),
                           Target("t", "expected_skips", "{'a': 'new words'}")),
              IsEmpty());
  EXPECT_THAT(
      SkipLoosened(Target("t", "expected_skips", "{'a': 'may pass: old'}"),
                   Target("t", "expected_skips", "{'a': 'may pass: new'}")),
      IsEmpty());
}

TEST(WeakensSkips, AMayPassEntryMadeStrictIsFree) {
  EXPECT_THAT(
      SkipLoosened(Target("t", "expected_skips", "{'a': 'may pass: x'}"),
                   Target("t", "expected_skips", "{'a': 'x'}")),
      IsEmpty());
}

TEST(WeakensSkips, AReorderedOrReformattedDictIsFree) {
  EXPECT_THAT(
      SkipLoosened(Target("t", "expected_skips", "{'a': 'x', 'b': 'y'}"),
                   Target("t", "expected_skips",
                          "{\n        # a note, with 'expected_skips' in it\n"
                          "        'b': 'y',\n        'a': 'x',\n    }")),
      IsEmpty());
}

// A new guest test that ships with skips is a finding for each of its
// checks: nothing showed those checks running, and the skip is what the
// commit chose to allow.
TEST(WeakensSkips, ANewTargetWithASkipListIsAFinding) {
  std::string before = Target("t", "expected_skips", "{'a': 'x'}");
  std::string after =
      before + Target("u", "expected_skips", "{'c': 'x', 'd': 'y'}");
  std::vector<std::string> names = SkipLoosened(before, after);
  ASSERT_EQ(names.size(), 2);
  EXPECT_THAT(names, Contains(AllOf(HasSubstr("u"), HasSubstr("c"))));
  EXPECT_THAT(names, Contains(AllOf(HasSubstr("u"), HasSubstr("d"))));
}

TEST(WeakensSkips, ANewTargetWithoutSkipsIsFree) {
  std::string before = Target("t", "expected_skips", "{'a': 'x'}");
  EXPECT_THAT(SkipLoosened(before, before + Target("u", "size", "'small'")),
              IsEmpty());
  EXPECT_THAT(
      SkipLoosened(before, before + Target("u", "expected_skips", "{}")),
      IsEmpty());
}

TEST(WeakensSkips, AKeyIsJudgedPerTarget) {
  std::string t = Target("t", "expected_skips", "{'a': 'x'}");
  std::string u = Target("u", "expected_skips", "{'b': 'x'}");
  std::string u_with_a = Target("u", "expected_skips", "{'b': 'x', 'a': 'x'}");
  std::vector<std::string> names = SkipLoosened(t + u, t + u_with_a);
  ASSERT_EQ(names.size(), 1);
  EXPECT_THAT(names[0], HasSubstr("u"));
}

TEST(WeakensSkips, AComprehensionOfTargetsIsReadThroughItsConditional) {
  std::string before =
      "[qemu_test(\n    name = 'd_' + fstype,\n    expected_skips = {\n"
      "        'a': 'cow',\n    } if fstype == 'btrfs' else {},\n"
      ") for fstype in ['ext4', 'btrfs']]\n";
  std::string after =
      "[qemu_test(\n    name = 'd_' + fstype,\n    expected_skips = {\n"
      "        'a': 'cow',\n        'b': 'more',\n"
      "    } if fstype == 'btrfs' else {},\n"
      ") for fstype in ['ext4', 'btrfs']]\n";
  std::vector<std::string> names = SkipLoosened(before, after);
  ASSERT_EQ(names.size(), 1);
  EXPECT_THAT(names[0], HasSubstr("b"));
  EXPECT_THAT(SkipLoosened(before, before), IsEmpty());
}

TEST(WeakensSkips, ADictBuiltByAComprehensionCannotBeRead) {
  std::vector<WeakensFinding> findings = FindingsOfEdits(
      {Edit(kQemuBuild, Target("t", "expected_skips", "{'a': 'x'}"),
            Target("t", "expected_skips", "{c: 'why' for c in CHECKS}"))});
  ASSERT_EQ(findings.size(), 1);
  EXPECT_EQ(findings[0].kind, WeakensFindingKind::kLoosened);
  EXPECT_THAT(findings[0].name, HasSubstr("cannot read the skip list of t"));
}

TEST(WeakensSkips, ANewTargetWithAListThatCannotBeReadHasNothingBefore) {
  std::vector<WeakensFinding> findings = FindingsOfEdits(
      {Edit(kQemuBuild, "", Target("t", "expected_skips", "SKIPS"))});
  ASSERT_EQ(findings.size(), 1);
  EXPECT_EQ(findings[0].kind, WeakensFindingKind::kLoosened);
  EXPECT_THAT(findings[0].name, HasSubstr("cannot read the skip list of t"));
  EXPECT_EQ(findings[0].old_text, "");
  EXPECT_THAT(findings[0].new_text, HasSubstr("SKIPS"));
}

TEST(WeakensSkips, AVariableOrACallCannotBeRead) {
  EXPECT_THAT(SkipLoosened(Target("t", "expected_skips", "{}"),
                           Target("t", "expected_skips", "SKIPS")),
              ElementsAre(HasSubstr("cannot read the skip list of t")));
  EXPECT_THAT(SkipLoosened(Target("t", "expected_skips", "{}"),
                           Target("t", "expected_skips", "{'a': 'x'} | EXTRA")),
              ElementsAre(HasSubstr("cannot read the skip list of t")));
  EXPECT_THAT(SkipLoosened(Target("t", "expected_skips", "{}"),
                           Target("t", "expected_skips", "spec.get('s', {})")),
              ElementsAre(HasSubstr("cannot read the skip list of t")));
}

TEST(WeakensSkips, AReasonThatIsNotALiteralCannotBeRead) {
  EXPECT_THAT(
      SkipLoosened(Target("t", "expected_skips", "{}"),
                   Target("t", "expected_skips", "{'a': MAY_PASS + 'x'}")),
      ElementsAre(HasSubstr("cannot read the skip list of t")));
}

TEST(WeakensSkips, AnUnreadableListThatDidNotChangeIsFree) {
  std::string unread = Target("t", "expected_skips", "SKIPS") +
                       Target("u", "expected_skips", "{'a': 'x'}");
  EXPECT_THAT(SkipLoosened(unread, unread + Target("v", "size", "'small'")),
              IsEmpty());
}

TEST(WeakensSkips, ANamelessDictIsKeyedByTheKeyItIsStoredUnder) {
  std::string before =
      "SPECS = {\n    'create': dict(\n        size = 'small',\n"
      "        expected_skips = {'a': 'x'},\n    ),\n}\n";
  std::string after =
      "SPECS = {\n    'create': dict(\n        size = 'small',\n"
      "        expected_skips = {'a': 'x', 'b': 'y'},\n    ),\n}\n";
  std::vector<std::string> names = SkipLoosened(before, after);
  ASSERT_EQ(names.size(), 1);
  EXPECT_THAT(names[0], HasSubstr("create"));
  EXPECT_THAT(names[0], HasSubstr("b"));
}

TEST(WeakensSkips, ABzlFileIsRead) {
  EXPECT_THAT(SkipLoosened(Target("t", "expected_skips", "{}"),
                           Target("t", "expected_skips", "{'a': 'x'}"),
                           "test/qemu/suites.bzl"),
              ElementsAre(HasSubstr("a")));
}

TEST(WeakensSkips, ADefaultInADefSignatureIsNotATarget) {
  std::string def =
      "def qemu_test(name, expected_skips = {}, **kwargs):\n    pass\n";
  EXPECT_THAT(
      SkipLoosened(def, "# a comment\n" + def, "test/qemu/qemu_test.bzl"),
      IsEmpty());
}

TEST(WeakensSkips, ABracketInAStringDoesNotEndTheDict) {
  EXPECT_THAT(
      SkipLoosened(
          Target("t", "expected_skips", "{'a': 'closes } early )'}"),
          Target("t", "expected_skips", "{'a': 'closes } early )', 'b': 'x'}")),
      ElementsAre(HasSubstr("b")));
}

TEST(WeakensSkips, TheUnreadableListsAreCounted) {
  EXPECT_EQ(UnreadableSkipLists(Target("t", "expected_skips", "{'a': 'x'}") +
                                Target("u", "expected_skips", "SKIPS") +
                                Target("v", "expected_skips_asan", "f()")),
            2);
}

// Where the findings of a printed report end: at what is not waived, or the
// fix.
size_t FindingsEnd(const std::string &text) {
  return std::min(text.find("not waived, commit "), text.find("fix: "));
}

using Lines = std::vector<std::string>;

// The lines of `text`.
Lines SplitLines(const std::string &text) {
  Lines lines = absl::StrSplit(text, '\n');
  if (!lines.empty() && lines.back().empty()) lines.pop_back();
  return lines;
}

// The lengths of the longest common subsequences of the tails of `a` and `b`.
using CommonTable = std::vector<std::vector<size_t>>;

CommonTable CommonLines(const Lines &a, const Lines &b) {
  CommonTable common(a.size() + 1, std::vector<size_t>(b.size() + 1));
  for (size_t i = a.size(); i-- > 0;) {
    for (size_t j = b.size(); j-- > 0;) {
      common[i][j] = a[i] == b[j]
                         ? common[i + 1][j + 1] + 1
                         : std::max(common[i + 1][j], common[i][j + 1]);
    }
  }
  return common;
}

// The hunk that starts at the lines `a[i]` and `b[j]`, which differ: it ends
// at the next line the two share; `i` and `j` are moved to it.
std::string NextHunk(const Lines &a, const Lines &b, const CommonTable &common,
                     size_t &i, size_t &j) {
  auto shared = [&] { return i < a.size() && j < b.size() && a[i] == b[j]; };
  size_t old_at = i;
  size_t new_at = j;
  std::string removed;
  std::string added;
  while ((i < a.size() || j < b.size()) && !shared()) {
    if (j == b.size() ||
        (i < a.size() && common[i + 1][j] >= common[i][j + 1])) {
      absl::StrAppend(&removed, "-", a[i++], "\n");
    } else {
      absl::StrAppend(&added, "+", b[j++], "\n");
    }
  }
  size_t old_count = i - old_at;
  size_t new_count = j - new_at;
  return absl::StrCat("@@ -", old_count == 0 ? old_at : old_at + 1, ",",
                      old_count, " +", new_count == 0 ? new_at : new_at + 1,
                      ",", new_count, " @@\n", removed, added);
}

// A -U0 diff of `path` from `before` to `after`, as git prints it: the lines
// the two share, found by a longest common subsequence, are context; each run
// of the others is a hunk.
std::string UnifiedDiff(std::string_view path, const std::string &before,
                        const std::string &after) {
  Lines a = SplitLines(before);
  Lines b = SplitLines(after);
  CommonTable common = CommonLines(a, b);
  std::string diff = absl::StrCat("diff --git a/", path, " b/", path,
                                  "\n--- a/", path, "\n+++ b/", path, "\n");
  size_t i = 0;
  size_t j = 0;
  while (i < a.size() || j < b.size()) {
    if (i < a.size() && j < b.size() && a[i] == b[j]) {
      ++i;
      ++j;
    } else {
      absl::StrAppend(&diff, NextHunk(a, b, common, i, j));
    }
  }
  return diff;
}

// The findings of a commit that changes `path` from `before` to `after`, as
// the report prints them: empty when there are none.
std::string ReportText(std::vector<WeakensFinding> findings) {
  if (findings.empty()) return "";
  WeakensReport report{.first = kFirst, .last = kLast};
  report.commits.push_back({.id = kLast, .findings = std::move(findings)});
  std::string text = FormatWeakensReport(report);
  text.erase(0, text.find("commit ") + 1);
  text.erase(0, text.find('\n') + 1);
  return text.substr(0, FindingsEnd(text));
}

std::string StatementReport(std::string_view path, const std::string &before,
                            const std::string &after) {
  return ReportText(
      FindingsOf(UnifiedDiff(path, before, after), before, after));
}

// The diff of `edits`: every old line removed and every new one added.
std::string WholeDiff(const std::vector<FileEdit> &edits) {
  std::string diff;
  for (const FileEdit &edit : edits) {
    auto lines = [](std::string_view text) {
      return absl::c_count(text, '\n');
    };
    absl::StrAppend(&diff, "diff --git a/", edit.path, " b/", edit.path,
                    "\n--- a/", edit.path, "\n+++ b/", edit.path, "\n@@ -1,",
                    lines(edit.before), " +1,", lines(edit.after), " @@\n");
    for (auto [text, marker] :
         {std::pair<std::string_view, std::string_view>(edit.before, "-"),
          {edit.after, "+"}}) {
      for (std::string_view line :
           absl::StrSplit(text, '\n', absl::SkipEmpty())) {
        absl::StrAppend(&diff, marker, line, "\n");
      }
    }
  }
  return diff;
}

// The report of a commit that makes `edits`.
absl::StatusOr<WeakensReport> CheckWhole(
    const std::vector<FileEdit> &edits, std::string message = "1.1: change\n") {
  ScriptedRunner runner = EditCommit(edits, std::move(message));
  runner
      .answers[absl::StrCat("git diff-tree -p -U0 --no-commit-id "
                            "--no-renames --root ",
                            kLast)] = Exit(0, WholeDiff(edits));
  return CheckWeakens(runner, MakeOptions());
}

// ---- What tools/weakens.conf says ------------------------------------------

constexpr char kHarness[] =
    "inline void Check(bool condition, const char *what) {\n"
    "  CrucibleAssert(condition, what);\n"
    "}\n"
    "\n"
    "void Prove() {\n"
    "  Check(taken == 1, \"base\");\n"
    "  if (taken) {\n"
    "    CheckRow(piece != 0,\n"
    "             \"empty\");\n"
    "  }\n"
    "  check(taken, \"end\");\n"
    "  Reached();\n"
    "}\n";

// What a commit that puts `to` for `from` in kHarness, the file `path`, is
// told, or the error of the check.
std::vector<std::string> HarnessFindings(
    std::string_view from, std::string_view to,
    std::string_view path = "tools/parser_proof/proof_only/harness_x.cc") {
  absl::StatusOr<WeakensReport> report =
      CheckWhole({Edit(std::string(path), kHarness,
                       absl::StrReplaceAll(kHarness, {{from, to}}))});
  if (!report.ok()) return {report.status().ToString()};
  std::vector<std::string> told;
  for (const WeakensCommit &commit : report->commits) {
    for (const WeakensFinding &finding : commit.findings) {
      told.push_back(finding.kind == WeakensFindingKind::kRemovedAssertion
                         ? absl::StrCat("removed in ", finding.name)
                         : absl::StrCat("changed to ", finding.new_text));
    }
  }
  return told;
}

TEST(WeakensProofs, ACheckThatIsGoneOrChecksLessIsAFinding) {
  for (std::string_view gone :
       {"  Check(taken == 1, \"base\");\n", "  check(taken, \"end\");\n",
        "    CheckRow(piece != 0,\n             \"empty\");\n",
        "  CrucibleAssert(condition, what);\n"}) {
    EXPECT_THAT(HarnessFindings(gone, ""),
                ElementsAre(HasSubstr("removed in ")))
        << gone;
  }
  EXPECT_THAT(HarnessFindings("taken == 1", "x || taken == 1"),
              ElementsAre("changed to   Check(x || taken == 1, \"base\");"));
  EXPECT_THAT(HarnessFindings("CrucibleAssert(", "crucible_assert("),
              ElementsAre("changed to   crucible_assert(condition, what);"));
}

TEST(WeakensProofs, WhatAStandInRequiresOfItsCallerIsACheck) {
  EXPECT_THAT(
      StatementReport("tools/kernel_proof/credential_calls.cc",
                      "void F() {\n  Require(count == 1, \"one\");\n}\n",
                      "void F() {\n}\n"),
      HasSubstr("removed assertion"));
}

TEST(WeakensProofs, WhatChecksAsMuchIsFree) {
  EXPECT_THAT(
      HarnessFindings("  Reached();", "  Check(a, \"b\");\n  Reached();"),
      IsEmpty());
  EXPECT_THAT(HarnessFindings("CheckRow(piece != 0,\n             \"empty\")",
                              "CheckRow(piece != 0, \"empty\")"),
              IsEmpty());
  // The function that checks is no check itself.
  EXPECT_THAT(HarnessFindings("bool condition", "bool holds, bool condition"),
              IsEmpty());
}

TEST(WeakensProofs, OnlyTheFilesOfAProofHaveThem) {
  std::string_view gone = "  Check(taken == 1, \"base\");\n";
  for (std::string_view path :
       {"tools/parser_proof/x_ghost.h", "tools/kernel_proof/harness_x.cc",
        "tools/sqlite_proof/proof_only/heap.cc"}) {
    EXPECT_THAT(HarnessFindings(gone, "", path), SizeIs(1)) << path;
  }
  for (std::string_view path :
       {"tools/parser_proof/x_text.cc", "tools/parser_proof/proofs.bzl",
        "tools/x.h", "dcfs/x_test.cc"}) {
    EXPECT_THAT(HarnessFindings(gone, "", path), IsEmpty()) << path;
  }
}

TEST(WeakensConf, NamesTheTestsOfTheTree) {
  ASSERT_OK_AND_ASSIGN(WeakensConfig config,
                       ParseWeakensConfig(kConf, Config()));
  for (std::string_view path :
       {"test/qemu/guest/x.sh", "tools/style_matchers/x.cc", "formal/MC_x.cfg",
        "formal/known_bugs/x.tla", "formal/limitations/x.cfg"}) {
    EXPECT_TRUE(IsTestFile(path, config)) << path;
  }
  for (std::string_view path : {"dcfs/x.cc", "tools/style_matchers/x.h",
                                "formal/x.cfg", "formal/spec_check/x.cc"}) {
    EXPECT_FALSE(IsTestFile(path, config)) << path;
  }
}

// A line that is taken out of weakens.conf fails one of these tests.
TEST(WeakensConf, NamesWhatEachFileOfAProofChecksWith) {
  ASSERT_OK_AND_ASSIGN(WeakensConfig config,
                       ParseWeakensConfig(kConf, Config()));
  for (std::string_view path :
       {"tools/parser_proof/proof_only/x.cc", "tools/sqlite_proof/x.h",
        "tools/kernel_proof/harness_x.cc",
        "tools/kernel_proof/credential_calls.cc"}) {
    EXPECT_THAT(AssertionNames(path, config),
                UnorderedElementsAre("Check*", "check", "Require",
                                     "CrucibleAssert", "crucible_assert"))
        << path;
  }
}

TEST(WeakensConf, NamesTheInputsThatMayGrow) {
  ASSERT_OK_AND_ASSIGN(WeakensConfig config,
                       ParseWeakensConfig(kConf, Config()));
  EXPECT_THAT(
      config.input_keys,
      UnorderedElementsAre(Pair("stress_ops", InputDirection::kGrows),
                           Pair("stress_fsx_ops", InputDirection::kGrows),
                           Pair("dcfs_pynfs_codes", InputDirection::kGains)));
}

TEST(WeakensConf, SaysWhatIsAskedForAndWhoJudges) {
  ASSERT_OK_AND_ASSIGN(WeakensConfig config,
                       ParseWeakensConfig(kConf, Config()));
  EXPECT_TRUE(config.asks_labels);
  EXPECT_THAT(config.judge, HasSubstr("russ for a test under dcfs/"));
  EXPECT_THAT(config.exclusions,
              UnorderedElementsAre("daily_manual_tests_suite.not_daily"));
}

}  // namespace
}  // namespace dcfs
