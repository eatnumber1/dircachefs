// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Self-check of tools/unchanged_lines.h over diffs as text, and of its command
// (tools/unchanged_lines_main.cc) over repositories made in a temporary
// directory.
#include "tools/unchanged_lines.h"

#include <cstddef>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/container/btree_map.h"
#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/str_split.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/script_test.h"
#include "weakens/process_runner.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::testing::HasSubstr;
using ::testing::Not;
using std::string_view_literals::operator""sv;

// The lines of `text` (split at `|`) as the lines of a diff, each with `mark`.
std::string Marked(std::string_view text, char mark) {
  std::string lines;
  for (std::string_view line : absl::StrSplit(text, '|', absl::SkipEmpty())) {
    absl::StrAppend(&lines, std::string(1, mark), line, "\n");
  }
  return lines;
}

size_t CountOf(std::string_view text) {
  return std::vector<std::string_view>(
             absl::StrSplit(text, '|', absl::SkipEmpty()))
      .size();
}

TEST(AddedLinesOfTest, WhatIsAndIsNotAChangeOfBehaviour) {
  std::vector<std::string> retired = {"testonly"};
  absl::btree_map<std::string, int> raw;
  // One hunk each: the removed lines, then the added lines.
  auto unchanged = [&](std::string_view removed, std::string_view added) {
    std::string diff = absl::StrCat(
        "diff --git a/tools/x.cc b/tools/x.cc\n--- a/tools/x.cc\n",
        "+++ b/tools/x.cc\n@@ -5,", CountOf(removed), " +5,", CountOf(added),
        " @@\n", Marked(removed, '-'), Marked(added, '+'));
    return AddedLinesOf(diff, retired, raw)["tools/x.cc"].unchanged;
  };
  using Lines = std::vector<int>;
  EXPECT_EQ(unchanged("x = testonly::F();", "x = F();"), Lines({5}));
  EXPECT_EQ(unchanged("x = a::testonly::F();", "x = a::F();"), Lines());
  EXPECT_EQ(unchanged("x = testonly::F();", "x = G();"), Lines());
  EXPECT_EQ(unchanged("x = testonly::F();", "y = F();"), Lines());
  EXPECT_EQ(unchanged("x = testonly::F();", "x = testonly::F();"), Lines({5}));
  EXPECT_EQ(unchanged("x = testonly;", "x = ;"), Lines());
  EXPECT_EQ(unchanged("x = \"a\\\"b\" + 'c' + 1'0;", "x =\"a\\\"b\"+'c'+1'0;"),
            Lines({5}));
  EXPECT_EQ(unchanged("x = \"a\";", "x = \"b\";"), Lines());
  EXPECT_EQ(unchanged("x = 1;  // one", "x = 1;  // uno"), Lines({5}));
  // Reflowed: two lines of tokens become three; a comment line has no tokens.
  EXPECT_EQ(unchanged("f(testonly::g(a,|b));", "f(g(a,|b|));"),
            Lines({5, 6, 7}));
  // A line that moves past another is a change, as is a brace that moves past
  // the call it closes.
  EXPECT_EQ(unchanged("f(a);|g(testonly::b);", "g(b);|f(a);"), Lines());
  EXPECT_EQ(unchanged("if (testonly::Ready()) {|  }|testonly::Go();",
                      "if (Ready()) {|Go();|}"),
            Lines({5}));
  EXPECT_EQ(unchanged("f(a);|f(a);", "f(a);|f(b);"), Lines({5}));
  EXPECT_EQ(unchanged("", "f();|// c"), Lines({6}));
  EXPECT_EQ(unchanged("namespace dcfs::testonly {", "namespace dcfs {"),
            Lines({5}));
  EXPECT_EQ(unchanged("namespace dcfs::other {", "namespace dcfs {"), Lines());
  EXPECT_EQ(unchanged("a = ::dcfs::testonly::F(b::dcfs::testonly::G());",
                      "a = F(b::dcfs::G());"),
            Lines());
  EXPECT_EQ(unchanged("a = ::dcfs::testonly::F(b::dcfs::testonly::G());",
                      "a = ::dcfs::F(b::dcfs::G());"),
            Lines());
  EXPECT_EQ(unchanged("a = (::dcfs::testonly::F());", "a = (F());"),
            Lines({5}));
  EXPECT_EQ(unchanged("a = ::dcfs::testonly::F();", "a = F();"), Lines({5}));
  EXPECT_EQ(unchanged("a = dcfs x testonly::F();", "a = dcfs x F();"),
            Lines({5}));
  EXPECT_EQ(unchanged("x = testonly", "x = testonly"), Lines({5}));
  EXPECT_EQ(unchanged("x = a';", "x = a';"), Lines({5}));
  EXPECT_EQ(unchanged("x = a'", "x = a'"), Lines({5}));
  EXPECT_EQ(unchanged("_x = testonly::_F();", "_x = _F();"), Lines({5}));
  EXPECT_EQ(unchanged("dcfs::testonly::F();", "F();"), Lines({5}));
  EXPECT_EQ(unchanged("::dcfs::testonly::F();", "F();"), Lines({5}));
  EXPECT_EQ(unchanged("return ::dcfs::testonly::F();", "return ::dcfs::F();"),
            Lines({5}));
  EXPECT_EQ(unchanged("a = x ::dcfs::testonly::F();", "a = x ::dcfs::F();"),
            Lines());
  EXPECT_EQ(unchanged("a = 1 ::dcfs::testonly::F();", "a = 1 ::dcfs::F();"),
            Lines({5}));
  EXPECT_EQ(unchanged("namespace dcfs::testonly", "namespace dcfs"),
            Lines({5}));
  EXPECT_EQ(unchanged("f(dcfs::testonly {", "f(dcfs {"), Lines());
  // `//` of a raw string is no comment, and white space is text, in the files
  // that hold one: a line is the removed line exactly, or without `Q::`.
  EXPECT_EQ(unchanged("http://a", "http://b"), Lines({5}));
  EXPECT_EQ(unchanged("  f(a);", "f(a);"), Lines({5}));
  raw["tools/x.cc"] = 1;
  EXPECT_EQ(unchanged("http://a", "http://b"), Lines());
  EXPECT_EQ(unchanged("http://a  ", "http://a"), Lines());
  EXPECT_EQ(unchanged("  f(a);", "f(a);"), Lines());
  EXPECT_EQ(unchanged("  f(a);", "  f(a);"), Lines({5}));
  EXPECT_EQ(unchanged("  x = testonly::F();", "  x = F();"), Lines({5}));
  EXPECT_EQ(unchanged("  x = dcfs::testonly::F();", "  x = F();"), Lines({5}));
  EXPECT_EQ(unchanged("  x = testonly::F();|  y;", "  x = F();"), Lines());
  // `Q::` goes only at the start of a name; literal text is still affected.
  EXPECT_EQ(unchanged("  x = mytestonly::F();", "  x = myF();"), Lines());
  EXPECT_EQ(unchanged("testonly::F();", "F();"), Lines({5}));
  // Another scope's `Q::` is not ours: `absl::testonly::F` is another symbol.
  EXPECT_EQ(unchanged("  x = a::testonly::F();", "  x = a::F();"), Lines());
  EXPECT_EQ(unchanged("  x = absl::testonly::X();", "  x = absl::X();"),
            Lines());
  EXPECT_EQ(unchanged("  x = a::dcfs::testonly::F();", "  x = a::dcfs::F();"),
            Lines());
  EXPECT_EQ(unchanged("  x = ::dcfs::testonly::F();", "  x = ::dcfs::F();"),
            Lines({5}));
  EXPECT_EQ(unchanged("  x = ::dcfs::testonly::F();", "  x = F();"),
            Lines({5}));
  EXPECT_EQ(unchanged("  x = (dcfs::testonly::F());", "  x = (dcfs::F());"),
            Lines({5}));
  EXPECT_EQ(unchanged("  x = ::testonly::F();", "  x = ::F();"), Lines({5}));
  EXPECT_EQ(unchanged("::testonly::F();", "::F();"), Lines({5}));
  EXPECT_EQ(unchanged("dcfs::testonly::F();", "F();"), Lines({5}));
  EXPECT_EQ(unchanged("  x = a:::testonly::F();", "  x = a:::F();"), Lines());
  EXPECT_EQ(unchanged("  x = c ?a:testonly::F();", "  x = c ?a:F();"), Lines());
  EXPECT_EQ(unchanged("  s = \"testonly::F\";", "  s = \"F\";"), Lines({5}));
  EXPECT_EQ(unchanged("  x = F(testonly::testonly::G);", "  x = F(G);"),
            Lines({5}));
  EXPECT_EQ(unchanged("  f(a);|  g(b);", "  g(b);|  f(a);"), Lines());
}

// An #include of a header and the three lines of a header guard hold no code
// that a coverage run could count, whatever they were.
TEST(AddedLinesOfTest, AnIncludeOfAHeaderOrAGuardIsNoLineToJudge) {
  auto unchanged = [](std::string_view added) {
    std::string diff =
        absl::StrCat("--- a/x.h\n+++ b/x.h\n@@ -4,0 +5,", CountOf(added),
                     " @@\n", Marked(added, '+'));
    return AddedLinesOf(diff, {}, {})["x.h"].unchanged;
  };
  using Lines = std::vector<int>;
  EXPECT_EQ(unchanged("#include \"dcfs/base/fd.h\"|#include <sys/stat.h>|"
                      "#include <vector>  // std::vector|f();"),
            Lines({5, 6, 7}));
  EXPECT_EQ(unchanged("#ifndef DCFS_BASE_FD_H_|#define DCFS_BASE_FD_H_|"
                      "#endif  // DCFS_BASE_FD_H_"),
            Lines({5, 6, 7}));
  // What may bring code to its place, or decide whether code is compiled.
  for (std::string_view judged : {"#include \"table.inc\"",
                                  "#include \"a.h\" f();",
                                  "#include NAME",
                                  "#include <table.inc>",
                                  "#include \"vector\"",
                                  "#include ",
                                  "#define F(x)_H_",
                                  "#endif  // A.H_H_",
                                  "#include \"a.h",
                                  "  #include \"a.h\"",
                                  "#ifndef NDEBUG",
                                  "#ifdef A_H_",
                                  "#define A_H_ 1",
                                  "#define A_H_ \\",
                                  "#define A 1",
                                  "#endif",
                                  "#endif  // NDEBUG",
                                  "#endif A_H_",
                                  "#if A_H_",
                                  "#else",
                                  "#undef A_H_",
                                  "#ifndef"}) {
    EXPECT_EQ(unchanged(judged), Lines()) << judged;
  }
}

// In a file with a raw string such a line may be its text, unless it stands
// above the first one.
TEST(AddedLinesOfTest, AnIncludeBelowARawStringIsJudged) {
  constexpr std::string_view kDiff =
      "--- a/x.cc\n+++ b/x.cc\n@@ -4 +4 @@\n-#include \"a.h\"\n"
      "+#include \"b/a.h\"\n@@ -9 +9 @@\n-#include \"a.h\"\n"
      "+#include \"b/a.h\"\n";
  EXPECT_EQ(AddedLinesOf(kDiff, {}, {{"x.cc", 7}})["x.cc"].unchanged,
            std::vector<int>({4}));
  EXPECT_EQ(AddedLinesOf(kDiff, {}, {{"x.cc", 4}})["x.cc"].unchanged,
            std::vector<int>());
}

// A file moved as it was has no hunk, and a row that says so.
TEST(AddedLinesOfTest, AFileThatOnlyMovedHasNoLineToJudge) {
  absl::btree_map<std::string, AddedLines> files = AddedLinesOf(
      "diff --git a/a b.c b/c/a b.c\nsimilarity index 100%\n"
      "rename from a b.c\nrename to c/a b.c\n"
      "diff --git a/m.c b/c/m.c\nsimilarity index 98%\nrename from m.c\n"
      "rename to c/m.c\n--- a/m.c\n+++ b/c/m.c\n@@ -1 +1,2 @@\n-a\n+b\n"
      "+rename to d.c\n"
      "diff --git a/x.sh b/x.sh\nold mode 100644\nnew mode 100755\n",
      {}, {});
  ASSERT_THAT(files, ::testing::SizeIs(2));
  EXPECT_EQ(files.at("c/a b.c").added, 0);
  EXPECT_EQ(files.at("c/m.c").added, 2);
}

TEST(AddedLinesOfTest, TheFilesOfADiffAndTheNamespacesItRemoves) {
  std::string diff =
      "diff --git a/gone.cc b/gone.cc\n--- a/gone.cc\n+++ /dev/null\n"
      "@@ -1,2 +0,0 @@\n-namespace testonly {\n-int a;\n"
      "diff --git a/a.cc b/a.cc\n--- a/a.cc\n+++ b/a.cc\t\n"
      "@@ -1 +1,0 @@\n-namespace dcfs::cache {\n"
      "@@ -3,0 +4 @@\n+namespace dcfs::events {\n\\ No newline at end of file\n"
      "@@ -x +y @@\n@@ -1,x +1 @@\n@@ -1\n@@ -1 @@\n@@ -1 x @@\n@@ -1 +y @@\n"
      "diff --git a/b.cc b/b.cc\n--- a/b.cc\n+++ b/b.cc\n"
      "@@ -1,6 +1,2 @@\n-namespace events {\n-namespace dcfs::a::b {\n"
      "-namespace {\n-namespace dcfs {\n-namespace tail\n-int namespace;\n"
      "\\ No newline at end of file\n"
      "+namespace events {\n+x\n";
  EXPECT_THAT(RemovedNamespaces(diff),
              ::testing::ElementsAre("cache", "tail", "testonly"));
  absl::btree_map<std::string, AddedLines> files = AddedLinesOf(diff, {}, {});
  EXPECT_THAT(files, ::testing::SizeIs(2));
  EXPECT_EQ(files.at("a.cc").added, 1);
  EXPECT_EQ(files.at("b.cc").added, 2);
  // Two lines removed and two added, but the hunk removes six: no pairing.
  EXPECT_THAT(files.at("b.cc").unchanged, ::testing::IsEmpty());
}

TEST(RowsTest, FilesWithTheirUnchangedLinesAndBack) {
  absl::btree_map<std::string, AddedLines> files;
  files["a b.cc"] = {.added = 2, .unchanged = {1, 2}};
  files["c.cc"] = {.added = 1, .unchanged = {}};
  std::string rows = FormatUnchangedRows(files);
  EXPECT_EQ(rows,
            "file 2 a b.cc\nunchanged 1 a b.cc\nunchanged 2 a b.cc\n"
            "file 1 c.cc\n");
  absl::btree_map<std::string, AddedLines> back =
      ParseUnchangedRows(absl::StrCat(rows, "junk\nfile x y\nother 1 z\n"));
  EXPECT_EQ(back["a b.cc"].added, 2);
  EXPECT_EQ(back["a b.cc"].unchanged, std::vector<int>({1, 2}));
  EXPECT_EQ(back["c.cc"].added, 1);
  EXPECT_THAT(back, ::testing::SizeIs(2));
}

// The command, over repositories made in a temporary directory.
class CommandTest : public ::testing::Test {
 protected:
  void SetUp() override {
    ASSERT_OK_AND_ASSIGN(repo_, ScriptNewDirectory("repo"));
    Git({"init", "-q", "-b", "main"});
    Put("tools/names.h",
        "namespace dcfs::testonly {\nint One();\n}  // namespace "
        "dcfs::testonly\n");
  }

  void Put(std::string_view name, std::string_view text) {
    ASSERT_THAT(ScriptWriteFile(absl::StrCat(repo_, "/", name), text), IsOk());
  }

  std::string Git(const std::vector<std::string> &args) {
    absl::StatusOr<std::string> git = ResolveProgram("git", ScriptEnv("PATH"));
    EXPECT_THAT(git, IsOk());
    std::vector<std::pair<std::string, std::string>> environment = {
        {"GIT_CONFIG_NOSYSTEM", "1"},
        {"GIT_CONFIG_GLOBAL", "/dev/null"},
        // No background maintenance or gc in the scratch repo.
        {"GIT_CONFIG_COUNT", "2"},
        {"GIT_CONFIG_KEY_0", "maintenance.auto"},
        {"GIT_CONFIG_VALUE_0", "false"},
        {"GIT_CONFIG_KEY_1", "gc.auto"},
        {"GIT_CONFIG_VALUE_1", "0"},
        {"GIT_AUTHOR_NAME", "Test"},
        {"GIT_AUTHOR_EMAIL", "t@example.com"},
        {"GIT_COMMITTER_NAME", "Test"},
        {"GIT_COMMITTER_EMAIL", "t@example.com"}};
    absl::StatusOr<ScriptOutcome> run =
        RunScript(git.ok() ? *git : "", args,
                  {.directory = repo_, .environment = environment});
    EXPECT_THAT(run, IsOk());
    return run.ok() ? run->output : "";
  }

  // Commits the files as they are, and returns the commit.
  std::string Commit() {
    Git({"add", "-A"});
    Git({"commit", "-q", "-m", "c"});
    return std::string(absl::StripAsciiWhitespace(Git({"rev-parse", "HEAD"})));
  }

  // The command in the directory of the repository, with `environment`.
  ScriptOutcome Command(
      const std::vector<std::string> &args,
      std::span<const std::pair<std::string, std::string>> environment = {}) {
    absl::StatusOr<ScriptOutcome> run =
        RunScript(ScriptPathFromEnv("UNCHANGED_LINES"), args,
                  {.capture = ScriptCapture::kStdout,
                   .directory = repo_,
                   .environment = environment});
    EXPECT_THAT(run, IsOk());
    return run.ok() ? *run : ScriptOutcome{.exit_code = -1};
  }

  ScriptOutcome Rows(std::vector<std::string> args) {
    args.insert(args.begin(), absl::StrCat("--workspace=", repo_));
    return Command(args);
  }

  // The rows of the range `base`..HEAD.
  std::string Range(const std::string &base) {
    ScriptOutcome run = Rows({absl::StrCat("--base=", base), "--head=HEAD"});
    EXPECT_EQ(run.exit_code, 0);
    return run.output;
  }

  std::string repo_;
};

TEST_F(CommandTest, TheScratchRepoRunsNoBackgroundGitWork) {
  EXPECT_EQ(Git({"config", "--get", "maintenance.auto"}), "false\n");
  EXPECT_EQ(Git({"config", "--get", "gc.auto"}), "0\n");
}

TEST_F(CommandTest, ARetiredNamespacesQualifierIsUnchanged) {
  Put("tools/w.cc", "int W() { return testonly::One(); }\n");
  std::string base = Commit();
  Put("tools/names.h", "namespace dcfs {\nint One();\n}  // namespace dcfs\n");
  Put("tools/w.cc", "int W() { return One(); }\n");
  Commit();
  EXPECT_EQ(Range(base),
            "file 2 tools/names.h\nunchanged 1 tools/names.h\n"
            "unchanged 3 tools/names.h\nfile 1 tools/w.cc\n"
            "unchanged 1 tools/w.cc\n");
}

TEST_F(CommandTest, ANamespaceThatLivesOnInANestedDeclarationIsNotRetired) {
  Put("tools/w.cc", "int W() { return testonly::internal::One(); }\n");
  std::string base = Commit();
  Put("tools/names.h", "namespace dcfs::testonly::internal {\nint One();\n}\n");
  Put("tools/w.cc", "int W() { return internal::One(); }\n");
  Commit();
  EXPECT_THAT(Range(base), Not(HasSubstr("unchanged 1 tools/w.cc")));
  // Likewise for the other shapes of a declaration that stays.
  for (std::string_view kept :
       {"namespace testonly::detail {\n", "inline namespace testonly {\n",
        "  namespace testonly\n{\n"}) {
    Put("tools/names.h", kept);
    Commit();
    EXPECT_THAT(Range(base), Not(HasSubstr("unchanged 1 tools/w.cc"))) << kept;
  }
}

TEST_F(CommandTest, ACommentIsNoTokenExceptInAFileWithARawString) {
  Put("tools/w.cc", "// one\nint W();\n");
  Put("tools/r.cc", "const char *kText = R\"(\nhttp://a\n)\";\n");
  std::string base = Commit();
  Put("tools/w.cc", "// two\nint W();\n");
  Put("tools/r.cc", "const char *kText = R\"(\nhttp://b\n)\";\n");
  Commit();
  EXPECT_THAT(Range(base), HasSubstr("unchanged 1 tools/w.cc"));
  EXPECT_THAT(Range(base), HasSubstr("file 1 tools/r.cc\n"));
  EXPECT_THAT(Range(base), Not(HasSubstr("unchanged 2 tools/r.cc")));
}

// A raw string at BASE, turned into code at HEAD, whose lines are only
// re-indented: the text of its lines is what changed.
TEST_F(CommandTest, AFileThatHeldARawStringAtBaseIsComparedExactly) {
  Put("tools/r.cc", "const char *kText = R\"(\nf(a);\n)\";\n");
  Put("tools/w.cc", "const char *kText = Q(\nf(a);\n);\n");
  std::string base = Commit();
  Put("tools/r.cc", "void F() {\n  f(a);\n}\n");
  Put("tools/w.cc", "void F() {\n  f(a);\n}\n");
  Commit();
  EXPECT_THAT(Range(base), HasSubstr("file 3 tools/r.cc\n"));
  EXPECT_THAT(Range(base), Not(HasSubstr("tools/r.cc\nunchanged")));
  EXPECT_THAT(Range(base), Not(HasSubstr("unchanged 2 tools/r.cc")));
  EXPECT_THAT(Range(base), HasSubstr("unchanged 2 tools/w.cc"));
}

// The include block stands above the raw string, the string's text below.
TEST_F(CommandTest, AnIncludeAboveTheFirstRawStringIsUnchanged) {
  Put("tools/r.cc",
      "#include \"tools/a.h\"\nconst char *kText = R\"(\n"
      "#include \"tools/a.h\"\n)\";\nconst char *kMore = R\"()\";\n");
  Put("tools/w.cc", "#include \"tools/a.h\"\nconst char *kText = R\"()\";\n");
  Put("tools/data.bin", "\0R\"\n"sv);
  std::string base = Commit();
  Put("tools/r.cc",
      "#include \"tools/base/a.h\"\nconst char *kText = R\"(\n"
      "#include \"tools/base/a.h\"\n)\";\nconst char *kMore = R\"()\";\n");
  Put("tools/w.cc", "#include \"tools/base/a.h\"\nconst char *kText = 0;\n");
  Commit();
  EXPECT_EQ(Range(base),
            "file 2 tools/r.cc\nunchanged 1 tools/r.cc\n"
            "file 2 tools/w.cc\nunchanged 1 tools/w.cc\n");
}

TEST_F(CommandTest, TheWorkspaceIsTheCurrentDirectoryUnlessGiven) {
  std::string base = Commit();
  Put("tools/w.cc", "int W();\n");
  Commit();
  ScriptOutcome here = Command({absl::StrCat("--base=", base), "--head=HEAD"});
  EXPECT_EQ(here.exit_code, 0);
  EXPECT_EQ(here.output, Range(base));
  EXPECT_THAT(here.output, HasSubstr("file 1 tools/w.cc\n"));
}

TEST_F(CommandTest, WithoutGitOnThePathItIsNoVerdict) {
  std::string head = Commit();
  std::vector<std::pair<std::string, std::string>> environment = {{"PATH", ""}};
  EXPECT_EQ(Command({absl::StrCat("--base=", head), "--head=HEAD"}, environment)
                .exit_code,
            2);
}

TEST_F(CommandTest, AFailureOfGitOrOfTheArgumentsIsNoVerdict) {
  std::string head = Commit();
  EXPECT_EQ(Rows({"--base=no-such-revision", "--head=HEAD"}).exit_code, 2);
  EXPECT_EQ(Rows({absl::StrCat("--base=", head), "--head=-p"}).exit_code, 2);
  EXPECT_EQ(Rows({absl::StrCat("--base=", head)}).exit_code, 2);
  EXPECT_EQ(Rows({"--head=HEAD"}).exit_code, 2);
  EXPECT_EQ(Rows({"--base=-p", "--head=HEAD"}).exit_code, 2);
  EXPECT_EQ(Rows({"--unknown"}).exit_code, 2);
  EXPECT_EQ(Rows({"--workspace=/no/such/directory",
                  absl::StrCat("--base=", head), "--head=HEAD"})
                .exit_code,
            2);
}

}  // namespace
}  // namespace dcfs
