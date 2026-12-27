// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/repo_shape/style_call_checks.h"

#include <initializer_list>
#include <string>
#include <string_view>
#include <vector>

#include "absl/strings/str_cat.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/refusal_testonly.h"
#include "tools/repo_shape/source_tree.h"

namespace dcfs {
namespace {

using ::testing::AllOf;
using ::testing::ElementsAre;
using ::testing::HasSubstr;
using ::testing::IsEmpty;

constexpr std::string_view kCxx = "cc_test(name = 'a', srcs = ['a.cc'])\n";
constexpr std::string_view kCall = "style_findings_here()\n";
constexpr std::string_view kUncovered = "tools/repo_shape_style_uncovered.txt";
constexpr std::string_view kUnjudged = "tools/repo_shape_style_unjudged.txt";

// A path that kOurPaths leaves out.
constexpr std::string_view kOutside = "third_party/pin";

std::string CxxAndCall() { return absl::StrCat(kCxx, kCall); }

// tools/BUILD.bazel, whose //tools:style_checks_test has the packages `args`
// among its args and `data` in its data, each as `//PACKAGE` or empty.
std::string TestBuild(std::initializer_list<std::string_view> args,
                      std::initializer_list<std::string_view> data) {
  std::string build =
      "cc_test(name = 'other')\n"
      "cc_test(\n    name = 'style_checks_test',\n    args = ['--x',";
  for (std::string_view package : args) {
    absl::StrAppend(&build, "'$(rootpaths ", package, ":style_findings)',");
  }
  absl::StrAppend(&build, "],\n    data = [':x',");
  for (std::string_view package : data) {
    absl::StrAppend(&build, "'", package, ":style_findings',");
  }
  return absl::StrCat(build, "],\n)\n", kCall);
}

// What the check says of `files`, with a test that reads tools and `packages`
// if no other is given.
std::vector<std::string> Style(
    SourceTree::Files files,
    std::initializer_list<std::string_view> packages = {""}) {
  files.try_emplace("tools/BUILD.bazel", TestBuild(packages, packages));
  files.try_emplace("docs/plan/followups/F1.tsv", "F1\n");
  return TextsOfRealRules(StyleFindingsLast(SourceTree(files)));
}

// The same of dcfs/BUILD.bazel with the text `build`, which the test reads.
std::vector<std::string> StyleOfDcfs(std::string_view build) {
  return Style({{"dcfs/BUILD.bazel", std::string(build)}}, {"//dcfs", ""});
}

// The same of w/BUILD.bazel with the text `build`, of its row in the list of
// the files without the call, and of `files`.
std::vector<std::string> Uncovered(std::string_view build,
                                   std::string_view reason,
                                   SourceTree::Files files = {}) {
  files["w/BUILD.bazel"] = std::string(build);
  files[std::string(kUncovered)] =
      absl::StrCat("# known\nw/BUILD.bazel ", reason, "\n");
  return Style(files);
}

TEST(StyleFindingsLast, WantsTheCallBehindTheTargets) {
  EXPECT_THAT(StyleOfDcfs(CxxAndCall()), IsEmpty());
  EXPECT_THAT(StyleOfDcfs(absl::StrCat(CxxAndCall(), "# the end\n\n")),
              IsEmpty());
  for (std::string_view after :
       {kCxx, kCall, std::string_view("filegroup(name = 'f')\n"),
        std::string_view("x = 1\n")}) {
    EXPECT_THAT(StyleOfDcfs(absl::StrCat(CxxAndCall(), after)),
                ElementsAre(HasSubstr("dcfs/BUILD.bazel: "
                                      "style_findings_here() is not the last "
                                      "statement")))
        << after;
  }
}

TEST(StyleFindingsLast, WantsTheCallWhereATargetIs) {
  constexpr std::string_view kMacros =
      "load('@rules_cc//cc:defs.bzl', 'cc_test', mine = 'cc_binary')\n"
      "x = 1\n"
      "def my_test(name):\n    cc_test(name = name)\n"
      "def outer(name):\n    my_test(name)\n"
      "def native_one(name):\n    native.cc_library(name = name)\n"
      "def aliased(name):\n    mine(name = name)\n"
      "def group(name):\n    native.filegroup(name = name)\n";
  for (std::string_view target :
       {"cc_library()", "cc_binary()", "cc_test()", "qemu_cc_test()",
        "native.cc_test()", "my_test()", "outer()", "native_one()", "aliased()",
        "load(':my.bzl', b = 'my_test')\nb()",
        "load('@rules_cc//cc:defs.bzl', b = 'cc_test')\nb()"}) {
    EXPECT_THAT(Style({{"t/my.bzl", std::string(kMacros)},
                       {"t/BUILD.bazel", absl::StrCat(target, "\n")}}),
                ElementsAre(HasSubstr("t/BUILD.bazel: declares C++ targets and "
                                      "calls no style_findings_here()")))
        << target;
  }
  for (std::string_view target : {"filegroup()", "group()", "x[0]()"}) {
    EXPECT_THAT(Style({{"t/my.bzl", std::string(kMacros)},
                       {"t/BUILD.bazel", absl::StrCat(target, "\n")}}),
                IsEmpty())
        << target;
  }
}

TEST(StyleFindingsLast, TakesAListedFileWithoutTheCall) {
  for (std::string_view reason :
       {"carried third-party code", "C sources only; it reads C++",
        "a gap (F1)"}) {
    EXPECT_THAT(Uncovered(kCxx, reason), IsEmpty()) << reason;
  }
}

TEST(StyleFindingsLast, WantsAReasonThatItKnows) {
  EXPECT_THAT(Uncovered(kCxx, "because"),
              ElementsAre(HasSubstr("lists w/BUILD.bazel with a reason that "
                                    "names no follow-up row")));
  EXPECT_THAT(Uncovered(kCxx, "a gap (F1 and F7)"),
              ElementsAre(HasSubstr("names F7, which is no file of")));
  EXPECT_THAT(Uncovered(kCxx, "known-bad fixtures"),
              ElementsAre(HasSubstr("names no follow-up row")));
  for (std::string_view path :
       {"tools/style_matchers/BUILD.bazel", "tools/warnings/BUILD.bazel"}) {
    EXPECT_THAT(Style({{std::string(path), std::string(kCxx)},
                       {std::string(kUncovered),
                        absl::StrCat(path, " known-bad fixtures\n")}}),
                IsEmpty())
        << path;
  }
}

TEST(StyleFindingsLast, RefusesAStaleRow) {
  EXPECT_THAT(
      Style({{"w/BUILD.bazel", CxxAndCall()},
             {std::string(kUncovered), "w/BUILD.bazel a gap (F1)\n"}},
            {"//w", ""}),
      ElementsAre(HasSubstr("lists w/BUILD.bazel, which has the call")));
  EXPECT_THAT(Uncovered("filegroup()\n", "a gap (F1)"),
              ElementsAre(HasSubstr("which declares no C++ target")));
  EXPECT_THAT(Style({{std::string(kUncovered), "w/BUILD.bazel a gap (F1)\n"}}),
              ElementsAre(HasSubstr("which is not a build file of the tree")));
}

TEST(StyleFindingsLast, WantsNoCxxOfOursWhereTheReasonSaysSo) {
  for (std::string_view reason :
       {"C sources only", "carried third-party code"}) {
    EXPECT_THAT(Uncovered(kCxx, reason, {{"w/a.cc", ""}, {"w/b.c", ""}}),
                ElementsAre(HasSubstr("but w/a.cc is")))
        << reason;
  }
  EXPECT_THAT(Uncovered(kCxx, "C sources only",
                        {{"tools/third_party_files.txt",
                          "w/b.h | MIT | build | upstream\nw/e.h | MIT\n"
                          "w/f.h | MIT | test-only | ours, kept under MIT\n"},
                         {"tools/carried_copies.txt",
                          "w/c.h | unmodified | x | y | z\n"},
                         {"w/b.h", ""},
                         {"w/c.h", ""},
                         {"w/e.h", ""},
                         {"w/f.h", ""},
                         {"w/sub/BUILD.bazel", "filegroup()\n"},
                         {"w/sub/d.cc", ""}}),
              ElementsAre(HasSubstr("but w/f.h is")));
}

TEST(StyleFindingsLast, WantsTheTestToReadEachPackageWithTheCall) {
  EXPECT_THAT(
      Style({{"dcfs/BUILD.bazel", CxxAndCall()}}),
      ElementsAre(HasSubstr("dcfs/BUILD.bazel: calls style_findings_here(), "
                            "but //tools:style_checks_test does not have")));
  EXPECT_THAT(Style({{"dcfs/BUILD.bazel", CxxAndCall()},
                     {"tools/BUILD.bazel", TestBuild({"//dcfs", ""}, {""})}}),
              ElementsAre(HasSubstr("has //dcfs:style_findings in its args "
                                    "and not in its data")));
  for (const std::string &build :
       {TestBuild({"//dcfs", ""}, {""}), TestBuild({""}, {"//dcfs", ""})}) {
    EXPECT_THAT(Style({{"tools/BUILD.bazel", build}}),
                ElementsAre(HasSubstr(
                    "reads //dcfs:style_findings, which has no call")))
        << build;
  }
}

TEST(StyleFindingsLast, WantsTheTest) {
  for (std::string_view build :
       {"", "sh_test(name = 'other')\n", "sh_test('style_checks_test')\n"}) {
    EXPECT_THAT(Style({{"dcfs/BUILD.bazel", CxxAndCall()},
                       {"tools/BUILD.bazel", std::string(build)}}),
                ElementsAre(HasSubstr("has no //tools:style_checks_test")))
        << build;
    EXPECT_THAT(Style({{"tools/BUILD.bazel", std::string(build)}}), IsEmpty())
        << build;
  }
  EXPECT_THAT(TextsOfRealRules(StyleFindingsLast(
                  SourceTree({{"dcfs/BUILD.bazel", CxxAndCall()}}))),
              ElementsAre(HasSubstr("has no //tools:style_checks_test")));
  EXPECT_THAT(
      Style({{"tools/BUILD.bazel", "sh_test(name = 'style_checks_test')\n"}}),
      IsEmpty());
}

TEST(StyleFindingsLast, RefusesAFileThatDoesNotParse) {
  EXPECT_THAT(Style({{"dcfs/BUILD.bazel", "cc_test(\n"}}),
              ElementsAre(AllOf(HasSubstr("dcfs/BUILD.bazel: does not parse"),
                                HasSubstr("a bracket is not closed"))));
  EXPECT_THAT(Style({{"tools/carried_copies.txt",
                      "a/BUILD.bazel | unmodified | x | y | z\n"},
                     {"a/BUILD.bazel", "cc_test(\n"}}),
              IsEmpty());
}

// What the check says of a package outside kOurPaths that has the call and the
// file `file`, where the list of those packages has `rows`.
std::vector<std::string> Outside(std::string_view file,
                                 std::string_view rows = "") {
  return Style({{absl::StrCat(kOutside, "/BUILD.bazel"), CxxAndCall()},
                {absl::StrCat(kOutside, "/", file), ""},
                {std::string(kUnjudged), std::string(rows)}},
               {"//third_party/pin", ""});
}

TEST(StyleFindingsLast, WantsTheCxxOnThePathsOfTheTest) {
  EXPECT_THAT(Outside("x.cc"),
              ElementsAre(HasSubstr(
                  "third_party/pin/BUILD.bazel: calls style_findings_here(), "
                  "but kOurPaths drops the findings of 1 file(s), "
                  "third_party/pin/x.cc")));
  EXPECT_THAT(Outside("x.c"), IsEmpty());
  EXPECT_THAT(Style({{"dcfs/BUILD.bazel", CxxAndCall()}, {"dcfs/x.cc", ""}},
                    {"//dcfs", ""}),
              IsEmpty());
}

TEST(StyleFindingsLast, TakesAListedPackageOutsideThosePaths) {
  EXPECT_THAT(Outside("x.cc", "third_party/pin a gap (F1)\n"), IsEmpty());
  for (std::string_view reason :
       {"carried third-party code (F1)", "C sources only (F1)",
        "known-bad fixtures (F1)"}) {
    EXPECT_THAT(Outside("x.cc", absl::StrCat(kOutside, " ", reason, "\n")),
                ElementsAre(HasSubstr("is a form of the other list")))
        << reason;
  }
  EXPECT_THAT(Outside("x.cc", "third_party/pin a gap\n"),
              ElementsAre(HasSubstr("names no follow-up row")));
  EXPECT_THAT(Outside("x.cc", "third_party/pin a gap (F9)\n"),
              ElementsAre(HasSubstr("names F9, which is no file of")));
}

TEST(StyleFindingsLast, RefusesAListedPackageThatHasNoCall) {
  EXPECT_THAT(
      Style({{"third_party/pin/BUILD.bazel", "filegroup()\n"},
             {"third_party/pin/x.cc", ""},
             {std::string(kUnjudged), "third_party/pin a gap (F1)\n"}},
            {"//third_party/pin", ""}),
      ElementsAre(HasSubstr("reads //third_party/pin:style_findings, which "
                            "has no call"),
                  HasSubstr("which has no C++ file outside kOurPaths")));
}

TEST(StyleFindingsLast, RefusesAStalePackageOutsideThosePaths) {
  constexpr std::string_view kStale =
      "lists third_party/pin, which has no C++ file outside kOurPaths";
  constexpr std::string_view kRow = "third_party/pin a gap (F1)\n";
  EXPECT_THAT(Outside("x.c", kRow), ElementsAre(HasSubstr(kStale)));
  EXPECT_THAT(Style({{std::string(kUnjudged), std::string(kRow)}}),
              ElementsAre(HasSubstr(kStale)));
  EXPECT_THAT(Style({{"third_party/pin/BUILD.bazel", "filegroup()\n"},
                     {"third_party/pin/x.cc", ""},
                     {"tools/BUILD.bazel", "filegroup()\n"},
                     {std::string(kUnjudged), std::string(kRow)}}),
              ElementsAre(HasSubstr(kStale)));
}

}  // namespace
}  // namespace dcfs
