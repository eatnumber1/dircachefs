// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "tools/repo_shape/python_checks.h"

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
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::StartsWith;

constexpr std::string_view kList = "tools/repo_shape_python_files.txt";
constexpr std::string_view kMain = "if __name__ == \"__main__\":\n    main()\n";

// What the check says of `files` with a list that has tools/a.py and
// //tools:a_lib, which are there.
std::vector<std::string> Frozen(SourceTree::Files files) {
  files.try_emplace(std::string(kList), "# known\ntools/a.py\n//tools:a_lib\n");
  files.try_emplace("tools/a.py", "x = 1\n");
  files.try_emplace("tools/BUILD.bazel", "py_library(name = \"a_lib\")\n");
  return TextsOfRealRules(PythonFrozen(SourceTree(files)));
}

std::vector<std::string> AfterMain(std::string_view text) {
  return TextsOfRealRules(
      CodeAfterMain(SourceTree({{"tools/a.py", std::string(text)}})));
}

TEST(PythonFrozen, TakesTheListedPython) { EXPECT_THAT(Frozen({}), IsEmpty()); }

TEST(PythonFrozen, RefusesANewFile) {
  for (std::string_view path :
       {"tools/b.py", "tools/a_test.py", "third_party/llvm/b.py",
        "tools/testonly/b.py"}) {
    EXPECT_THAT(Frozen({{std::string(path), ""}}),
                ElementsAre(AllOf(
                    StartsWith(absl::StrCat(path, ": is new Python (the list")),
                    HasSubstr("fix: write it in C++"))))
        << path;
  }
}

TEST(PythonFrozen, TakesACarriedCopyAndAnotherLanguage) {
  EXPECT_THAT(Frozen({{"third_party/p/up.py", ""},
                      {"third_party/p/up.bzl", "py_library(name = 'x')\n"},
                      {"tools/b.cc", ""},
                      {"tools/carried_copies.txt",
                       "third_party/p/up.py | unmodified | x | y | 0\n"
                       "third_party/p/up.bzl | unmodified | x | y | 0\n"}}),
              IsEmpty());
}

TEST(PythonFrozen, RefusesANewTarget) {
  for (std::string_view call :
       {"py_binary(name = \"b\")", "py_library(srcs = [\"a.py\"], name = 'b')",
        "native.py_library(name = 'b')"}) {
    EXPECT_THAT(Frozen({{"x/BUILD.bazel", std::string(call)}}),
                ElementsAre(StartsWith("//x:b: is new Python")))
        << call;
  }
  EXPECT_THAT(Frozen({{"BUILD", "py_binary(name = 'b')"}}),
              ElementsAre(StartsWith("//:b: is new Python")));
  EXPECT_THAT(
      Frozen({{"x/d.bzl", "def f(name):\n    native.py_binary(name = name)\n"},
              {"x/e.bzl", "def f(k):\n    py_library(**k)\n"}}),
      ElementsAre(StartsWith("x/d.bzl:py_binary: is new Python"),
                  StartsWith("x/e.bzl:py_library: is new Python")));
}

TEST(PythonFrozen, TakesATestTargetAndAComment) {
  EXPECT_THAT(Frozen({{"x/BUILD.bazel",
                       "py_test(name = 'b')\n# py_binary(name = 'c')\n"}}),
              IsEmpty());
}

TEST(PythonFrozen, RefusesALineForWhatIsGone) {
  EXPECT_THAT(
      Frozen({{std::string(kList),
               "tools/a.py\n//tools:a_lib\ntools/gone.py\n//tools:gone\n"}}),
      ElementsAre(HasSubstr("lists //tools:gone, which is gone"),
                  HasSubstr("lists tools/gone.py, which is gone")));
  EXPECT_THAT(Frozen({{"tools/BUILD.bazel", "x = (\n"}}),
              ElementsAre(HasSubstr("BUILD.bazel: does not parse, so its"),
                          HasSubstr("lists //tools:a_lib, which is gone")));
}

TEST(PythonFrozen, WantsTheList) {
  EXPECT_THAT(TextsOfRealRules(PythonFrozen(SourceTree({}))),
              ElementsAre(StartsWith(absl::StrCat(kList, ": is missing"))));
}

TEST(CodeAfterMain, RefusesTheFirstStatementBehindTheBlock) {
  EXPECT_THAT(
      AfterMain(
          absl::StrCat("x = 1\n", kMain, "\n\nclass T:\n    pass\ny = 1\n")),
      ElementsAre(StartsWith("tools/a.py:6: code after the `if __name__ == "
                             "\"__main__\":` block")));
  EXPECT_THAT(AfterMain("if __name__ == '__main__': main()\nf()\n"),
              ElementsAre(StartsWith("tools/a.py:2: ")));
}

TEST(CodeAfterMain, TakesABlockAtTheEndAndNone) {
  EXPECT_THAT(AfterMain(absl::StrCat("x = 1\n", kMain)), IsEmpty());
  EXPECT_THAT(AfterMain(absl::StrCat(kMain, "\n# The end.\n")), IsEmpty());
  EXPECT_THAT(
      AfterMain("if __name__ == '__main__':\n    main(\n        1\n)\n"),
      IsEmpty());
  EXPECT_THAT(
      AfterMain("if __name__ == '__main__':\n    main(\"\"\"\nx\n\"\"\")\n"),
      IsEmpty());
  EXPECT_THAT(AfterMain("if x:\n    pass\ny = 1\n"), IsEmpty());
  EXPECT_THAT(AfterMain("# if __name__ == '__main__':\ny = 1\n"), IsEmpty());
  EXPECT_THAT(TextsOfRealRules(CodeAfterMain(SourceTree(
                  {{"tools/a.txt", absl::StrCat(kMain, "x = 1\n")}}))),
              IsEmpty());
}

}  // namespace
}  // namespace dcfs
