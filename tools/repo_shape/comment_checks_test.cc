// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/repo_shape/comment_checks.h"

#include <optional>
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
using ::testing::SizeIs;
using ::testing::StartsWith;

constexpr std::string_view kStepList = "tools/repo_shape_step_numbers.txt";
constexpr std::string_view kBlockList = "tools/repo_shape_comment_blocks.txt";
constexpr std::string_view kOutside = "tools/comment_names_outside.txt";

// How many lines a comment above code may have.
constexpr int kLimit = 10;

// The lists of the checks, with no entry, and the files that `files` adds.
SourceTree Tree(SourceTree::Files files) {
  for (std::string_view list : {kStepList, kBlockList, kOutside}) {
    files.try_emplace(std::string(list), "# known\n");
  }
  return SourceTree(files);
}

SourceTree With(std::string_view path, std::string_view text) {
  return Tree({{std::string(path), std::string(text)}});
}

std::string Times(int count, std::string_view text) {
  std::string repeated;
  for (int i = 0; i < count; ++i) absl::StrAppend(&repeated, text);
  return repeated;
}

TEST(StepNumbersInComments, RefusesOneInEachLanguage) {
  SourceTree::Files files = {
      {"dcfs/a.cc", "// Added for step 23.2.\n"},
      {"dcfs/a.h", "/* Step 12.24b: why. */\n"},
      {"tools/a.c", "/* step 3.1 */\n"},
      {"third_party/p/BUILD.bazel", "# step 3.1\n"},
      {"tools/a.py", "x = 1  # steps 7.8 and 7.9\n"},
      {"tools/a.sh", "echo hi  # plan step 25.45\n"},
      {"tools/a.bzl", "# step 3.1\n"},
      {"tools/BUILD.bazel", "# step 3.1\n"},
      {"formal/BUILD", "# step 3.1\n"},
  };
  for (const auto &[path, text] : files) {
    EXPECT_THAT(TextsOfRealRules(StepNumbersInComments(Tree({{path, text}}))),
                ElementsAre(StartsWith(absl::StrCat(
                    path,
                    ": has 1 comment line(s) naming a plan step, 0 "
                    "known"))));
  }
}

TEST(StepNumbersInComments, CountsEachLineOfABlock) {
  EXPECT_THAT(TextsOfRealRules(StepNumbersInComments(With(
                  "dcfs/a.cc", "/* One\n * step 1.2\n * and step 3.4 */\n"))),
              ElementsAre(HasSubstr("has 2 comment line(s)")));
}

TEST(StepNumbersInComments, PassesOverWhatIsNoComment) {
  EXPECT_THAT(TextsOfRealRules(StepNumbersInComments(Tree({
                  {"dcfs/a.cc",
                   R"src(const char *k = "step 23.2 // not a comment";
int step = 1.2;
)src"},
                  {"tools/a.py", R"src("""Module docstring, step 25.45."""
X = "# step 1.2"
)src"},
                  {"tools/a.sh", R"src(echo "# step 1.2" $#
)src"},
                  {"docs/a.md", "Step 4.5 is a prose reference.\n"},
              }))),
              IsEmpty());
}

TEST(StepNumbersInComments, PassesOverOtherNumbers) {
  EXPECT_THAT(TextsOfRealRules(StepNumbersInComments(
                  With("dcfs/a.cc",
                       "// Linux 6.12 step 3 of the protocol, at 1.5x.\n"
                       "// Phase 9 and the 3.2 release.\n"))),
              IsEmpty());
}

TEST(StepNumbersInComments, PassesOverAnUnmodifiedCopy) {
  EXPECT_THAT(
      TextsOfRealRules(StepNumbersInComments(Tree({
          {"tools/carried_copies.txt", "tools/up.c | unmodified | x | y | 0\n"},
          {"tools/up.c", "/* step 1.2 */\n"},
      }))),
      IsEmpty());
}

TEST(StepNumbersInComments, ComparesWithTheList) {
  auto check = [](std::string_view list) {
    return TextsOfRealRules(StepNumbersInComments(
        Tree({{std::string(kStepList), std::string(list)},
              {"dcfs/a.cc", "// step 1.2\n// step 1.3\n"}})));
  };
  EXPECT_THAT(check("dcfs/a.cc 2\n"), IsEmpty());
  EXPECT_THAT(check("dcfs/a.cc 1\n"),
              ElementsAre(HasSubstr("has 2 comment line(s) naming a plan step, "
                                    "1 known")));
  EXPECT_THAT(check("dcfs/a.cc 3\n"),
              ElementsAre(HasSubstr("lists 3 for dcfs/a.cc, which has 2")));
}

TEST(LongCommentBlocks, RefusesMoreThanTenLinesAboveCode) {
  std::string star =
      absl::StrCat("/*\n", Times(kLimit, " * c\n"), " */\nint x;\n");
  std::string hash = Times(kLimit + 1, "# c\n");
  SourceTree::Files files = {
      {"dcfs/a.cc", absl::StrCat(Times(kLimit + 1, "// c\n"), "int x;\n")},
      {"dcfs/a.h", star},
      {"tools/a.c", star},
      {"tools/a.py", absl::StrCat(hash, "def f():\n    pass\n")},
      {"tools/a.sh", absl::StrCat(hash, "set -eu\n")},
      {"tools/BUILD.bazel", absl::StrCat(hash, "py_test(name = 'a')\n")},
  };
  for (const auto &[path, text] : files) {
    EXPECT_THAT(TextsOfRealRules(LongCommentBlocks(Tree({{path, text}}))),
                ElementsAre(StartsWith(absl::StrCat(
                    path,
                    ": has 1 comment block(s) over 10 lines above code, "
                    "0 known"))));
  }
}

TEST(LongCommentBlocks, PassesOverABlockThatIsShortOrStandsAlone) {
  std::string half = Times(kLimit - 1, "// c\n");
  EXPECT_THAT(
      TextsOfRealRules(LongCommentBlocks(Tree({
          {"dcfs/ten.cc", absl::StrCat(Times(kLimit, "// c\n"), "int x;\n")},
          {"dcfs/detached.cc", absl::StrCat(Times(25, "// c\n"), "\nint x;\n")},
          {"dcfs/eof.cc", absl::StrCat("int x;\n", Times(25, "// c\n"))},
          {"dcfs/split.cc", absl::StrCat(half, "int x;\n", half, "int y;\n")},
          {"dcfs/trailing.cc",
           absl::StrCat(Times(12, "int a;  // c\n"), "int x;\n")},
          {"docs/a.md", Times(12, "<!-- c -->\n")},
      }))),
      IsEmpty());
}

TEST(LongCommentBlocks, DoesNotCountAShebangNorALicence) {
  std::string head =
      absl::StrCat("#", "!/bin/sh\n# SPDX-License-Identifier: X\n");
  EXPECT_THAT(TextsOfRealRules(LongCommentBlocks(With(
                  "tools/a.sh",
                  absl::StrCat(head, Times(kLimit, "# c\n"), "set -eu\n")))),
              IsEmpty());
  EXPECT_THAT(TextsOfRealRules(LongCommentBlocks(With(
                  "tools/a.sh", absl::StrCat(head, Times(kLimit + 1, "# c\n"),
                                             "set -eu\n")))),
              SizeIs(1));
}

TEST(LongCommentBlocks, AllowsTwentyLinesThatAreMostlyCitations) {
  for (std::string_view cited :
       {"// fs/ext4/namei.c:7\n", "// fs/ext4/namei.c:ext4_rename\n"}) {
    EXPECT_THAT(TextsOfRealRules(LongCommentBlocks(Tree({
                    {"dcfs/a.cc", absl::StrCat(Times(20, cited), "int x;\n")},
                    {"dcfs/mixed.cc",
                     absl::StrCat("// Linux v7.3-rc4\n", Times(12, cited),
                                  Times(4, "// why\n"), "int x;\n")},
                }))),
                IsEmpty())
        << cited;
    EXPECT_THAT(TextsOfRealRules(LongCommentBlocks(With(
                    "dcfs/a.cc", absl::StrCat(Times(21, cited), "int x;\n")))),
                SizeIs(1))
        << cited;
  }
  EXPECT_THAT(TextsOfRealRules(LongCommentBlocks(With(
                  "dcfs/a.cc", absl::StrCat(Times(20, "// c\n"), "int x;\n")))),
              SizeIs(1));
}

TEST(LongCommentBlocks, CountsEachBlockOnce) {
  EXPECT_THAT(TextsOfRealRules(LongCommentBlocks(With(
                  "dcfs/a.cc", absl::StrCat(Times(30, "// c\n"), "int x;\n")))),
              ElementsAre(HasSubstr("has 1 comment block(s)")));
  EXPECT_THAT(
      TextsOfRealRules(LongCommentBlocks(With(
          "dcfs/a.cc",
          Times(2, absl::StrCat(Times(kLimit + 1, "// c\n"), "int x;\n"))))),
      ElementsAre(HasSubstr("has 2 comment block(s)")));
}

TEST(LongCommentBlocks, ComparesWithTheList) {
  std::string block = absl::StrCat(Times(kLimit + 1, "// c\n"), "int x;\n");
  std::string list = "dcfs/a.cc 1\n";
  EXPECT_THAT(TextsOfRealRules(LongCommentBlocks(Tree(
                  {{std::string(kBlockList), list}, {"dcfs/a.cc", block}}))),
              IsEmpty());
  EXPECT_THAT(
      TextsOfRealRules(LongCommentBlocks(
          Tree({{std::string(kBlockList), list}, {"dcfs/a.cc", "int x;\n"}}))),
      ElementsAre(HasSubstr("lists 1 for dcfs/a.cc, which has 0")));
}

TEST(CommentNames, RefusesANameThatNoCodeHas) {
  EXPECT_THAT(
      TextsOfRealRules(
          CommentNames(With("dcfs/a.cc", "int x;\n// Asks the GoneThing.\n"))),
      ElementsAre(AllOf(
          StartsWith("dcfs/a.cc:2: names GoneThing, which exists nowhere"),
          HasSubstr("name what does this now, or drop the name"),
          HasSubstr("a name from another project goes in "
                    "tools/comment_names_outside.txt with its source"))));
  EXPECT_THAT(TextsOfRealRules(CommentNames(
                  With("dcfs/a.h", "/* One\n * calls GoneHelper. */\n"))),
              ElementsAre(StartsWith("dcfs/a.h:2: names GoneHelper")));
}

TEST(CommentNames, RefusesEachNameInEachPlace) {
  EXPECT_THAT(TextsOfRealRules(CommentNames(
                  With("dcfs/a.c", "// FooBar and BazQux, then FooBar.\n"))),
              SizeIs(3));
  EXPECT_THAT(
      TextsOfRealRules(CommentNames(With(
          "dcfs/a.cc", "struct Alpha {};\n// AlphaBeta::GammaDelta().\n"))),
      ElementsAre(HasSubstr("AlphaBeta"), HasSubstr("GammaDelta")));
  EXPECT_THAT(TextsOfRealRules(
                  CommentNames(With("dcfs/a.cc", "// Ext4Fs and V2Name.\n"))),
              SizeIs(2));
}

TEST(CommentNames, KnowsTheNamesOfCodeAndOfFiles) {
  SourceTree::Files files = {
      {"dcfs/b.h", "/* c */ void GoneHelper();\n"},
      {"dcfs/b.cc", R"(const char *k = "GoneHelper";)"},
      {"tools/x.py", "def GoneHelper(): pass\n"},
      {"tools/x.sh", "GoneHelper=1\n"},
      {"tools/x.bzl", "GoneHelper = 1\n"},
      {"tools/BUILD.bazel", R"(cc_library(name = "GoneHelper"))"},
      {"tools/x.proto", "message GoneHelper {}\n"},
      {"formal/x.tla", "GoneHelper == TRUE\n"},
      {"dcfs/GoneHelper.md", "x\n"},
      {"dcfs/GoneHelper", "x\n"},
  };
  for (const auto &[path, text] : files) {
    EXPECT_THAT(TextsOfRealRules(CommentNames(Tree(
                    {{"dcfs/a.cc", "// Calls GoneHelper.\n"}, {path, text}}))),
                IsEmpty())
        << path;
  }
}

TEST(CommentNames, DoesNotKnowANameOfCommentsAndProse) {
  EXPECT_THAT(TextsOfRealRules(CommentNames(Tree({
                  {"dcfs/a.cc", "// Calls GoneHelper.\n"},
                  {"docs/notes.md", "GoneHelper\n"},
                  {"tools/data.tsv", "GoneHelper\n"},
                  {"tools/x.py", "# GoneHelper\n"},
                  {"tools/x.sh", "# GoneHelper\n"},
                  {"formal/x.tla", "\\* GoneHelper\n(* GoneHelper *)\n"},
              }))),
              SizeIs(1));
}

TEST(CommentNames, KnowsTheStatusCodesOfAbseil) {
  EXPECT_THAT(TextsOfRealRules(CommentNames(With(
                  "dcfs/a.cc",
                  "// InvalidArgument NotFound AlreadyExists PermissionDenied "
                  "ResourceExhausted FailedPrecondition OutOfRange DataLoss "
                  "DeadlineExceeded\n"))),
              IsEmpty());
}

TEST(CommentNames, PassesOverWhatIsNoName) {
  EXPECT_THAT(TextsOfRealRules(CommentNames(
                  With("dcfs/a.cc",
                       "// Foo, bar, FOO, FOOBar, foo_bar(), fooBar, Read(), "
                       "x86Foo and Foo2; my_FooBar x_FooBar FooBar_x\n"))),
              IsEmpty());
}

TEST(CommentNames, ReadsTheCommentsOfOurCxxAlone) {
  EXPECT_THAT(TextsOfRealRules(CommentNames(Tree({
                  {"tools/a.py", "# GoneThing\n"},
                  {"third_party/p/a.cc", "// GoneThing\n"},
                  {"tools/carried_copies.txt",
                   "# known\ntools/c.c | unmodified | u | p | s\n"},
                  {"tools/c.c", "// GoneThing\n"},
                  {"dcfs/not_there.cc", std::nullopt},
              }))),
              IsEmpty());
}

TEST(CommentNames, KnowsTheNamesOfOtherProjectsThatAreListed) {
  auto check = [](std::string_view comment, std::string_view row) {
    return TextsOfRealRules(CommentNames(
        Tree({{"dcfs/a.cc", std::string(comment)},
              {std::string(kOutside), absl::StrCat("# known\n\n", row)}})));
  };
  constexpr std::string_view kRow = "SemaInit\tclang, lib/Sema/SemaInit.cpp\n";
  EXPECT_THAT(check("// Clang's SemaInit.\n", kRow), IsEmpty());
  EXPECT_THAT(
      check("// Nothing.\n", kRow),
      ElementsAre(AllOf(StartsWith("tools/comment_names_outside.txt:3: lists "
                                   "SemaInit, which no comment names"),
                        HasSubstr("delete the row"))));
  for (std::string_view row : {"SemaInit\n", "SemaInit\t \n"}) {
    EXPECT_THAT(check("// SemaInit.\n", row),
                ElementsAre(StartsWith(
                    "tools/comment_names_outside.txt:3: row has no source")));
  }
}

TEST(CommentNames, TakesAMissingListForAnEmptyOne) {
  EXPECT_THAT(TextsOfRealRules(
                  CommentNames(SourceTree({{"dcfs/a.cc", "// SemaInit.\n"}}))),
              SizeIs(1));
}

}  // namespace
}  // namespace dcfs
