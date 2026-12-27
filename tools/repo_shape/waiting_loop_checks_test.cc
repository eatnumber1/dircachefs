// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/repo_shape/waiting_loop_checks.h"

#include <string>
#include <string_view>
#include <vector>

#include "absl/strings/str_cat.h"
#include "gmock/gmock.h"
#include "groundrules/refusal_testonly.h"
#include "gtest/gtest.h"
#include "tools/repo_shape/source_tree.h"

namespace dcfs {
namespace {

using ::testing::AllOf;
using ::testing::ElementsAre;
using ::testing::EndsWith;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::SizeIs;
using ::testing::StartsWith;

constexpr std::string_view kKnown = "tools/repo_shape_waiting_loops.txt";
constexpr std::string_view kSleeps = "tools/repo_shape_sleeps.txt";
constexpr std::string_view kSleep = "while True:\n    time.sleep(1)\n";
constexpr std::string_view kCount = "while attempts < 3:\n    work()\n";
constexpr std::string_view kShell = "while :; do\n  sleep 1\ndone\n";
constexpr std::string_view kCxx = "while (x) {\n  sleep(1);\n}\n";

// What the check says of `files`, with empty lists if no others are given.
std::vector<std::string> Loops(SourceTree::Files files) {
  files.try_emplace(std::string(kKnown), "# known\n");
  files.try_emplace(std::string(kSleeps), "# known\n");
  return TextsOfRealRules(WaitingLoopsExcused(SourceTree(files)));
}

std::vector<std::string> LoopsOf(std::string_view path, std::string_view text) {
  return Loops({{std::string(path), std::string(text)}});
}

TEST(WaitingLoopsExcused, RefusesALoopByItsLine) {
  EXPECT_THAT(LoopsOf("tools/a.py", absl::StrCat("import time\n\n", kSleep)),
              ElementsAre(AllOf(
                  StartsWith("tools/a.py:3: loop sleeps (a timer); fix: "),
                  EndsWith("; see docs/rules/style/no-retry-loops.md"))));
  EXPECT_THAT(LoopsOf("tools/a.py", kCount),
              ElementsAre(HasSubstr("loop counts attempts (a retry budget)")));
  EXPECT_THAT(LoopsOf("tools/a.py", "while tries < 3:\n    sleep(1)\n"),
              ElementsAre(HasSubstr("loop sleeps (a timer) and counts "
                                    "attempts (a retry budget); fix: ")));
}

TEST(WaitingLoopsExcused, ReadsEachLanguage) {
  for (std::string_view path : {"dcfs/a.cc", "tools/a.h", "tools/a.c"}) {
    EXPECT_THAT(LoopsOf(path, kCxx), SizeIs(1)) << path;
  }
  for (std::string_view path :
       {"tools/a.sh", "tools/a.sh.tpl", "test/qemu/guest/init"}) {
    EXPECT_THAT(LoopsOf(path, kShell), SizeIs(1)) << path;
  }
  EXPECT_THAT(LoopsOf("tools/a.py", "x = 1\n"), IsEmpty());
  EXPECT_THAT(LoopsOf("docs/a.md", kSleep), IsEmpty());
  EXPECT_THAT(LoopsOf("tools/a.bzl", kSleep), IsEmpty());
  EXPECT_THAT(LoopsOf("tools/a.txt", kShell), IsEmpty());
}

TEST(WaitingLoopsExcused, TakesAnExcuseInOrDirectlyAboveTheLoop) {
  for (std::string_view excuse :
       {"unknowable: no event reports it",
        "retry loop approved, russ, 2026-10-23: the kernel asks",
        "cannot signal: a stall is no event"}) {
    for (const std::string &text :
         {absl::StrCat("# Polls.\n# ", excuse, "\n# More.\n", kSleep),
          absl::StrCat("while True:  # ", excuse, "\n    sleep(1)\n"),
          absl::StrCat("while True:\n    # More.\n    f()\n    # ", excuse,
                       "\n    # More.\n    sleep(1)\n    f()\n")}) {
      EXPECT_THAT(LoopsOf("tools/a.py", text), IsEmpty()) << text;
    }
    EXPECT_THAT(LoopsOf("tools/a.sh", absl::StrCat("# ", excuse, "\n", kShell)),
                IsEmpty());
    EXPECT_THAT(LoopsOf("dcfs/a.cc", absl::StrCat("// ", excuse, "\n", kCxx)),
                IsEmpty());
    EXPECT_THAT(
        LoopsOf("dcfs/a.cc", absl::StrCat("/* ", excuse, " */\n", kCxx)),
        IsEmpty());
  }
}

TEST(WaitingLoopsExcused, RefusesAttemptsThatNothingCanSignal) {
  for (std::string_view loop :
       {kCount, std::string_view("while tries < 3:\n    sleep(1)\n")}) {
    EXPECT_THAT(LoopsOf("tools/a.py",
                        absl::StrCat("# cannot signal: no event\n", loop)),
                SizeIs(1))
        << loop;
  }
}

TEST(WaitingLoopsExcused, RefusesACommentThatIsNoExcuse) {
  for (const std::string &text :
       {absl::StrCat("# retry loop approved, russ\n", kSleep),
        absl::StrCat("# unknowable:\n", kSleep),
        absl::StrCat("# cannot signal:\n", kSleep),
        absl::StrCat("# unknowable: x\n\n", kSleep),
        absl::StrCat("# unknowable: x\nx = 1\n", kSleep),
        absl::StrCat("x = 1  # unknowable: x\n", kSleep),
        absl::StrCat(kSleep, "# unknowable: x\n"),
        absl::StrCat("\"unknowable: x\"\n", kSleep),
        absl::StrCat("# polls every second\n", kSleep)}) {
    EXPECT_THAT(LoopsOf("tools/a.py", text), SizeIs(1)) << text;
  }
}

TEST(WaitingLoopsExcused, TakesAnExcuseForItsOwnLoopAlone) {
  EXPECT_THAT(
      LoopsOf("tools/a.py", absl::StrCat("# unknowable: x\n", kSleep, kSleep)),
      ElementsAre(StartsWith("tools/a.py:4: ")));
}

TEST(WaitingLoopsExcused, LeavesTheSleepsOfAListedScriptToItsList) {
  std::string row = "test/qemu/guest/poll.sh 1 | polls a pid (no event)\n";
  EXPECT_THAT(Loops({{"test/qemu/guest/poll.sh", std::string(kShell)},
                     {std::string(kSleeps), row}}),
              IsEmpty());
  EXPECT_THAT(Loops({{"test/qemu/guest/other.sh", std::string(kShell)},
                     {std::string(kSleeps), row}}),
              SizeIs(1));
  EXPECT_THAT(
      Loops({{"test/qemu/guest/poll.sh",
              "while [ $tries -lt 3 ]; do\n  sleep 1\ndone\n"},
             {std::string(kSleeps), row}}),
      ElementsAre(HasSubstr("loop counts attempts (a retry budget); fix: ")));
}

TEST(WaitingLoopsExcused, TakesTheLoopsThatTheListCounts) {
  std::string text = absl::StrCat(kSleep, kCount);
  EXPECT_THAT(
      Loops({{"tools/a.py", text}, {std::string(kKnown), "tools/a.py 2\n"}}),
      IsEmpty());
  EXPECT_THAT(
      Loops({{"tools/a.py", text}, {std::string(kKnown), "tools/a.py 1\n"}}),
      ElementsAre(AllOf(StartsWith("tools/a.py:1: loop sleeps (a timer), and"),
                        HasSubstr("more such loops than the 1 that tools/")),
                  StartsWith("tools/a.py:3: ")));
}

TEST(WaitingLoopsExcused, RefusesACountThatIsTooHigh) {
  EXPECT_THAT(
      Loops({{"tools/a.py", std::string(kSleep)},
             {std::string(kKnown), "tools/a.py 2\ntools/gone.py 1\n"}}),
      ElementsAre(HasSubstr("lists 2 for tools/a.py, which has 1 (the list"),
                  HasSubstr("lists 1 for tools/gone.py, which has 0")));
}

TEST(WaitingLoopsExcused, DoesNotReadACarriedCopy) {
  EXPECT_THAT(Loops({{"third_party/p/up.c", std::string(kCxx)},
                     {"tools/carried_copies.txt",
                      "third_party/p/up.c | unmodified | x | y | 0\n"}}),
              IsEmpty());
}

}  // namespace
}  // namespace dcfs
