// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// The programs rules_gen, google_stubs and google_section, run as their users
// run them: what they write, what they print and how they exit.
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status_matchers.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "bedrock/syscalls.h"
#include "bedrock/testonly/assert_ok_and_assign.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "tools/script_test.h"
#include "tools/testonly/pinned_guides_fixture.h"

namespace dcfs {
namespace {

using ::absl_testing::IsOk;
using ::absl_testing::IsOkAndHolds;
using ::testing::AllOf;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::Not;

class RuleProgramsTest : public ::testing::Test {
 protected:
  void SetUp() override {
    std::string_view name =
        ::testing::UnitTest::GetInstance()->current_test_info()->name();
    ASSERT_OK_AND_ASSIGN(root_, ScriptNewDirectory(name));
    Write("docs/rules/google/_sections.md",
          "# Google\n\n## C++\n\n<!-- rules: cpp -->\n\n"
          "## Python\n\n<!-- rules: python -->\n\n"
          "## Shell\n\n<!-- rules: shell -->\n");
    Write("docs/rules/google/audience.tsv", "cpp#Naming\tauthor\trule\n");
    Write("cppguide.html", kFixtureCppGuide);
    Write("pyguide.md", kFixturePythonGuide);
    Write("shellguide.md", kFixtureShellGuide);
  }

  void Write(std::string_view path, std::string_view text) {
    ASSERT_THAT(ScriptWriteFile(Path(path), text), IsOk());
  }
  std::string Path(std::string_view path) const {
    return absl::StrCat(root_, "/", path);
  }

  // Runs the program that the environment variable `program` names.
  static ScriptOutcome Run(std::string_view program,
                           const std::vector<std::string> &args) {
    absl::StatusOr<ScriptOutcome> outcome =
        RunScript(ScriptPathFromEnv(program), args);
    if (!outcome.ok()) {
      return {.exit_code = -1, .output = outcome.status().ToString()};
    }
    return *outcome;
  }
  ScriptOutcome RulesGen(std::string_view mode) const {
    return Run("RULES_GEN",
               {std::string(mode), absl::StrCat("--root=", root_)});
  }
  ScriptOutcome GoogleStubs(std::string_view mode) const {
    return Run("GOOGLE_STUBS", {Path("cppguide.html"), Path("pyguide.md"),
                                Path("shellguide.md"), std::string(mode),
                                absl::StrCat("--root=", root_)});
  }

 private:
  std::string root_;
};

TEST_F(RuleProgramsTest, CheckFailsUntilWriteHasRun) {
  ScriptOutcome check = GoogleStubs("--check");
  EXPECT_EQ(check.exit_code, 1);
  EXPECT_THAT(check.output,
              HasSubstr("docs/rules/google/cpp-naming.md: is missing; fix: "
                        "tools/bazel run //tools:google_stubs -- --write\n"));

  ScriptOutcome write = GoogleStubs("--write");
  EXPECT_EQ(write.exit_code, 0) << write.output;
  EXPECT_THAT(write.output, IsEmpty());
  EXPECT_EQ(GoogleStubs("--check").exit_code, 0);
  // It wrote the pages too.
  EXPECT_THAT(ScriptReadFile(Path("docs/rules/authors-guide.md")),
              IsOkAndHolds(HasSubstr("[Naming]")));
  EXPECT_EQ(RulesGen("--check").exit_code, 0);

  Write("docs/rules/authors-guide.md", "By hand.\n");
  check = RulesGen("--check");
  EXPECT_EQ(check.exit_code, 1);
  EXPECT_THAT(
      check.output,
      AllOf(HasSubstr("docs/rules/authors-guide.md: is stale; fix: "),
            HasSubstr("`tools/bazel run //tools:rules_gen -- --write`")));
  EXPECT_EQ(RulesGen("--write").exit_code, 0);
  EXPECT_EQ(RulesGen("--check").exit_code, 0);
}

TEST_F(RuleProgramsTest, TheSharedRulesAreArguments) {
  Write("docs/rules/design/_sections.md",
        "# Design\n\n## One\n\n<!-- rules: 1 -->\n");
  Write("shared/docs/rules/design/alpha.md",
        "---\nid: rule-alpha\nkind: local\nmechanized: none\n"
        "audience: [author]\nstrength: rule\nsection: 1\norder: 1\n"
        "layout: block\ntitle: Alpha\n---\n\nThe rule.\n");
  std::string shared = Path("shared/docs/rules/design/alpha.md");
  std::string root = absl::StrCat("--root=", Path(""));
  std::vector<std::string> stubs = {Path("cppguide.html"),
                                    Path("pyguide.md"),
                                    Path("shellguide.md"),
                                    shared,
                                    "--write",
                                    root};
  ScriptOutcome write = Run("GOOGLE_STUBS", stubs);
  EXPECT_EQ(write.exit_code, 0) << write.output;
  EXPECT_THAT(ScriptReadFile(Path("docs/rules/authors-guide.md")),
              IsOkAndHolds(AllOf(HasSubstr("[Naming]"), HasSubstr("[Alpha]"))));
  EXPECT_EQ(Run("RULES_GEN", {shared, "--check", root}).exit_code, 0);
  EXPECT_EQ(RulesGen("--check").exit_code, 1);
}

TEST_F(RuleProgramsTest, TheStubOfASectionThatIsGoneGoes) {
  ASSERT_EQ(GoogleStubs("--write").exit_code, 0);
  Write("shellguide.md", "# Shell Style Guide\n");
  ScriptOutcome check = GoogleStubs("--check");
  EXPECT_EQ(check.exit_code, 1);
  EXPECT_THAT(
      check.output,
      HasSubstr("shell-background.md: is for no section of the pinned"));
  EXPECT_EQ(GoogleStubs("--write").exit_code, 0);
  EXPECT_THAT(ScriptReadFile(Path("docs/rules/google/shell-background.md")),
              Not(IsOk()));
  EXPECT_EQ(GoogleStubs("--check").exit_code, 0);
}

TEST_F(RuleProgramsTest, AProblemFailsBothModesAndWritesNothing) {
  Write("docs/rules/google/audience.tsv", "cpp#Gone\tauthor\trule\n");
  for (std::string_view mode : {"--write", "--check"}) {
    ScriptOutcome run = GoogleStubs(mode);
    EXPECT_EQ(run.exit_code, 1);
    EXPECT_THAT(run.output, HasSubstr("names cpp#Gone, which is not a"));
  }
  Write("docs/rules/google/audience.tsv", "");
  Write("docs/rules/google/bare.md", "Just text.\n");
  for (std::string_view mode : {"--write", "--check"}) {
    ScriptOutcome run = RulesGen(mode);
    EXPECT_EQ(run.exit_code, 1);
    EXPECT_EQ(run.output, "docs/rules/google/bare.md: has no front matter\n");
  }
  EXPECT_THAT(ScriptReadFile(Path("docs/rules/authors-guide.md")), Not(IsOk()));
}

TEST_F(RuleProgramsTest, StubsAreWrittenBesideARuleThatIsWrong) {
  Write("docs/rules/google/_sections.md", "# Google\n");
  EXPECT_EQ(GoogleStubs("--write").exit_code, 0);
  EXPECT_EQ(GoogleStubs("--check").exit_code, 0);
  EXPECT_THAT(ScriptReadFile(Path("docs/rules/authors-guide.md")), Not(IsOk()));
}

TEST_F(RuleProgramsTest, WithNoRootItIsTheCheckoutOfBazelRun) {
  std::vector<std::pair<std::string, std::string>> environment = {
      {"BUILD_WORKSPACE_DIRECTORY", Path("")}};
  ASSERT_OK_AND_ASSIGN(ScriptOutcome run,
                       RunScript(ScriptPathFromEnv("RULES_GEN"), {"--write"},
                                 {.environment = environment}));
  EXPECT_EQ(run.exit_code, 0) << run.output;
  run = Run("RULES_GEN", {"--write"});
  EXPECT_EQ(run.exit_code, 2);
  EXPECT_THAT(run.output, HasSubstr("give --root, or run this with"));
}

TEST_F(RuleProgramsTest, AnInputThatCannotBeReadIsNoVerdict) {
  ScriptOutcome run = Run(
      "GOOGLE_STUBS", {"--check", "--root=/no/root", Path("cppguide.html")});
  EXPECT_EQ(run.exit_code, 2);
  EXPECT_THAT(run.output, HasSubstr("/no/root/docs/rules/google/audience.tsv"));
  run = Run("GOOGLE_STUBS", {"--check", "--root=/", "/no/cppguide.html"});
  EXPECT_EQ(run.exit_code, 2);
  EXPECT_THAT(run.output, HasSubstr("/no/cppguide.html"));

  ASSERT_THAT(
      syscalls::symlink("/no/rule.md", Path("docs/rules/google/broken.md")),
      IsOk());
  EXPECT_EQ(GoogleStubs("--check").exit_code, 2);
  EXPECT_EQ(RulesGen("--check").exit_code, 2);
}

TEST_F(RuleProgramsTest, AModeIsNeeded) {
  for (std::string_view program : {"RULES_GEN", "GOOGLE_STUBS"}) {
    ScriptOutcome run = Run(program, {"--root=/"});
    EXPECT_EQ(run.exit_code, 2);
    EXPECT_THAT(run.output, HasSubstr("give --write or --check"));
  }
}

TEST_F(RuleProgramsTest, ASectionIsPrintedAsMarkdown) {
  auto section = [this](const std::string &source) {
    return Run("GOOGLE_SECTION",
               {ScriptPathFromEnv("PANDOC"), Path("cppguide.html"),
                Path("pyguide.md"), Path("shellguide.md"), source});
  };
  ScriptOutcome run = section("cpp#Naming");
  EXPECT_EQ(run.exit_code, 0);
  EXPECT_EQ(run.output, "## Naming\n\nNaming text.\n");
  run = section("shell#s1.1-which-shell");
  EXPECT_EQ(run.exit_code, 0);
  EXPECT_EQ(run.output, "### Which Shell to Use\n\nBash only.\n");

  run = section("python#s9-nope");
  EXPECT_EQ(run.exit_code, 1);
  EXPECT_THAT(run.output,
              AllOf(HasSubstr("python#s9-nope is not a section of the pinned"),
                    HasSubstr("s2-lang, s2.1-lint, s2.2-imports")));
  for (const std::string &source : {"s2.1-lint", "cobol#a", "cpp#"}) {
    run = section(source);
    EXPECT_EQ(run.exit_code, 1);
    EXPECT_THAT(run.output, HasSubstr("is not <guide>#<anchor>"));
  }
  run = Run("GOOGLE_SECTION", {"cpp#Naming"});
  EXPECT_EQ(run.exit_code, 2);
  EXPECT_THAT(run.output, HasSubstr("usage: "));
}

TEST_F(RuleProgramsTest, AFailureOfPandocIsNoSection) {
  ScriptOutcome run = Run("GOOGLE_SECTION",
                          {"/bin/false", Path("cppguide.html"), "cpp#Naming"});
  EXPECT_EQ(run.exit_code, 2);
  EXPECT_THAT(run.output, HasSubstr("ended with wait status"));
  run = Run("GOOGLE_SECTION",
            {"/no/pandoc", Path("cppguide.html"), "cpp#Naming"});
  EXPECT_EQ(run.exit_code, 2);
  run =
      Run("GOOGLE_SECTION", {"/bin/false", "/no/cppguide.html", "cpp#Naming"});
  EXPECT_EQ(run.exit_code, 2);
  EXPECT_THAT(run.output, HasSubstr("/no/cppguide.html"));
}

}  // namespace
}  // namespace dcfs
