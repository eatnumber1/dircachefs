// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// //tools:unchanged_lines, bedrock's program with dcfs's namespace, over
// repositories made in a temporary directory with a real git.
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/str_cat.h"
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
