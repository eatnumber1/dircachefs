// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/repo_shape/shell_checks.h"

#include <string>
#include <string_view>

#include "absl/strings/str_cat.h"
#include "gmock/gmock.h"
#include "groundrules/refusal_testonly.h"
#include "gtest/gtest.h"
#include "tools/repo_shape/source_tree.h"

namespace dcfs {
namespace {

using ::testing::AllOf;
using ::testing::ElementsAre;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::StartsWith;

constexpr std::string_view kSourceHelper =
    ". \"$(dirname \"$0\")/helper.sh\"\n";
constexpr std::string_view kSourceLib = ". \"$(dirname \"$0\")/lib.sh\"\n";

// A shebang in the text of this file would be counted as one of ours.
std::string Shebang(std::string_view program) {
  return absl::StrCat("#", "!", program, "\n");
}

// A tree with a little shell, which every check here passes.
SourceTree::Files GoodFiles() {
  return {
      {"test/qemu/BUILD.bazel",
       "qemu_test(guest_script = \"guest/a.sh\")\n"
       "qemu_test(guest_script = \"guest/shard_%s.sh\" % x)\n"
       "qemu_test(guest_script = \"guest/legacy.sh\")\n"},
      {"test/qemu/guest/a.sh",
       absl::StrCat(kSourceHelper, "disabled kernel-bug \"why\" check\n")},
      {"test/qemu/guest/helper.sh", ""},
      {"test/qemu/guest/init", ""},
      {"test/qemu/guest/legacy.sh", "sleep 1\n\tsleep 0.1\n"},
      {"test/qemu/guest/lib.sh",
       "disabled() { :; }\n# a comment about sleep 5\n"
       "require_commands sleep sort\n"},
      {"test/qemu/guest/shard_one.sh", ""},
      {"test/qemu/wrapper_test.sh", "exec true\n"},
      {"docs/limitations.md", "- the `kernel-bug` check.\n"},
      {"tools/old.sh", absl::StrCat(Shebang("/bin/bash"), "echo hi\n")},
      {"tools/old_test.cc", absl::StrCat("A = ", Shebang("/bin/sh"),
                                         "B = ", Shebang("/usr/bin/env bash"))},
      {"tools/repo_shape_sleeps.txt",
       "# known\ntest/qemu/guest/legacy.sh 2 | polls a pid\n"},
      {"tools/repo_shape_guest_shell.txt",
       "# known\ntest/qemu/guest/a.sh\ntest/qemu/guest/helper.sh\n"
       "test/qemu/guest/legacy.sh\ntest/qemu/guest/lib.sh\n"
       "test/qemu/guest/shard_one.sh\ntest/qemu/wrapper_test.sh\n"},
      {"tools/repo_shape_guest_shell_lines.txt",
       "test/qemu/guest/a.sh 2\ntest/qemu/guest/legacy.sh 2\n"
       "test/qemu/guest/lib.sh 2\ntest/qemu/wrapper_test.sh 1\n"},
      {"tools/repo_shape_shell_absent_defaults.txt", "# known\n"},
      {"tools/repo_shape_shell_files.txt", "# known\ntools/old.sh\n"},
      {"tools/repo_shape_shell_shebangs.txt", "tools/old_test.cc 2\n"},
  };
}

// The good tree with the file at `path` replaced or added.
SourceTree With(std::string_view path, std::string_view text) {
  SourceTree::Files files = GoodFiles();
  files[path] = std::string(text);
  return SourceTree(files);
}

SourceTree Without(std::string_view path) {
  SourceTree::Files files = GoodFiles();
  files.erase(path);
  return SourceTree(files);
}

TEST(ShellChecks, PassTheGoodTree) {
  SourceTree tree(GoodFiles());
  EXPECT_THAT(TextsOfRealRules(GuestScriptsUsed(tree)), IsEmpty());
  EXPECT_THAT(TextsOfRealRules(GuestSleeps(tree)), IsEmpty());
  EXPECT_THAT(TextsOfRealRules(NoNewGuestShell(tree)), IsEmpty());
  EXPECT_THAT(TextsOfRealRules(GuestShellLines(tree)), IsEmpty());
  EXPECT_THAT(TextsOfRealRules(ShellAbsentDefaults(tree)), IsEmpty());
  EXPECT_THAT(TextsOfRealRules(NewGuestScriptThinGlue(tree)), IsEmpty());
  EXPECT_THAT(TextsOfRealRules(DisabledChecksListed(tree)), IsEmpty());
  EXPECT_THAT(TextsOfRealRules(ShellInTheTree(tree)), IsEmpty());
}

TEST(GuestScriptsUsed, RefusesAScriptThatNoTestNames) {
  EXPECT_THAT(
      TextsOfRealRules(GuestScriptsUsed(With("test/qemu/guest/orphan.sh", ""))),
      ElementsAre(StartsWith("test/qemu/guest/orphan.sh: is used by no test")));
}

TEST(GuestScriptsUsed, PassesOverAScriptBelowTheirDirectory) {
  EXPECT_THAT(TextsOfRealRules(
                  GuestScriptsUsed(With("test/qemu/guest/part/orphan.sh", ""))),
              IsEmpty());
}

TEST(GuestSleeps, RefusesASleepThatIsNotListed) {
  EXPECT_THAT(
      TextsOfRealRules(GuestSleeps(With("test/qemu/guest/a.sh", "sleep 1\n"))),
      ElementsAre(AllOf(
          StartsWith("test/qemu/guest/a.sh: has 1 bare sleep(s), 0 known"),
          HasSubstr("docs/rules/style/no-timers.md"))));
}

TEST(GuestSleeps, RefusesMoreThanAreListed) {
  EXPECT_THAT(TextsOfRealRules(GuestSleeps(With(
                  "test/qemu/guest/legacy.sh", "sleep 1\nsleep 2\nsleep 3\n"))),
              ElementsAre(HasSubstr("has 3 bare sleep(s), 2 known")));
}

TEST(GuestSleeps, RefusesAListThatSaysMoreThanThereAre) {
  EXPECT_THAT(TextsOfRealRules(
                  GuestSleeps(With("test/qemu/guest/legacy.sh", "sleep 1\n"))),
              ElementsAre(HasSubstr(
                  "set the count for test/qemu/guest/legacy.sh to 1")));
}

TEST(GuestSleeps, ReadsTheGuestsInit) {
  EXPECT_THAT(
      TextsOfRealRules(GuestSleeps(With("test/qemu/guest/init", "sleep 1\n"))),
      ElementsAre(StartsWith("test/qemu/guest/init: has 1")));
}

TEST(NoNewGuestShell, RefusesAScriptThatIsNotListed) {
  for (std::string_view path :
       {"test/qemu/guest/new.sh", "test/qemu/scripts/new.sh"}) {
    EXPECT_THAT(TextsOfRealRules(NoNewGuestShell(With(path, "echo hi\n"))),
                ElementsAre(StartsWith(
                    absl::StrCat(path, ": is new shell under test/qemu/"))));
  }
}

TEST(NoNewGuestShell, RefusesALineWhoseScriptIsGone) {
  EXPECT_THAT(
      TextsOfRealRules(NoNewGuestShell(Without("test/qemu/wrapper_test.sh"))),
      ElementsAre(HasSubstr("wrapper_test.sh, which is gone")));
}

TEST(GuestShellLines, RefusesAScriptThatGrew) {
  EXPECT_THAT(
      TextsOfRealRules(GuestShellLines(
          With("test/qemu/guest/a.sh",
               absl::StrCat(kSourceHelper, "disabled b c\necho grown\n")))),
      ElementsAre(AllOf(
          StartsWith("test/qemu/guest/a.sh: has 3 shell code line(s), 2 known "
                     "(the list tools/repo_shape_guest_shell_lines.txt does "
                     "not grow)"),
          HasSubstr("docs/rules/style/new-guest-script-thin-glue.md"))));
}

TEST(GuestShellLines, CountsAShellFileByItsShebang) {
  for (std::string_view program : {"/bin/sh", "/bin/busybox sh"}) {
    EXPECT_THAT(TextsOfRealRules(GuestShellLines(
                    With("test/qemu/scripts/newtool",
                         absl::StrCat(Shebang(program), "echo hi\n")))),
                ElementsAre(StartsWith(
                    "test/qemu/scripts/newtool: has 1 shell code line(s)")));
  }
}

TEST(GuestShellLines, PassesOverAFileThatIsNotShell) {
  EXPECT_THAT(TextsOfRealRules(GuestShellLines(
                  With("test/qemu/scripts/tool",
                       absl::StrCat(Shebang("/usr/bin/tclsh"), "puts hi\n")))),
              IsEmpty());
}

TEST(GuestShellLines, RefusesAListThatSaysMoreThanThereAre) {
  EXPECT_THAT(TextsOfRealRules(
                  GuestShellLines(With("test/qemu/guest/a.sh", kSourceHelper))),
              ElementsAre(StartsWith(
                  "tools/repo_shape_guest_shell_lines.txt: lists 2 for "
                  "test/qemu/guest/a.sh, which has 1 (the list only "
                  "shrinks)")));
}

TEST(ShellAbsentDefaults, RefusesAMadeUpValue) {
  EXPECT_THAT(TextsOfRealRules(ShellAbsentDefaults(
                  With("test/qemu/guest/a.sh", "n=$(cat f || echo 0)\n"))),
              ElementsAre(StartsWith("test/qemu/guest/a.sh: has 1 default(s) "
                                     "for an absent value")));
}

TEST(NewGuestScriptThinGlue, PassesAScriptThatRunsOneBinary) {
  EXPECT_THAT(TextsOfRealRules(NewGuestScriptThinGlue(
                  With("test/qemu/guest/new.sh",
                       absl::StrCat(kSourceLib, "exec /bin/x \"$@\"\n")))),
              IsEmpty());
}

TEST(NewGuestScriptThinGlue, SaysEachPartThatIsNotThin) {
  EXPECT_THAT(
      TextsOfRealRules(NewGuestScriptThinGlue(
          With("test/qemu/guest/newtool",
               absl::StrCat(Shebang("/bin/sh"), "f() {\n:\n}\n")))),
      ElementsAre(
          StartsWith("test/qemu/guest/newtool: does not source lib.sh"),
          AllOf(StartsWith("test/qemu/guest/newtool: defines a function"),
                HasSubstr("fix: move the function into lib.sh, or write the "
                          "test in C++")),
          StartsWith(
              "test/qemu/guest/newtool: does not end by running one binary")));
}

TEST(NewGuestScriptThinGlue, PassesOverAScriptThatIsNotNewInTheGuest) {
  constexpr std::string_view kFunction = "f() {\n:\n}\n";
  for (std::string_view path : {"test/qemu/guest/a.sh", "test/qemu/guest/init",
                                "test/qemu/scripts/new.sh"}) {
    EXPECT_THAT(TextsOfRealRules(NewGuestScriptThinGlue(With(path, kFunction))),
                IsEmpty())
        << path;
  }
}

TEST(DisabledChecksListed, RefusesACheckThatThePageDoesNotName) {
  EXPECT_THAT(TextsOfRealRules(DisabledChecksListed(
                  With("test/qemu/guest/a.sh", "disabled other-bug why c\n"))),
              ElementsAre(HasSubstr("DISABLED_other-bug")));
}

TEST(ShellInTheTree, RefusesANewShellFile) {
  for (std::string_view path :
       {"a.sh", "docs/x.sh", "third_party/y/z.sh", ".github/ci/w.sh",
        "tools/t.sh.tpl", "tools/u.bash"}) {
    EXPECT_THAT(TextsOfRealRules(ShellInTheTree(With(path, "echo hi\n"))),
                ElementsAre(AllOf(
                    StartsWith(absl::StrCat(path, ": is a new shell file")),
                    HasSubstr("write it in C++"),
                    HasSubstr("docs/rules/style/cpp-over-shell.md"))));
  }
}

TEST(ShellInTheTree, RefusesANewShellFileByItsShebang) {
  EXPECT_THAT(TextsOfRealRules(ShellInTheTree(
                  With("tools/runme", Shebang("/usr/bin/env bash")))),
              ElementsAre(StartsWith("tools/runme: is a new shell file")));
}

TEST(ShellInTheTree, LeavesTheShellOfTheGuestsToTheirOwnChecks) {
  EXPECT_THAT(TextsOfRealRules(
                  ShellInTheTree(With("test/qemu/guest/new.sh", "echo hi\n"))),
              IsEmpty());
}

TEST(ShellInTheTree, RefusesAShebangInAnotherFile) {
  for (std::string_view path : {"dcfs/x_test.cc", "dcfs/x.h", "tools/x.bzl",
                                "tools/BUILD.bazel", "tools/gen_test.py"}) {
    EXPECT_THAT(TextsOfRealRules(ShellInTheTree(
                    With(path, absl::StrCat("X = ", Shebang("/bin/sh"))))),
                ElementsAre(StartsWith(absl::StrCat(
                    path, ": has 1 shell shebang literal(s), 0 known"))));
  }
}

TEST(ShellInTheTree, CountsTheShebangsAfterTheFilesOwn) {
  EXPECT_THAT(
      TextsOfRealRules(ShellInTheTree(
          With("tools/old.sh", absl::StrCat(Shebang("/bin/bash"), "cat <<E\n",
                                            Shebang("/bin/sh"), "E\n")))),
      ElementsAre(StartsWith("tools/old.sh: has 1 shell shebang literal(s)")));
}

TEST(ShellInTheTree, PassesOverAFileThatQuotesAShebang) {
  for (std::string_view path : {"docs/x.md", "docs/q.jsonl", "docs/q.tsv"}) {
    EXPECT_THAT(
        TextsOfRealRules(ShellInTheTree(With(path, Shebang("/bin/sh")))),
        IsEmpty())
        << path;
  }
}

TEST(ShellInTheTree, PassesOverAFileThatIsNotText) {
  EXPECT_THAT(
      TextsOfRealRules(ShellInTheTree(With(
          "tools/blob.bin", absl::StrCat("\xff\xfe", Shebang("/bin/sh"))))),
      IsEmpty());
}

TEST(ShellInTheTree, RefusesAListThatSaysMoreThanThereAre) {
  EXPECT_THAT(
      TextsOfRealRules(ShellInTheTree(
          With("tools/old_test.cc", absl::StrCat("A = ", Shebang("/bin/sh"))))),
      ElementsAre(HasSubstr("lists 2 for tools/old_test.cc, which has 1")));
  EXPECT_THAT(TextsOfRealRules(ShellInTheTree(Without("tools/old.sh"))),
              ElementsAre(HasSubstr("lists tools/old.sh, which is gone")));
}

TEST(ShellInTheTree, RefusesATreeWithoutItsLists) {
  for (std::string_view list : {"tools/repo_shape_shell_files.txt",
                                "tools/repo_shape_shell_shebangs.txt"}) {
    EXPECT_THAT(TextsOfRealRules(ShellInTheTree(Without(list))),
                ElementsAre(StartsWith(absl::StrCat(list, ": is missing"))));
  }
}

}  // namespace
}  // namespace dcfs
